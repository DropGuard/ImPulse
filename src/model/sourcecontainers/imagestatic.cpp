#include "imagestatic.h"
#include <utility>

import impulse.documents;
import impulse.pixels;

std::shared_ptr<ImageStatic> ImageStatic::create(DocumentInfo info, const QByteArray &sourceBytes,
                                                 std::shared_ptr<const QImage> pixels, QSize originalSize,
                                                 bool scaled) {
    if(info.type != DocumentType::STATIC || !pixels || pixels->isNull())
        return {};
    return std::shared_ptr<ImageStatic>(
        new ImageStatic(std::move(info), sourceBytes, std::move(pixels), originalSize, scaled));
}

ImageStatic::ImageStatic(DocumentInfo info, const QByteArray &sourceBytes, std::shared_ptr<const QImage> pixels,
                         QSize originalSize, bool scaled)
    : Image(std::move(info)), m_sourceDigest(DocumentInput::digestOf(sourceBytes)),
      m_previewBytes(scaled ? sourceBytes : QByteArray{}), m_originalSize(originalSize), m_image(std::move(pixels)),
      m_display(ImageLib::displayFormOf(m_image)) {
}

ImageStatic::ImageStatic(const ImageStatic &source, const QString &path, std::shared_ptr<const QImage> pixels)
    : Image(source.m_docInfo), m_sourceDigest(source.m_sourceDigest), m_originalSize(source.m_originalSize),
      m_image(source.m_image), m_imageEdited(std::move(pixels)), m_display(source.m_display) {
    if(path != m_path) {
        m_docInfo.fileInfo.setFile(path);
        m_path = m_docInfo.fileInfo.absoluteFilePath();
    }
    m_edited = true;
}

std::shared_ptr<ImageStatic> ImageStatic::editedCopy(const QString &path, std::shared_ptr<const QImage> pixels) const {
    if(!pixels || pixels->isNull())
        return {};
    return std::shared_ptr<ImageStatic>(new ImageStatic(*this, path, std::move(pixels)));
}

std::shared_ptr<const QImage> ImageStatic::getSourceImage() {
    return m_image;
}

std::shared_ptr<const QImage> ImageStatic::getImage() {
    return isEdited() ? m_imageEdited : m_image;
}

std::shared_ptr<const QImage> ImageStatic::displayImage() {
    if(isEdited())
        return m_imageEdited;
    return m_display ? m_display : m_image;
}

int ImageStatic::height() {
    return isEdited() ? m_imageEdited->height() : m_image->height();
}

int ImageStatic::width() {
    return isEdited() ? m_imageEdited->width() : m_image->width();
}

QSize ImageStatic::size() {
    return isEdited() ? m_imageEdited->size() : m_image->size();
}

QSize ImageStatic::originalSize() {
    return m_originalSize.isValid() ? m_originalSize : size();
}
