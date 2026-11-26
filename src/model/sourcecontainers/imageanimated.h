#pragma once

#include "image.h"
#include <QByteArray>
#include <QMovie>
#include <QTimer>

class ImageAnimated : public Image {
  public:
    ImageAnimated(std::unique_ptr<DocumentInfo> _info, QByteArray bytes);
    ~ImageAnimated() override;

    std::shared_ptr<const QImage> getImage() override;
    std::shared_ptr<QMovie> getMovie();
    int height() override;
    int width() override;
    QSize size() override;

    bool isEdited();

    int frameCount();

  private:
    void load() override;
    const QByteArray m_sourceBytes;
    QSize m_size;
    int m_frameCount;
    std::shared_ptr<QMovie> m_movie;
    void loadMovie();
};
