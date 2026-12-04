#include "imageanimated.h"
#include "animationdecoder.h"
#include <utility>

ImageAnimated::ImageAnimated(std::unique_ptr<DocumentInfo> _info, QByteArray bytes) : Image(std::move(_info)) {
    auto source = std::make_shared<AnimationSource>();
    source->bytes = std::move(bytes);
    source->format = m_docInfo->format().toLatin1();
    m_source = std::move(source);
    load();
}

ImageAnimated::~ImageAnimated() = default;

void ImageAnimated::load() {
    if(m_loadAttempted)
        return;
    m_loadAttempted = true;
    AnimationSource source = *m_source;
    // No live codec survives loading, or follows the image to another thread.
    // The descriptor is the sole first-frame cache used by every getImage().
    {
        AnimationDecoder decoder(source);
        const auto first = decoder.readNext();
        source.frameCount = decoder.frameCount();
        source.loopCount = decoder.loopCount();
        if(first.frame) {
            source.firstFrame = first.frame->image;
            source.firstDelayMs = first.frame->delayMs;
        }
    }
    m_source = std::make_shared<const AnimationSource>(std::move(source));
}

int ImageAnimated::frameCount() const {
    return m_source->frameCount;
}

std::shared_ptr<const QImage> ImageAnimated::getImage() {
    return m_source->firstFrame;
}

std::shared_ptr<const AnimationSource> ImageAnimated::animationSource() const {
    return m_source;
}

int ImageAnimated::height() {
    return size().height();
}

int ImageAnimated::width() {
    return size().width();
}

QSize ImageAnimated::size() {
    return m_source->firstFrame ? m_source->firstFrame->size() : QSize(0, 0);
}
