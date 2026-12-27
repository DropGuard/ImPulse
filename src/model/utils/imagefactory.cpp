module;
#include "sourcecontainers/documentinfo.h"
#include "sourcecontainers/documentsource.h"
#include "sourcecontainers/image.h"
#include <QDebug>
#include "sourcecontainers/loadpolicy.h"

#include <QCoreApplication>
#include <QThread>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <atomic>
#include <utility>

module impulse.images;
import impulse.documents;

Q_LOGGING_CATEGORY(lcImagePerf, "qimgv.perf.image", QtInfoMsg)

namespace {
// The streaming backend obtains video frames from the path at playback.
class Video final : public Image {
  public:
    using Image::Image;
    std::shared_ptr<const QImage> getImage() override {
        return {};
    }
    int height() override {
        return 0;
    }
    int width() override {
        return 0;
    }
    QSize size() override {
        return {0, 0};
    }
};

thread_local int t_permits = 0;
std::atomic<int> s_unpermitted{0};

bool onGuiThread() {
    const auto *app = QCoreApplication::instance();
    return app && QThread::currentThread() == app->thread();
}

void guardUiDecode(const QString &path) {
    if(onGuiThread() && !UiDecodePermit::held()) {
        s_unpermitted.fetch_add(1, std::memory_order_relaxed);
        qWarning().noquote() << "[ui-decode] unpermitted GUI-thread decode:" << path;
    }
}
} // namespace

UiDecodePermit::UiDecodePermit(const char *reason) {
    Q_UNUSED(reason)
    ++t_permits;
}

UiDecodePermit::~UiDecodePermit() {
    --t_permits;
}

bool UiDecodePermit::held() {
    return t_permits > 0;
}

int UiDecodePermit::unpermittedDecodes() {
    return s_unpermitted.load(std::memory_order_relaxed);
}

namespace {
std::optional<std::shared_ptr<Image>> createCapturedImage(DocumentSource source, bool scaled,
                                                          const LoadPolicy &policy) {
    QElapsedTimer timer;
    if(lcImagePerf().isDebugEnabled())
        timer.start();
    auto docInfo = DocumentInput::inspect(source, policy);
    if(timer.isValid())
        qCDebug(lcImagePerf) << "path" << docInfo.fileInfo.absoluteFilePath() << "metadata_ms"
                             << double(timer.nsecsElapsed()) / 1e6;
    auto type = docInfo.type;
    if(type == NONE) {
        qDebug() << "ImageFactory: cannot load " << docInfo.fileInfo.absoluteFilePath();
        return std::nullopt;
    }
    if(type == VIDEO)
        return std::make_shared<Video>(std::move(docInfo));
    auto image = type == ANIMATED ? decodeAnimation(std::move(docInfo), std::move(source.bytes))
                                  : decodeStill(std::move(docInfo), source.bytes, scaled, policy);
    if(!image) {
        qDebug() << "ImageFactory: decode produced no pixels for" << source.fileInfo.absoluteFilePath();
        return std::nullopt;
    }
    return image;
}
} // namespace

std::optional<std::shared_ptr<Image>> ImageFactory::createImage(const QString &path, bool scaled,
                                                                const LoadPolicy &policy) {
    guardUiDecode(path);
    QElapsedTimer timer;
    if(lcImagePerf().isDebugEnabled())
        timer.start();
    auto source = DocumentInput::capture(path, policy);
    if(timer.isValid())
        qCDebug(lcImagePerf) << "path" << path << "capture_ms" << double(timer.nsecsElapsed()) / 1e6;
    if(!source) {
        qDebug() << "ImageFactory: cannot load " << path;
        return std::nullopt;
    }
    return createCapturedImage(std::move(*source), scaled, policy);
}

std::optional<std::shared_ptr<Image>> ImageFactory::createImage(DocumentSource source, bool scaled,
                                                                const LoadPolicy &policy) {
    guardUiDecode(source.fileInfo.absoluteFilePath());
    return createCapturedImage(std::move(source), scaled, policy);
}
