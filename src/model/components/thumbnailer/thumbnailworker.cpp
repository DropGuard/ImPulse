module;
#include "utils/fileopresult.h"
#include "components/cache/cachedthumbnail.h"
#include "sourcecontainers/documentinfo.h"
#include "sourcecontainers/thumbnail.h"
#include "sourcecontainers/loadpolicy.h"
#include "components/cache/thumbnailcache.h"
#include "components/workerpool/workerpool.h"
#include <QImageReader>
#include <QProcess>

#include "components/directorymanager/enginebridge.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFileInfo>
#include <optional>
#include <QUuid>
#include <utility>

module impulse.thumbnails;
import impulse.files;
import impulse.documents;
import impulse.pixels;

namespace Thumbnails {
namespace {
// What one decode leg produced. `transformation` comes from the very
// QImageReader that decoded, in the flag vocabulary ImageLib::exifRotated
// takes (QImageIOHandler::Transformations): Qt's EXIF→flag mapping, the
// same one DocumentInfo exposes to the full-size path. Reading the tag
// elsewhere instead (the engine probe reports raw EXIF 1..=8) would be a
// second, hand-kept table that disagrees with what the rest of the app
// applies — and did: raw code 1 (normal) fed the flag switch's case 1,
// which mirrors.
struct DecodedThumbnail {
    std::unique_ptr<QImage> image;
    QSize originalSize;
    int transformation = 0;
};
QSize boundedBox(const QSize &natural, int box) {
    if(natural.width() <= box && natural.height() <= box)
        return natural; // never upscale: the spec's sizes are maxima
    return natural.scaled(box, box, Qt::KeepAspectRatio);
}

std::optional<CachedThumbnail> findCachedThumbnail(const ThumbnailCache *cache, const QString &path,
                                                   const QFileInfo &fileInfo, int bucket, bool force) {
    if(force || !cache)
        return std::nullopt;
    // Any bucket at least as large as the request can answer it, so the search
    // starts at the requested bucket and stops at the first hit.
    for(int i = 0; i < bucketCount; ++i) {
        if(bucketSizes[i] < bucket)
            continue;
        if(auto hit = read(*cache, path, bucketSizes[i], fileInfo))
            return hit;
    }
    return std::nullopt;
}

void saveThumbnailIfUseful(const ThumbnailCache *cache, CachedThumbnail &stored, const QString &path, int bucket,
                           const QFileInfo &fileInfo) {
    if(!cache)
        return;
    // Save only when the source is larger than the box — a thumbnail of a
    // thumbnail buys nothing (the spec says the same).
    if(stored.originalSize.width() > bucket || stored.originalSize.height() > bucket)
        save(*cache, stored.image, path, bucket, fileInfo, stored.originalSize, stored.animated, stored.video);
}

QString thumbnailLabel(const QImage &image, QSize originalSize, bool animated, bool video) {
    if(image.width() == 0)
        return QStringLiteral("error");
    // A size nobody can establish is left out rather than invented: "0x0" is a
    // number, and a viewer has no way to tell it from a real one.
    QString label;
    if(originalSize.isValid())
        label = QString::number(originalSize.width()) + "x" + QString::number(originalSize.height());
    if(animated)
        label.append(" [a]");
    else if(video)
        label.append(" [v]");
    return label;
}

std::unique_ptr<QImage> fitForDisplay(const QImage &source, int size, bool crop) {
    if(source.isNull())
        return std::make_unique<QImage>();
    // Upscaling is only for a source smaller than the box: a bucket image is
    // exactly this size already, and a small original must not lose its
    // picture. KeepAspectRatio so nothing is stretched.
    if(!crop)
        return std::make_unique<QImage>(source.scaled(size, size, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    // Cropped display covers `size` x `size`: expand, then take the centered
    // square. This is the thumbnail strip's `squareThumbnails` mode (the grid
    // never crops) and it happens here — after the read — so the shared store
    // never holds a cropped picture.
    const QImage scaled = source.scaled(size, size, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    const QRect clip((scaled.width() - size) / 2, (scaled.height() - size) / 2, size, size);
    return std::make_unique<QImage>(scaled.copy(clip));
}

// Decodes at `box` (a square the result must fit inside, never upscaled
// past the source) WITHOUT cropping: a cropped image is not shareable, so
// the bucket store only ever holds aspect-preserved pictures.
// the decode leg reads no file: it receives the encoded bytes
DecodedThumbnail createThumbnail(const QByteArray &bytes, const QByteArray &format, int box) {
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, format);
    const int transformation = int(reader.transformation());
    const bool indexed = reader.imageFormat() == QImage::Format_Indexed8;
    const bool manualResize = indexed || !reader.supportsOption(QImageIOHandler::Size);
    QSize originalSize;
    if(!manualResize) {
        originalSize = reader.size();
        reader.setScaledSize(boundedBox(originalSize, box));
    }
    auto result = std::make_unique<QImage>();
    if(!reader.read(result.get()))
        return {};
    if(manualResize) {
        originalSize = result->size();
        if(indexed)
            *result = result->convertToFormat(result->hasAlphaChannel() ? QImage::Format_ARGB32 : QImage::Format_RGB32);
        *result = result->scaled(boundedBox(originalSize, box), Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    return DecodedThumbnail{std::move(result), originalSize, transformation};
}

// Release the source handle before decoding so a rename or delete can proceed on Windows.
DecodedThumbnail readAndDecode(const QString &path, const QByteArray &format, int box, const CancelToken *cancel) {
    if(cancel && cancel->requested())
        return {};
    FileOpResult readResult;
    const auto bytes = FileOperations::readShared(path, readResult);
    if(!bytes)
        return {};
    return createThumbnail(*bytes, format, box);
}

DecodedThumbnail createVideoThumbnail(const QString &path, int box, const QString &tmpDir, const QString &mpvBinary,
                                      const CancelToken *cancel) {
    QImageReader reader;
    const QString tmpFilePath = videoFrameTempPath(tmpDir, path);
    QString tmpFilePathEsc = tmpFilePath;
    tmpFilePathEsc.replace("%", "%%");
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(mpvBinary, QStringList() << "--start=30%"
                                           << "--frames=1"
                                           << "--aid=no"
                                           << "--sid=no"
                                           << "--no-config"
                                           << "--load-scripts=no"
                                           << "--no-terminal"
                                           << "--o=" + tmpFilePathEsc << path);
    waitForProcess(process, cancel, 8000);
    process.close();

    reader.setFileName(tmpFilePath);
    reader.setFormat("png");
    std::unique_ptr<QImage> result;

    // mpv wrote the frame at its native size; bound it to the bucket box.
    // Aspect is preserved, so nothing here needs a crop.
    const QSize natural = reader.size();
    reader.setScaledSize(boundedBox(natural, box));
    QSize originalSize = natural;
    result = std::make_unique<QImage>(reader.read());

    // force reader to close file so it can be deleted later
    reader.setFileName("");

    // remove temporary file
    QFile tmpFile(tmpFilePath);
    tmpFile.remove();

    // the extractor wrote the frame upright: no EXIF transformation to apply
    return DecodedThumbnail{std::move(result), originalSize};
}

} // namespace

QString videoFrameTempPath(const QString &tmpDir, const QString &path) {
    // 64 UTF-16 units take at most 192 UTF-8 bytes, leaving room for the
    // PID and per-extraction UUID within a 255-byte filename.
    QString label = QFileInfo(path).fileName();
    if(label.size() > 64)
        label = QStringLiteral("frame");
    return tmpDir + label + "-" + QString::number(QCoreApplication::applicationPid()) + "-" +
           QUuid::createUuid().toString(QUuid::Id128) + ".png";
}

void waitForProcess(QProcess &process, const CancelToken *cancel, int timeoutMs) {
    if(!cancel) {
        process.waitForFinished(timeoutMs);
        return;
    }
    // 200 ms is the latency a canceled job pays before its worker is free again,
    // against the 8000 ms the wait is allowed to last: polling the flag is what
    // turns a blocked worker into a free one, and the slice only decides how fast.
    QDeadlineTimer deadline(timeoutMs);
    constexpr int slice = 200;
    while(!process.waitForFinished(slice)) {
        if(cancel->requested()) {
            // Killing is the point, and the reap after it is what makes the
            // kill final: after this returns the process is gone either way.
            // One slice cannot promise that — the OS teardown of a killed
            // child outlasts 200 ms under load, measured red on Windows — so
            // the reap keeps polling until the deadline, still bounded.
            process.kill();
            while(!process.waitForFinished(slice) && !deadline.hasExpired()) {
            }
            return;
        }
        // NotRunning covers both a failure to start and a finish that raced the
        // wait; either way there is nothing left to wait for.
        if(process.state() == QProcess::NotRunning || deadline.hasExpired())
            return;
    }
}

std::shared_ptr<Thumbnail> generate(const ThumbnailCache *cache, const QString &path, int size, bool crop, bool force,
                                    const LoadPolicy &policy, const CancelToken *cancel) {
    const QFileInfo fileInfo(path);
    // Crop sizing and entries without dimension keys both need the header probe.
    const auto probe = EngineBridge::probe(fileInfo.absoluteFilePath());
    const QSize probeSize = probe ? probe->size : QSize{};
    const int bucket = bucketForRequest(size, crop, probeSize);
    CachedThumbnail stored;
    if(auto hit = findCachedThumbnail(cache, path, fileInfo, bucket, force)) {
        stored = std::move(*hit);
    } else {
        QString format;
        if(probe) {
            format = probe->format;
            stored.animated = probe->animated;
        } else {
            // MIME and video policy require capturing the source. A cache hit already has its own labels.
            const auto info = DocumentInput::inspect(path, policy);
            if(info.type == DocumentType::NONE)
                return std::make_shared<Thumbnail>(fileInfo.fileName(), "", size, nullptr);
            format = info.format;
            stored.animated = info.type == DocumentType::ANIMATED;
            stored.video = info.type == DocumentType::VIDEO;
        }
        DecodedThumbnail decoded = stored.video
                                       ? createVideoThumbnail(path, bucket, policy.tmpDir, policy.mpvBinary, cancel)
                                       : readAndDecode(fileInfo.absoluteFilePath(), format.toUtf8(), bucket, cancel);
        if(cancel && cancel->requested()) {
            // the contract the accounting pins: a canceled decode still
            // arrives as a well-formed, empty, error-labelled attempt
            return std::make_shared<Thumbnail>(fileInfo.fileName(), "error", size, nullptr);
        }
        stored.originalSize = decoded.originalSize;
        const std::unique_ptr<QImage> rotated = ImageLib::exifRotated(std::move(decoded.image), decoded.transformation);
        if(!rotated || rotated->isNull())
            return std::make_shared<Thumbnail>(fileInfo.fileName(), "error", size, nullptr);
        stored.image = std::move(*rotated);
        saveThumbnailIfUseful(cache, stored, path, bucket, fileInfo);
    }

    // Display presentation is applied after the read, never stored.
    std::shared_ptr<QImage> imagePtr = fitForDisplay(stored.image, size, crop);
    // QImage, not QPixmap: this runs on a pool thread, and QPixmap is bound
    // to the display — the conversion to the paint device happens where the
    // thumbnail is consumed, on the GUI thread.
    imagePtr->setDevicePixelRatio(policy.devicePixelRatio);
    const QSize originalSize = stored.originalSize.isValid() ? stored.originalSize : probeSize;
    return std::make_shared<Thumbnail>(
        fileInfo.fileName(), thumbnailLabel(*imagePtr, originalSize, stored.animated, stored.video), size, imagePtr);
}

} // namespace Thumbnails
