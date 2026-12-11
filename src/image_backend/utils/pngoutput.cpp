#include "pngoutput.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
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

PngOutput::Artifact PngOutput::temporaryPng(const QImage &pixels, const QString &directory, int quality) {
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

PngOutput::Artifact PngOutput::newPng(const QImage &pixels, const QString &destPath) {
    const QFileInfo dest(destPath);
    if(dest.suffix().compare(QStringLiteral("png"), Qt::CaseInsensitive) != 0 || dest.exists() || dest.isSymLink())
        return {};
    QTemporaryFile file(dest.absoluteDir().filePath(QStringLiteral(".impulse-edit-XXXXXX")));
    if(!file.open())
        return {};
    QImage exported = pixels;
    exported.setText(QStringLiteral("Description"), QString());
    if(!exported.save(&file, "png") || !file.flush())
        return {};
    file.close();
    if(!file.rename(dest.absoluteFilePath()))
        return {};
    file.setAutoRemove(false);
    return Artifact(new ImageArtifact(destPath, false));
}
