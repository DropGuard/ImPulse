#include "imagefactory.h"

#include <QCoreApplication>
#include <QThread>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <atomic>
#include <utility>

Q_LOGGING_CATEGORY(lcImagePerf, "qimgv.perf.image", QtInfoMsg)

namespace {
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
std::optional<std::shared_ptr<Image>> createCapturedImage(DocumentInfo::Source source, bool scaled,
                                                          const LoadPolicy &policy) {
    QElapsedTimer timer;
    if(lcImagePerf().isDebugEnabled())
        timer.start();
    std::unique_ptr<DocumentInfo> docInfo(new DocumentInfo(source, policy));
    if(timer.isValid())
        qCDebug(lcImagePerf) << "path" << docInfo->filePath() << "metadata_ms" << double(timer.nsecsElapsed()) / 1e6;
    auto type = docInfo->type();
    if(type == NONE) {
        qDebug() << "ImageFactory: cannot load " << docInfo->filePath();
        return std::nullopt;
    }
    if(type == ANIMATED) {
        auto image = std::make_shared<ImageAnimated>(std::move(docInfo), std::move(source.bytes));
        const auto firstFrame = image->getImage();
        if(!firstFrame || firstFrame->isNull())
            return std::nullopt;
        return image;
    }
    if(type == VIDEO)
        // frames arrive from the player at playback; a null here is by design
        return std::make_shared<Video>(std::move(docInfo));
    // forward the tier request: dropping it here silently disabled the
    // whole two-tier pipeline (every load decoded full and reported
    // [full]; ImageStatic::loadGeneric never scaled anything)
    const QString imagePath = docInfo->filePath();
    auto image = std::make_shared<ImageStatic>(std::move(docInfo), std::move(source.bytes), scaled, policy);
    // an undecodable file used to arrive as a "loaded" object holding a null
    // image — the view showed nothing, the cache cached it, and only a
    // null-check on the pixels could tell. Absence is the case the loader
    // already speaks: the decode simply failed.
    const auto firstFrame = image->getImage();
    if(!firstFrame || firstFrame->isNull()) {
        qDebug() << "ImageFactory: decode produced no pixels for" << imagePath;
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
    auto source = DocumentInfo::capture(path, policy);
    if(timer.isValid())
        qCDebug(lcImagePerf) << "path" << path << "capture_ms" << double(timer.nsecsElapsed()) / 1e6;
    if(!source) {
        qDebug() << "ImageFactory: cannot load " << path;
        return std::nullopt;
    }
    return createCapturedImage(std::move(*source), scaled, policy);
}

std::optional<std::shared_ptr<Image>> ImageFactory::createImage(DocumentInfo::Source source, bool scaled,
                                                                const LoadPolicy &policy) {
    guardUiDecode(source.fileInfo.absoluteFilePath());
    return createCapturedImage(std::move(source), scaled, policy);
}
