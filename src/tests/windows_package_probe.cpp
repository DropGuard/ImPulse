// Runs from an extracted distribution with no development directories on PATH.
#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QImage>
#include <QImageReader>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QTranslator>

#include <cstdio>

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QJsonArray codecs;
    for(const auto *format : {"png", "jpeg", "webp"}) {
        QImage original(13, 9, QImage::Format_RGB32);
        // Qt 6.12.1 rejects valid WebP files shorter than its 40-byte scan header.
        // A gradient exercises the codec without the tiny solid-color encoding.
        for(int y = 0; y < original.height(); ++y)
            for(int x = 0; x < original.width(); ++x)
                original.setPixelColor(x, y, QColor(30 + x * 4, 90 + y * 4, 160));
        QByteArray encoded;
        QBuffer output(&encoded);
        output.open(QIODevice::WriteOnly);
        QImageWriter writer(&output, format);
        writer.setQuality(100);
        if(!writer.write(original)) {
            std::fprintf(stderr, "%s encoding failed: %s\n", format, qPrintable(writer.errorString()));
            return 1;
        }
        QBuffer input(&encoded);
        input.open(QIODevice::ReadOnly);
        QImageReader reader(&input, format);
        const auto decoded = reader.read();
        if(decoded.isNull() || decoded.size() != original.size() || qAbs(decoded.pixelColor(0, 0).blue() - 160) > 8) {
            std::fprintf(stderr, "%s decode failed: %lld encoded bytes, decoded %dx%d, blue %d: %s\n", format,
                         static_cast<long long>(encoded.size()), decoded.width(), decoded.height(),
                         decoded.isNull() ? -1 : decoded.pixelColor(0, 0).blue(), qPrintable(reader.errorString()));
            return 2;
        }
        if(writer.format() == "webp" && decoded.convertToFormat(original.format()) != original) {
            std::fprintf(stderr, "WebP lossless roundtrip changed pixels\n");
            return 2;
        }
        codecs.append(QString::fromLatin1(format));
    }
    const auto fixtureIndex = app.arguments().indexOf("--fixture");
    if(fixtureIndex >= 0) {
        QImage fixture(13, 9, QImage::Format_RGB32);
        fixture.fill(QColor(30, 90, 160));
        if(!fixture.save(app.arguments().value(fixtureIndex + 1), "png"))
            return 5;
    }
    const QDir translations(QCoreApplication::applicationDirPath() + "/translations");
    const auto files = translations.entryList({"??_??.qm"}, QDir::Files);
    QTranslator translator;
    if(!translator.load(translations.filePath("zh_CN.qm")) ||
       translator.translate("SettingsDialog", "General") != QString::fromUtf8("常规")) {
        std::fprintf(stderr, "Application translations are missing or do not contain the expected text\n");
        return 3;
    }
    const bool video = app.arguments().contains("--video");
    if(video) {
        QLibrary player(QCoreApplication::applicationDirPath() + "/plugins/player_mpv.dll");
        if(!player.load() || player.resolve("CreatePlayerWidget") == nullptr) {
            std::fprintf(stderr, "Player plugin failed: %s\n", qPrintable(player.errorString()));
            return 4;
        }
    }
    const QJsonObject result{{"codecs", codecs},
                             {"playerPlugin", video},
                             {"applicationTranslations", files.size()},
                             {"qtVersion", qVersion()}};
    const auto json = QJsonDocument(result).toJson();
    std::fputs(json.constData(), stdout);
    return 0;
}
