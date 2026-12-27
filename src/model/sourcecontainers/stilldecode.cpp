module;
#include "loadpolicy.h"
#include "imagestatic.h"

#include "utils/pngdecode.h"

#include <QBuffer>
#include <QImageIOHandler>
#include <QElapsedTimer>
#include <QLoggingCategory>
#include <QImageReader>
#include <utility>

module impulse.images;
import impulse.pixels;

Q_LOGGING_CATEGORY(lcStaticPerf, "qimgv.perf.static", QtInfoMsg)

namespace {
std::shared_ptr<Image> decodeGeneric(DocumentInfo info, const QByteArray &bytes, QSize scaledSize) {
    QSize originalSize;
    bool scaled = false;
    QElapsedTimer timer;
    if(lcStaticPerf().isDebugEnabled())
        timer.start();
    // two-tier decode: scaled target = primary screen at devicePixelRatio
    /* QImageReader::read() seems more reliable than just reading via QImage.
     * For example: "Invalid JPEG file structure: two SOF markers"
     * QImageReader::read() returns false, but still reads an image. Meanwhile QImage just fails.
     * I havent checked qimage's code, but it seems like it sees an exception
     * from libjpeg or whatever and just gives up on reading the file.
     *
     * tldr: qimage bad
     */
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader r(&buffer, info.format.toLatin1());
    // the file's own dimensions, read from the header — available before any
    // pixel decode; the title/info surfaces report these so a tier-2 upgrade
    // never rewrites them. Rotating transformations (EXIF 6/8 arrive as the
    // Rotate90 flag) swap what the header calls width and height
    originalSize = r.size();
    if(originalSize.isValid() &&
       (unsigned(info.exifOrientation) & unsigned(QImageIOHandler::TransformationRotate90)) != 0)
        originalSize.transpose();
    if(scaledSize.isValid() && info.format == "jpg") {
        // tier-1: decode at screen resolution via libjpeg DCT scaling
        // (1/2 edge = 1/4 pixels). Full-res follows as tier-2 upgrade.
        // JPEG-only: other formats scale AFTER full decode in Qt, which
        // costs more than it saves (measured: PNG scaled 84ms vs full 46ms).
        QSize orig = r.size();
        if(orig.isValid() && (orig.width() > scaledSize.width() || orig.height() > scaledSize.height())) {
            r.setScaledSize(orig.scaled(scaledSize, Qt::KeepAspectRatio));
            scaled = true;
        }
    }
    auto tmp = std::make_unique<QImage>();
    if(info.format == "png") {
        *tmp = decodePng(bytes, r.size(), r.imageFormat());
        // Variants outside the direct decoder's layout contract (16-bit,
        // monochrome, grayscale-with-tRNS) keep the Qt handler semantics.
        if(tmp->isNull())
            r.read(tmp.get());
    } else {
        r.read(tmp.get());
    }
    const qint64 decodedNs = timer.isValid() ? timer.nsecsElapsed() : 0;
    auto img = ImageLib::exifRotated(std::move(tmp), info.exifOrientation);
    // Preserve a one-bit BMP's palette while avoiding transparent scaled output.
    if(img->format() == QImage::Format_Mono)
        img = std::make_unique<QImage>(img->convertToFormat(QImage::Format_RGB32));
    const auto path = timer.isValid() ? info.fileInfo.absoluteFilePath() : QString();
    auto image = ImageStatic::create(std::move(info), bytes, std::move(img), originalSize, scaled);
    if(timer.isValid())
        qCDebug(lcStaticPerf) << "path" << path << "reader_ms" << double(decodedNs) / 1e6 << "postprocess_ms"
                              << double(timer.nsecsElapsed() - decodedNs) / 1e6;
    return image;
}

std::shared_ptr<const QImage> decodeIcon(const QByteArray &bytes, QSize &originalSize) {
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader r(&buffer, "ico");

    // Match the old icon selection: the FIRST frame of maximum width, not
    // the largest area, and not the last frame visited while enumerating.
    int selectedFrame = 0;
    int currentFrame = 0;
    originalSize = r.size();
    const int count = r.imageCount();
    for(int i = 1; i < count; ++i) {
        if(!r.jumpToImage(i))
            continue;
        currentFrame = i;
        const QSize candidate = r.size();
        if(candidate.width() > originalSize.width()) {
            originalSize = candidate;
            selectedFrame = i;
        }
    }
    auto img = std::make_unique<QImage>();
    if(currentFrame == selectedFrame || r.jumpToImage(selectedFrame))
        r.read(img.get());
    return img;
}
}

std::shared_ptr<Image> decodeStill(DocumentInfo info, const QByteArray &bytes, bool scaled, const LoadPolicy &policy) {
    if(info.mimeType.name() != "image/vnd.microsoft.icon")
        return decodeGeneric(std::move(info), bytes, scaled ? policy.scaledDecodeSize : QSize());
    QSize originalSize;
    auto pixels = decodeIcon(bytes, originalSize);
    return ImageStatic::create(std::move(info), bytes, std::move(pixels), originalSize, false);
}
