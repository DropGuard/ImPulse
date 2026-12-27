#pragma once

#include "utils/imageartifact.h"
#include <QImage>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <memory>
#include "components/workerpool/workerpool.h"

// Explicit PNG outputs run to completion on the pool. Requests carry pixels or
// a recovery PNG path and value configuration, never a model or settings object.
// A null artifact reports failure; a temporary artifact removes an unpublished
// output even when its receiver disappears before the queued report arrives.
class ImageExportJob : public QObject, public PoolJob {
    Q_OBJECT
  public:
    using Artifact = ImageArtifactPtr;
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

  signals:
    void finished(ImageExportJob::Artifact artifact);

  private:
    const Request m_request;
};

Q_DECLARE_METATYPE(ImageExportJob::Artifact)
