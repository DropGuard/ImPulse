// Reproducible measurements of Core's delivery boundary. Screen presentation
// and OS page-cache cold starts require separate desktop measurements.
#include <QApplication>
#include <QCommandLineParser>
#include <QElapsedTimer>
#include <QFile>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QSaveFile>
#include <QThread>
#include <functional>

#include "core.h"
#include "core_test_helpers.h"
#include "gui/mainwindow.h"
#include "proxystyle.h"
#include "testhelpers.h"
#include "utils/buildoptions.h"

namespace {
bool waitFor(const std::function<bool()> &ready, int timeout = 30000) {
    QElapsedTimer deadline;
    deadline.start();
    while(!ready()) {
        if(deadline.elapsed() >= timeout)
            return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return true;
}

// Forward the real view operations, observing the same call production uses.
// A decoded/preloaded imageReady is not evidence that Core displayed it.
class DeliveryView final : public ICoreView {
  public:
    ICoreView *target = nullptr;
    std::function<void(qint64)> delivered;
    void showImage(std::shared_ptr<const QImage> image) override {
        QElapsedTimer timer;
        timer.start();
        target->showImage(std::move(image));
        delivered(timer.nsecsElapsed());
    }
    void showAnimation(const std::shared_ptr<AnimationSession> &movie) override {
        target->showAnimation(movie);
    }
    void showVideo(const QString &file) override {
        target->showVideo(file);
    }
    void closeImage() override {
        target->closeImage();
    }
    void repaintView() override {
        target->repaintView();
    }
    void setUpdatesEnabled(bool enabled) override {
        target->setUpdatesEnabled(enabled);
    }
    void showWindowDefault() override {
        target->showWindowDefault();
    }
    void toggleFullscreenInfoBar() override {
        target->toggleFullscreenInfoBar();
    }
    void setLoopPlayback(bool loop) override {
        target->setLoopPlayback(loop);
    }
    void onSortingChanged(SortingMode mode) override {
        target->onSortingChanged(mode);
    }
    void onScalingFinished(std::unique_ptr<const QImage> scaled) override {
        target->onScalingFinished(std::move(scaled));
    }
};

int positive(const QCommandLineParser &parser, const QString &name) {
    bool ok = false;
    const int result = parser.value(name).toInt(&ok);
    if(!ok || result <= 0)
        qFatal("%s must be a positive integer", qPrintable(name));
    return result;
}

// Fixed integer pattern: photographs should be measured separately; this
// fixture exercises real JPEG/PNG codecs without a random seed or external data.
QImage fixtureImage(QSize size) {
    QImage image(size, QImage::Format_RGB32);
    for(int y = 0; y < size.height(); ++y) {
        auto *row = reinterpret_cast<QRgb *>(image.scanLine(y));
        for(int x = 0; x < size.width(); ++x) {
            const unsigned int tile = (unsigned(x / 16) * 2654435761U) ^ (unsigned(y / 16) * 2246822519U);
            row[x] = qRgb((x * 180 / size.width() + (tile & 63U)) % 256,
                          (y * 180 / size.height() + ((tile >> 8U) & 63U)) % 256, 70 + ((tile >> 16U) & 127U));
        }
    }
    QPainter painter(&image);
    painter.setPen(Qt::white);
    QFont font = painter.font();
    font.setPixelSize(qMax(16, size.height() / 14));
    painter.setFont(font);
    painter.drawText(image.rect().adjusted(size.width() / 12, 0, 0, 0), Qt::AlignVCenter, "ImPulse\nImage browsing");
    return image;
}

void writeJson(const QString &path, const QJsonObject &result) {
    QSaveFile output(path);
    const QByteArray bytes = QJsonDocument(result).toJson();
    if(!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit())
        qFatal("cannot write benchmark report: %s", qPrintable(path));
}
} // namespace

int main(int argc, char **argv) {
    QElapsedTimer clock;
    clock.start();
    if(qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    app.setStyle(new ProxyStyle);
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addOptions({
        {"scenario", "prepare, open, listing, flight or capture", "name", "flight"},
        {"fixture", "Fixture directory (prepare creates it)", "directory"},
        {"output", "JSON report path", "path"},
        {"files", "Number of files to generate", "count", "26"},
        {"width", "Generated image width", "pixels", "3000"},
        {"height", "Generated image height", "pixels", "2000"},
        {"png-quality", "Qt PNG quality (-1 uses codec default; 90 reproduces the legacy fixture)", "quality", "-1"},
        {"interval", "Navigation interval in milliseconds", "ms", "60"},
        {"flips", "Number of forward navigation commands", "count", "15"},
        {"screenshot", "Save the application window as PNG (capture)", "path"},
        {"desktop-check", "Exercise native window keys, folder view and fullscreen (capture)"},
        {"grid-screenshot", "Save folder view as PNG (desktop-check)", "path"},
    });
    parser.process(app);
    const QString scenario = parser.value("scenario");
    const QString directory = QDir(parser.value("fixture")).absolutePath();
    if(!parser.isSet("fixture"))
        qFatal("--fixture is required");
    if(scenario == "prepare") {
        if(QDir(directory).exists() || !QDir().mkpath(directory))
            qFatal("prepare requires a new fixture directory");
        const int count = positive(parser, "files");
        bool pngQualityValid = false;
        const int pngQuality = parser.value("png-quality").toInt(&pngQualityValid);
        if(!pngQualityValid || pngQuality < -1 || pngQuality > 100)
            qFatal("--png-quality must be between -1 and 100");
        const QImage image = fixtureImage({positive(parser, "width"), positive(parser, "height")});
        for(int i = 0; i < count; ++i) {
            const char *format = i % 4 == 3 ? "png" : "jpg";
            const QString path =
                QDir(directory).filePath(QString("img%1.%2").arg(i, 6, 10, QLatin1Char('0')).arg(format));
            if(!image.save(path, format, i % 4 == 3 ? pngQuality : 90))
                qFatal("cannot encode fixture: %s", qPrintable(path));
        }
        return 0;
    }
    if(!QStringList{"open", "listing", "flight", "capture"}.contains(scenario) || !parser.isSet("output"))
        qFatal("measurement requires a known --scenario and --output");
    const QStringList files = QDir(directory).entryList({"*.jpg", "*.png"}, QDir::Files, QDir::Name);
    if(files.isEmpty())
        qFatal("fixture contains no JPG/PNG files");
    const int flips = positive(parser, "flips");
    const int interval = positive(parser, "interval");
    if(scenario == "flight" && flips >= files.size()) {
        qCritical("flight requires more files than flips (no wraparound)");
        return 2;
    }

    IsolatedHome home;
    coretest::AppSingletons singletons;
    if(scenario == "capture") {
        settings->setFirstRun(false);
        settings->setPlacesPanel(false);
        QVersionNumber version = appVersion;
        settings->setLastVersion(version);
    }
    DeliveryView view;
    Core::Deps deps;
    deps.view = &view;
    Core core(deps);
    view.target = core.mainWindow();
    core.mainWindow()->resize(1280, 800);
    struct Flip {
        QString path;
        qint64 trigger = 0;
        qint64 delivery = -1;
        qint64 commandDuration = 0;
        qint64 viewDuration = -1;
    };
    QList<Flip> samples;
    qint64 firstFrame = -1;
    view.delivered = [&](qint64 viewDuration) {
        if(firstFrame < 0)
            firstFrame = clock.nsecsElapsed();
        if(!samples.isEmpty() && samples.last().delivery < 0) {
            samples.last().path = core.currentFilePath();
            samples.last().delivery = clock.nsecsElapsed();
            samples.last().viewDuration = viewDuration;
        }
    };
    const qint64 submitted = clock.nsecsElapsed();
    if(!core.loadPath(QDir(directory).filePath(files.first())))
        qFatal("open rejected");
    core.finishStartup();
    qint64 listed = -1;
    if(!waitFor([&] {
           if(listed < 0 && core.directoryModel()->listing().isSettled() &&
              core.directoryModel()->listing().fileCount() == static_cast<unsigned long>(files.size()))
               listed = clock.nsecsElapsed();
           return firstFrame >= 0 && listed >= 0;
       }))
        qFatal("first frame or directory listing timed out");

    if(scenario == "flight") {
        if(!waitFor([&] {
               return core.isSettled();
           }))
            qFatal("initial preload did not settle");
        for(int i = 0; i < flips; ++i) {
            samples.append({{}, clock.nsecsElapsed(), -1});
            core.nextImage();
            samples.last().commandDuration = clock.nsecsElapsed() - samples.last().trigger;
            const QString expected = QDir(directory).filePath(files.at(i + 1));
            if(core.currentFilePath() != expected)
                qFatal("navigation did not advance to the expected file");
            samples.last().path = expected;
            if(i + 1 < flips) {
                const qint64 until = samples.last().trigger + qint64(interval) * 1000000;
                waitFor([&] {
                    return clock.nsecsElapsed() >= until;
                });
            }
        }
        if(!waitFor([&] {
               return samples.last().delivery >= 0;
           }))
            qFatal("last navigation frame timed out");
    }
    QJsonArray desktopChecks;
    if(scenario == "capture") {
        if(!parser.isSet("screenshot") || !waitFor([&] {
               return core.isSettled();
           }))
            qFatal("capture needs --screenshot and a settled window");
        QCoreApplication::processEvents();
        if(!core.mainWindow()->grab().save(parser.value("screenshot"), "PNG"))
            qFatal("cannot save window capture");
        if(parser.isSet("desktop-check")) {
            auto *window = core.mainWindow();
            if(QGuiApplication::platformName() == "offscreen" || QGuiApplication::platformName() == "minimal" ||
               !QTest::qWaitForWindowExposed(window, 10000))
                qFatal("desktop-check requires an exposed native window");
            window->activateWindow();
            if(!QTest::qWaitForWindowActive(window, 10000))
                qFatal("desktop-check window did not activate");
            const auto key = [&](Qt::Key code) {
                QTest::keyClick(window->windowHandle(), code);
            };
            key(Qt::Key_Right);
            if(files.size() < 2 || !waitFor([&] {
                   return core.currentFilePath() == QDir(directory).filePath(files.at(1)) && core.isSettled();
               }))
                qFatal("native next-image key failed");
            desktopChecks.append("document Right advances and settles");
            key(Qt::Key_Return);
            if(!waitFor([&] {
                   return window->currentViewMode() == MODE_FOLDERVIEW;
               }))
                qFatal("native folder-view key failed");
            desktopChecks.append("Enter opens folder view");
            if(parser.isSet("grid-screenshot")) {
                // Allow asynchronous thumbnail paints to complete for the
                // documentation capture; this delay is outside measurements.
                QTest::qWait(1500);
                if(!window->grab().save(parser.value("grid-screenshot"), "PNG"))
                    qFatal("cannot save folder capture");
            }
            key(Qt::Key_Return);
            if(!waitFor([&] {
                   return window->currentViewMode() == MODE_DOCUMENT && core.isSettled();
               }))
                qFatal("native grid-open key failed");
            desktopChecks.append("Enter opens selected document");
            key(Qt::Key_F11);
            if(!waitFor([&] {
                   return window->isFullScreen();
               }))
                qFatal("native fullscreen key failed");
            key(Qt::Key_F11);
            if(!waitFor([&] {
                   return !window->isFullScreen();
               }))
                qFatal("native windowed key failed");
            desktopChecks.append("F11 enters and leaves fullscreen");
        }
    }
    QJsonArray navigation;
    for(const auto &sample : std::as_const(samples))
        navigation.append(QJsonObject{
            {"file", QFileInfo(sample.path).fileName()},
            {"command_duration_ms", double(sample.commandDuration) / 1e6},
            {"view_duration_ms",
             sample.viewDuration < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(double(sample.viewDuration) / 1e6)},
            {"delivery_ms", sample.delivery < 0 ? QJsonValue(QJsonValue::Null)
                                                : QJsonValue(double(sample.delivery - sample.trigger) / 1e6)}});
    QJsonArray formats;
    const auto supportedFormats = QImageReader::supportedImageFormats();
    for(const auto &format : supportedFormats)
        formats.append(QString::fromLatin1(format));
    writeJson(parser.value("output"), {{"schema", 1},
                                       {"scenario", scenario},
                                       {"qt", qVersion()},
                                       {"qpa", QGuiApplication::platformName()},
                                       {"logical_cpus", QThread::idealThreadCount()},
                                       {"build_options", buildOptionsText()},
                                       {"formats", formats},
                                       {"files", files.size()},
                                       {"process_entry_to_first_delivery_ms", double(firstFrame) / 1e6},
                                       {"open_to_first_delivery_ms", double(firstFrame - submitted) / 1e6},
                                       {"open_to_listing_ms", double(listed - submitted) / 1e6},
                                       {"interval_ms", interval},
                                       {"navigation", navigation},
                                       {"desktop_checks", desktopChecks}});
    return 0;
}
