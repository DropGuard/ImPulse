module;
#include "sourcecontainers/documentsource.h"
#include "sourcecontainers/loadpolicy.h"
#include "utils/fileopresult.h"
#include <QDateTime>
#include <QDebug>
#include <QMimeDatabase>
#include <algorithm>
#include <optional>
#include <utility>

module impulse.documents;
import impulse.files;

namespace DocumentInput {
QByteArray imageFormat(const QByteArray &mime, const QByteArray &suffix) {
    if(mime == "image/jpeg")
        return QByteArrayLiteral("jpg");
    if(mime == "image/png")
        return QByteArrayLiteral("png");
    if(mime == "image/gif")
        return QByteArrayLiteral("gif");
    if(mime == "image/webp" || (mime == "audio/x-riff" && suffix == "webp"))
        return QByteArrayLiteral("webp");
    if(mime == "image/jxl")
        return QByteArrayLiteral("jxl");
    if(mime == "image/avif")
        return QByteArrayLiteral("avif");
    if(mime == "image/bmp")
        return QByteArrayLiteral("bmp");
    return {};
}

std::optional<DocumentSource> capture(const QString &path, const LoadPolicy &policy) {
    QFileInfo fileInfo(path);
    fileInfo.makeAbsolute();
    if(!fileInfo.isFile()) {
        qDebug() << "FileInfo: cannot open: " << path;
        return std::nullopt;
    }
    // QFileInfo is lazy: freeze every metadata field the captured document
    // exposes now, not on its first getter after a rename or deletion.
    (void)fileInfo.size();
    (void)fileInfo.lastModified();

    FileOpResult result;
    auto header = FileOperations::readShared(fileInfo.filePath(), result, ProbeBytes);
    if(!header)
        return std::nullopt;
    QMimeDatabase mimeDb;
    const auto mimeName = mimeDb.mimeTypeForData(*header).name().toUtf8();
    const auto suffix = fileInfo.suffix().toLower().toUtf8();
    const auto fileNameMimes = mimeDb.mimeTypesForFileName(fileInfo.fileName());
    const bool videoSuffix = std::any_of(fileNameMimes.cbegin(), fileNameMimes.cend(), [](const QMimeType &mime) {
        return mime.name().startsWith("video/");
    });
    // Recognized image MIME types outrank a video suffix.
    // Known video MIME/suffixes stay bounded even with playback off and no
    // configured formats; filename-only MIME lookup does not reopen the path.
    if(imageFormat(mimeName, suffix).isEmpty() &&
       (mimeName.startsWith("video/") || videoSuffix || policy.videoFormats.contains(mimeName) ||
        policy.videoFormats.values().contains(suffix)))
        return DocumentSource{std::move(fileInfo), std::move(*header)};

    auto bytes = FileOperations::readShared(fileInfo.filePath(), result);
    if(!bytes)
        return std::nullopt;
    return DocumentSource{std::move(fileInfo), std::move(*bytes)};
}
} // namespace DocumentInput
