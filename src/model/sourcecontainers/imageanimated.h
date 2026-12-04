#pragma once

#include "image.h"
#include "animation/animationtypes.h"

class ImageAnimated : public Image {
  public:
    ImageAnimated(std::unique_ptr<DocumentInfo> _info, QByteArray bytes);
    ~ImageAnimated() override;

    std::shared_ptr<const QImage> getImage() override;
    std::shared_ptr<const AnimationSource> animationSource() const;
    int height() override;
    int width() override;
    QSize size() override;

    int frameCount() const;

  private:
    void load() override;
    std::shared_ptr<const AnimationSource> m_source;
};
