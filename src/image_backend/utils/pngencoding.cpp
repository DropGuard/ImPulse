module;
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryFile>

module impulse.pngoutput;

namespace PngEncoding {
namespace {
bool encode(QTemporaryFile &output, const QImage &pixels, int quality) {
    if(!output.open() || !pixels.save(&output, "png", quality) || !output.flush())
        return false;
    output.close();
    return true;
}
} // namespace

bool temporary(QTemporaryFile &output, const QImage &pixels, const QString &directory, int quality) {
    if(pixels.isNull())
        return false;
    output.setFileTemplate(QDir(directory).filePath("image-XXXXXX.png"));
    return encode(output, pixels, quality);
}

bool publish(const QImage &pixels, const QString &destPath) {
    const QFileInfo dest(destPath);
    if(dest.suffix().compare(QStringLiteral("png"), Qt::CaseInsensitive) != 0 || dest.exists() || dest.isSymLink())
        return false;
    QTemporaryFile file(dest.absoluteDir().filePath(QStringLiteral(".impulse-edit-XXXXXX")));
    QImage exported = pixels;
    exported.setText(QStringLiteral("Description"), QString());
    if(!encode(file, exported, -1))
        return false;
    if(!file.rename(dest.absoluteFilePath()))
        return false;
    file.setAutoRemove(false);
    return true;
}
} // namespace PngEncoding
