#pragma once

#include <QImage>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <memory>
#include "components/workerpool/workerpool.h"

// A successful output owns its temporary file until its last consumer releases
// it. Permanent exports keep their file when the receipt is discarded.
class ImageArtifact final {
  public:
    ~ImageArtifact();
    ImageArtifact(const ImageArtifact &) = delete;
    ImageArtifact &operator=(const ImageArtifact &) = delete;
    const QString &path() const;

  private:
    friend class ImageExportJob;
    ImageArtifact(QString path, bool temporary);
    const QString m_path;
    const bool m_temporary;
};

// Explicit PNG outputs run to completion on the pool. Requests carry pixels or
// a recovery PNG path and value configuration, never a model or settings object.
// A null artifact reports failure; a temporary artifact removes an unpublished
// output even when its receiver disappears before the queued report arrives.
class ImageExportJob : public QObject, public PoolJob {
    Q_OBJECT
  public:
    using Artifact = std::shared_ptr<const ImageArtifact>;
    enum class Output {
        TemporaryPng,
        NewPng
    };
    struct Request {
        Output output = Output::TemporaryPng;
        QString destination;
        std::shared_ptr<const QImage> pixels;
        QString recoveryPath;
        int pngQuality = 80;
    };

    explicit ImageExportJob(Request request);
    void run() override;

    // Drag-and-drop must return MIME data synchronously. It uses the same
    // checked write and ownership policy as the pool's temporary output.
    static Artifact temporaryPng(const QImage &pixels, const QString &directory, int quality);

  signals:
    void finished(ImageExportJob::Artifact artifact);

  private:
    const Request m_request;
};

Q_DECLARE_METATYPE(ImageExportJob::Artifact)
