#pragma once

#include <QString>
#include <QDebug>
#include <QPixmap>
#include <memory>
#include "utils/imagelib.h"
#include "utils/stuff.h"
#include "sourcecontainers/documentinfo.h"

class Image {
  public:
    Image(std::unique_ptr<DocumentInfo>);
    virtual ~Image() = 0;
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
    QMap<QString, QString> getExifTags();
    // Set once before the loader publishes the image. Cache hits retain the
    // original job identity, even if a later request uses the same pixels.
    quint64 decodeJobId = 0;

  protected:
    virtual void load() = 0;
    std::unique_ptr<DocumentInfo> m_docInfo;
    // "load() has run", NOT "we got pixels": a file we try to open and fail to
    // decode still counts as attempted. The honest name matters because getImage()
    // is the only question that distinguishes the two, and Core::guiSetImage asks it.
    bool m_loadAttempted, m_edited;
    QString m_path;
};
