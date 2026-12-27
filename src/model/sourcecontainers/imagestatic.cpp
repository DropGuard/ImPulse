#include "utils/fileopresult.h"
#include "imagestatic.h"
#include <QDebug>
#include <utility>

import impulse.files;
import impulse.pixels;

std::shared_ptr<ImageStatic> ImageStatic::create(DocumentInfo info, std::shared_ptr<const QImage> pixels,
                                                 QSize originalSize, bool scaled) {
    if(info.type != DocumentType::STATIC || !pixels || pixels->isNull())
        return {};
    return std::shared_ptr<ImageStatic>(new ImageStatic(std::move(info), std::move(pixels), originalSize, scaled));
}

ImageStatic::ImageStatic(DocumentInfo info, std::shared_ptr<const QImage> pixels, QSize originalSize, bool scaled)
    : Image(std::move(info)), m_scaledApplied(scaled), m_originalSize(originalSize), m_image(std::move(pixels)),
      m_display(ImageLib::displayFormOf(m_image)) {
}

ImageStatic::ImageStatic(const ImageStatic &source, const QString &path, std::shared_ptr<const QImage> pixels)
    : Image(source.m_docInfo), m_originalSize(source.m_originalSize), m_image(source.m_image),
      m_imageEdited(std::move(pixels)), m_display(source.m_display) {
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

bool ImageStatic::save(const QString &destPath, int jpegQuality) {
    const bool wasEdited = isEdited();
    // Capture before writing, including when saving back onto the original.
    // The single save implementation never reopens a metadata source path.
    QByteArray metadataSource;
#ifdef USE_EXIV2
    if(wasEdited) {
        FileOpResult result;
        if(auto bytes = FileOperations::readShared(m_path, result))
            metadataSource = std::move(*bytes);
        else
            qDebug() << "[ImageStatic] metadata source read failed:" << result.detail;
    }
#endif
    const bool success =
        FileOperations::saveWithBackup(*(wasEdited ? m_imageEdited : m_image), destPath, jpegQuality, metadataSource);
    // An edit is consumed by a write that actually happened. Swapping and
    // discarding before consulting `success` threw the user's unsaved edit away
    // on every failed save, and left the in-memory image claiming it was saved.
    if(success && wasEdited) {
        m_image.swap(m_imageEdited);
        discardEditedImage();
    }
    if(destPath == m_path && success)
        m_docInfo.fileInfo.refresh();
    return success;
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

bool ImageStatic::setEditedImage(std::unique_ptr<const QImage> imageEditedNew) {
    if(imageEditedNew && imageEditedNew->width() != 0) {
        discardEditedImage();
        m_imageEdited = std::move(imageEditedNew);
        m_edited = true;
        return true;
    }
    return false;
}

bool ImageStatic::discardEditedImage() {
    if(m_imageEdited) {
        m_imageEdited.reset();
        m_edited = false;
        return true;
    }
    return false;
}
