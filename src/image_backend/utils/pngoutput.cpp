#include "pngoutput.h"

#include <QFile>
#include <QTemporaryFile>
#include <utility>

import impulse.pngoutput;

ImageArtifact::ImageArtifact(QString path, bool temporary) : m_path(std::move(path)), m_temporary(temporary) {
}

ImageArtifact::~ImageArtifact() {
    if(m_temporary)
        QFile::remove(m_path);
}

const QString &ImageArtifact::path() const {
    return m_path;
}

PngOutput::Artifact PngOutput::temporaryPng(const QImage &pixels, const QString &directory, int quality) {
    QTemporaryFile output;
    if(!PngEncoding::temporary(output, pixels, directory, quality))
        return {};
    Artifact artifact(new ImageArtifact(output.fileName(), true));
    output.setAutoRemove(false);
    return artifact;
}

PngOutput::Artifact PngOutput::newPng(const QImage &pixels, const QString &destPath) {
    if(!PngEncoding::publish(pixels, destPath))
        return {};
    return Artifact(new ImageArtifact(destPath, false));
}
