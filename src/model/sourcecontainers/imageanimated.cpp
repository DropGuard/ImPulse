#include "imageanimated.h"
#include <QBuffer>
#include <time.h>
#include <utility>

// TODO: this class is kinda useless now. redesign?

ImageAnimated::ImageAnimated(std::unique_ptr<DocumentInfo> _info, QByteArray bytes)
    : Image(std::move(_info)), m_sourceBytes(std::move(bytes)) {
    m_size.setWidth(0);
    m_size.setHeight(0);
    load();
}

ImageAnimated::~ImageAnimated() {
}

void ImageAnimated::load() {
    if(m_loadAttempted)
        return;
    loadMovie();
    m_loadAttempted = true;
}

void ImageAnimated::loadMovie() {
    m_movie.reset(new QMovie());
    // The view can retain the movie after this ImageAnimated is gone. Its
    // child buffer owns a byte-array value, not a pointer into this object.
    auto *buffer = new QBuffer(m_movie.get());
    buffer->setData(m_sourceBytes);
    buffer->open(QIODevice::ReadOnly);
    m_movie->setDevice(buffer);
    m_movie->setFormat(m_docInfo->format().toStdString().c_str());
    m_movie->jumpToFrame(0);
    m_size = m_movie->frameRect().size();
    m_frameCount = m_movie->frameCount();
}

int ImageAnimated::frameCount() {
    return m_frameCount;
}

// Decode a static first frame without changing the playback cursor.

std::shared_ptr<const QImage> ImageAnimated::getImage() {
    QBuffer buffer;
    buffer.setData(m_sourceBytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, m_docInfo->format().toLatin1());
    return std::make_shared<QImage>(reader.read());
}

std::shared_ptr<QMovie> ImageAnimated::getMovie() {
    if(m_movie == nullptr)
        loadMovie();
    return m_movie;
}

int ImageAnimated::height() {
    return m_size.height();
}

int ImageAnimated::width() {
    return m_size.width();
}

QSize ImageAnimated::size() {
    return m_size;
}
