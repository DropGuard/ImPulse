#pragma once

#include <QString>
#include <QDateTime>
#include <QImage>
#include <memory>
#include "sourcecontainers/documentinfo.h"

class Image {
  public:
    explicit Image(DocumentInfo info);
    virtual ~Image() = 0;
    Image(const Image &) = delete;
    Image &operator=(const Image &) = delete;
    // two-tier decode: true when the decoded image is a scaled (screen-res)
    // tier-1 result that still needs a full-res upgrade
    virtual bool isScaledResult() const {
        return false;
    }
    virtual std::shared_ptr<const QImage> getImage() = 0;
    DocumentType type() const;
    const QString &filePath() const;
    virtual int height() = 0;
    virtual int width() = 0;
    virtual QSize size() = 0;
    // the file's own dimensions, from the header — known before any pixel
    // decode. Differs from size() only when the decode is a scaled tier
    // (JPEG); the title/info surfaces report this so a tier-2 upgrade never
    // rewrites what they show
    virtual QSize originalSize() {
        return size();
    }
    QString fileName() const;
    QString baseName() const;
    bool isEdited() const;
    qint64 fileSize() const;
    QDateTime lastModified() const;
    const QMap<QString, QString> &getExifTags() const;
    // Set once before the loader publishes the image. Cache hits retain the
    // original job identity, even if a later request uses the same pixels.
    quint64 decodeJobId = 0;

  protected:
    DocumentInfo m_docInfo;
    bool m_edited = false;
    QString m_path;
};
