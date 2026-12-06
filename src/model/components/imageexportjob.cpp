#include "imageexportjob.h"
#include "editdraftstore.h"

#include <QDir>
#include <QFile>
#include <QTemporaryFile>
#include <utility>

ImageArtifact::ImageArtifact(QString path, bool temporary) : m_path(std::move(path)), m_temporary(temporary) {
}

ImageArtifact::~ImageArtifact() {
    if(m_temporary)
        QFile::remove(m_path);
}

const QString &ImageArtifact::path() const {
    return m_path;
}

ImageExportJob::ImageExportJob(Request request) : m_request(std::move(request)) {
}

ImageExportJob::Artifact ImageExportJob::temporaryPng(const QImage &pixels, const QString &directory, int quality) {
    if(pixels.isNull())
        return {};
    QTemporaryFile output(QDir(directory).filePath("image-XXXXXX.png"));
    if(!output.open() || !pixels.save(&output, "png", quality) || !output.flush())
        return {};
    output.close();
    Artifact artifact(new ImageArtifact(output.fileName(), true));
    output.setAutoRemove(false);
    return artifact;
}

void ImageExportJob::run() {
    const QImage pixels = m_request.pixels ? *m_request.pixels : QImage(m_request.recoveryPath, "png");
    Artifact artifact;
    if(!pixels.isNull()) {
        if(m_request.output == Output::TemporaryPng)
            artifact = temporaryPng(pixels, m_request.destination, m_request.pngQuality);
        else if(EditDraftStore::exportNew(pixels, m_request.destination))
            artifact = Artifact(new ImageArtifact(m_request.destination, false));
    }
    emit finished(std::move(artifact));
}
