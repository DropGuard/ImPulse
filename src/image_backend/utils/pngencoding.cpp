module;
#include <QBuffer>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QTemporaryFile>
#include <optional>

module impulse.pngoutput;

namespace PngEncoding {
namespace {
// PNG text chunks carry only the keys Qt maps onto the standard PNG ones —
// Description, Title, Author and friends. A custom key is accepted by the
// writer and then silently absent from the file: measured, setText("ImPulse
// draft source", path) round-trips as an empty string while the same call on
// "Description" returns the value. So the draft rides Description, and the
// store's own key is a prefix inside the value rather than the key itself.
constexpr char kDraftTextKey[] = "Description";
constexpr char kDraftPrefix[] = "impulse-draft:";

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

bool writeDraft(QIODevice &output, const QString &sourcePath, const QImage &pixels) {
    QImageWriter writer(&output, "png");
    writer.setText(QString::fromLatin1(kDraftTextKey), QString::fromLatin1(kDraftPrefix) + sourcePath);
    return writer.write(pixels);
}

std::optional<QString> draftSource(QByteArray bytes) {
    QBuffer buffer(&bytes);
    if(!buffer.open(QIODevice::ReadOnly))
        return std::nullopt;
    QImageReader reader(&buffer, "png");
    const QString text = reader.text(QString::fromLatin1(kDraftTextKey));
    // Foreign PNG descriptions must never become recovery paths.
    if(!text.startsWith(QString::fromLatin1(kDraftPrefix)))
        return std::nullopt;
    return text.mid(int(sizeof(kDraftPrefix) - 1));
}
} // namespace PngEncoding
