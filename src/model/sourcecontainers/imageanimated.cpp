module;
#include "image.h"
#include "animationdecoder.h"
#include "animation/animationtypes.h"
#include <utility>

module impulse.images;

namespace {
class ImageAnimated final : public Image {
  public:
    ImageAnimated(DocumentInfo info, std::shared_ptr<const AnimationSource> source)
        : Image(std::move(info)), animation(std::move(source)) {
    }
    std::shared_ptr<const QImage> getImage() override {
        return animation->firstFrame;
    }
    int height() override {
        return size().height();
    }
    int width() override {
        return size().width();
    }
    QSize size() override {
        return animation->firstFrame->size();
    }
    const std::shared_ptr<const AnimationSource> animation;
};
}

std::shared_ptr<const AnimationSource> animationSourceOf(const Image *image) {
    const auto *animated = dynamic_cast<const ImageAnimated *>(image);
    return animated ? animated->animation : nullptr;
}

std::shared_ptr<Image> decodeAnimation(DocumentInfo info, QByteArray bytes) {
    AnimationSource source;
    source.bytes = std::move(bytes);
    source.format = info.format.toLatin1();
    // Only the immutable descriptor survives the worker's decoder.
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
    if(!source.firstFrame || source.firstFrame->isNull())
        return {};
    return std::make_shared<ImageAnimated>(std::move(info), std::make_shared<const AnimationSource>(std::move(source)));
}
