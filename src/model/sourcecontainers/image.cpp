#include "image.h"
#include <utility>

Image::Image(DocumentInfo info) : m_docInfo(std::move(info)), m_path(m_docInfo.fileInfo.absoluteFilePath()) {
}

Image::~Image() {
}

const QString &Image::filePath() const {
    return m_path;
}

DocumentType Image::type() const {
    return m_docInfo.type;
}

QString Image::fileName() const {
    return m_docInfo.fileInfo.fileName();
}

QString Image::baseName() const {
    return m_docInfo.fileInfo.baseName();
}

bool Image::isEdited() const {
    return m_edited;
}

qint64 Image::fileSize() const {
    return m_docInfo.fileInfo.size();
}

QDateTime Image::lastModified() const {
    return m_docInfo.fileInfo.lastModified();
}

const QMap<QString, QString> &Image::getExifTags() const {
    return m_docInfo.exifTags;
}
