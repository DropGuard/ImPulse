#pragma once

#include <QString>
#include <QSize>
#include <QUrl>
#include <QMimeDatabase>
#include <QDebug>
#include <QFileInfo>
#include <QDateTime>
#include <QByteArray>
#include <optional>
#include <cmath>
#include <cstring>
#include "utils/stuff.h"
#include "settings.h"
#include "sourcecontainers/loadpolicy.h"

#include <QImageReader>

namespace EngineMetaProbe {
struct Result;
}

enum DocumentType {
    NONE,
    STATIC,
    ANIMATED,
    VIDEO
};

class DocumentInfo {
  public:
    struct Source {
        QFileInfo fileInfo;
        QByteArray bytes;
    };
    static constexpr qint64 ProbeBytes = 16 * 1024;
    static std::optional<Source> capture(const QString &path, const LoadPolicy &policy);

    // classification consults the CARRIED policy (jxl animation, video
    // playback/formats), never the settings global — these constructors run
    // on the loader pool. A captured source needs no further filesystem read.
    DocumentInfo(QString path, const LoadPolicy &policy);
    DocumentInfo(const Source &source, const LoadPolicy &policy);
    ~DocumentInfo();

    QString directoryPath() const;
    QString filePath() const;
    QString fileName() const;
    QString baseName() const;
    std::unique_ptr<DocumentInfo> atPath(const QString &path) const;
    qint64 fileSize() const;
    DocumentType type() const;
    QMimeType mimeType() const;

    // file extension (guessed from mime-type)
    const QString &format() const;
    int exifOrientation() const;

    QDateTime lastModified() const;
    void refresh();
    const QMap<QString, QString> &getExifTags() const;
    // EXIF reads (an Exiv2 open + parse of the captured bytes) that ran on the
    // GUI thread since process start: a test can see a foreground metadata read
    static int guiThreadExifReads();

  private:
    QFileInfo m_fileInfo;
    DocumentType m_documentType;
    int m_orientation;
    QString m_format;

    // guesses file type from its contents
    // and sets extension
    void detectFormat(const QByteArray &bytes, const LoadPolicy &policy);
    bool classifyKnownMime(const QByteArray &mimeName, const QByteArray &suffix, const QByteArray &bytes,
                           const LoadPolicy &policy, const EngineMetaProbe::Result *rustProbe);
    void classifyJxl(const QByteArray &bytes, const LoadPolicy &policy);
    void classifyFallback(const QByteArray &suffix, const LoadPolicy &policy);
    void loadExifOrientation(const QByteArray &bytes);
    void loadExifTags(const QByteArray &bytes);
    bool detectAPNG(const QByteArray &bytes);
    bool detectAnimatedWebP(const QByteArray &bytes);
    bool detectAnimatedJxl(const QByteArray &bytes);
    QMap<QString, QString> m_exifTags;
    QMimeType m_mimeType;
};
