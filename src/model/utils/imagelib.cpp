module;
#include <span>
#include <QImage>
#include <QPainter>
#include "scalingfilter.h"
#include <QColorSpace>
#include <QImageIOHandler>
#include <algorithm>
#include <utility>

module impulse.pixels;
import impulse.media;

import impulse.diagnostics;

void ImageLib::recolor(QImage &image, QColor color) {
    QPainter p(&image);
    p.setCompositionMode(QPainter::CompositionMode_SourceIn);
    p.setBrush(color);
    p.setPen(color);
    p.drawRect(image.rect());
}

std::unique_ptr<QImage> ImageLib::rotatedRaw(const QImage &src, int grad) {
    QTransform transform;
    transform.rotate(grad);
    return std::make_unique<QImage>(src.transformed(transform, Qt::SmoothTransformation));
}
//------------------------------------------------------------------------------
std::unique_ptr<const QImage> ImageLib::rotated(const std::shared_ptr<const QImage> &src, int grad) {
    if(!src)
        return std::make_unique<const QImage>();
    return rotatedRaw(*src, grad);
}
//------------------------------------------------------------------------------
std::unique_ptr<QImage> ImageLib::croppedRaw(const QImage &src, QRect newRect) {
    if(src.rect().contains(newRect, false))
        return std::make_unique<QImage>(src.copy(newRect));
    // a rect that does not fit is refused with an empty image, not silently clipped
    return std::make_unique<QImage>();
}
//------------------------------------------------------------------------------
std::unique_ptr<const QImage> ImageLib::cropped(const std::shared_ptr<const QImage> &src, QRect newRect) {
    if(!src)
        return std::make_unique<const QImage>();
    return croppedRaw(*src, newRect);
}
//------------------------------------------------------------------------------
std::unique_ptr<QImage> ImageLib::flippedHRaw(const QImage &src) {
    return std::make_unique<QImage>(src.flipped(Qt::Horizontal));
}
//------------------------------------------------------------------------------
std::unique_ptr<const QImage> ImageLib::flippedH(const std::shared_ptr<const QImage> &src) {
    if(!src)
        return std::make_unique<const QImage>();
    return flippedHRaw(*src);
}
//------------------------------------------------------------------------------
std::unique_ptr<QImage> ImageLib::flippedVRaw(const QImage &src) {
    return std::make_unique<QImage>(src.flipped(Qt::Vertical));
}
//------------------------------------------------------------------------------
std::unique_ptr<const QImage> ImageLib::flippedV(const std::shared_ptr<const QImage> &src) {
    if(!src)
        return std::make_unique<const QImage>();
    return flippedVRaw(*src);
}
//------------------------------------------------------------------------------
namespace {
// Both ownership forms use Qt's transformation flags, not raw EXIF 1–8.
// Keep the order of combined operations in one place without copying pixels
// for a no-op or changing the mutability of the caller's owned image.
template <typename Image> std::unique_ptr<Image> applyOrientation(std::unique_ptr<Image> src, int orientation) {
    if(!src)
        return std::make_unique<Image>();
    using T = QImageIOHandler::Transformation;
    switch(orientation) {
    case T::TransformationMirror: src = ImageLib::flippedHRaw(*src); break;
    case T::TransformationFlip: src = ImageLib::flippedVRaw(*src); break;
    case T::TransformationRotate180:
        src = ImageLib::flippedHRaw(*src);
        src = ImageLib::flippedVRaw(*src);
        break;
    case T::TransformationRotate90: src = ImageLib::rotatedRaw(*src, 90); break;
    case T::TransformationMirrorAndRotate90:
        src = ImageLib::flippedHRaw(*src);
        src = ImageLib::rotatedRaw(*src, 90);
        break;
    case T::TransformationFlipAndRotate90:
        src = ImageLib::flippedVRaw(*src);
        src = ImageLib::rotatedRaw(*src, 90);
        break;
    case T::TransformationRotate270: src = ImageLib::rotatedRaw(*src, -90); break;
    default: break;
    }
    return src;
}
} // namespace

std::unique_ptr<const QImage> ImageLib::exifRotated(std::unique_ptr<const QImage> src, int orientation) {
    return applyOrientation(std::move(src), orientation);
}

std::unique_ptr<QImage> ImageLib::exifRotated(std::unique_ptr<QImage> src, int orientation) {
    return applyOrientation(std::move(src), orientation);
}
//------------------------------------------------------------------------------
/*

QImage *ImageLib::cropped(QRect newRect, QRect targetRes, bool upscaled) {
    QImage *cropped = new QImage(targetRes.size(), image->format());
    if(upscaled) {
        QImage temp = image->copy(newRect);
        *cropped = temp.scaled(targetRes.size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
        QRect target(QPoint(0, 0), targetRes.size());
        target.moveCenter(cropped->rect().center());
        *cropped = cropped->copy(target);
    } else {
        newRect.moveCenter(image->rect().center());
        *cropped = image->copy(newRect);
    }
    return cropped;
}
*/

std::shared_ptr<const QImage> ImageLib::displayFormOf(const std::shared_ptr<const QImage> &source) {
    if(!source || source->isNull())
        return source;
    const auto fmt = source->format();
    if(fmt == QImage::Format_RGB32 || fmt == QImage::Format_ARGB32_Premultiplied)
        return source;
    return std::make_shared<const QImage>(source->convertToFormat(
        source->hasAlphaChannel() ? QImage::Format_ARGB32_Premultiplied : QImage::Format_RGB32));
}

namespace {
QImage resample(const QImage &source, QSize size) {
    QImage input = source;
    if(input.bytesPerLine() != qsizetype(input.width()) * 4)
        input = source.copy(); // External QImage rows may contain padding.
    QImage output(size, source.format());
    if(input.isNull() || output.isNull())
        return {};
    output.fill(0); // Rust borrows initialized bytes as a mutable slice.
    const auto started = Diagnostics::nowUs();
    const bool resized = EngineResample::resize({input.constBits(), size_t(input.sizeInBytes())}, input.size(),
                                                {output.bits(), size_t(output.sizeInBytes())}, size);
    Diagnostics::record(Diagnostics::Metric::Resample, started);
    if(!resized)
        return {};
    output.setColorSpace(source.colorSpace());
    output.setDevicePixelRatio(source.devicePixelRatio());
    output.setDotsPerMeterX(source.dotsPerMeterX());
    output.setDotsPerMeterY(source.dotsPerMeterY());
    const auto keys = source.textKeys();
    for(const QString &key : keys)
        output.setText(key, source.text(key));
    return output;
}

// Negative filter weights can push a color channel above its coverage.
// Check opacity in the same pass so sharpening can preserve transparent edges.
bool clampAndCheckOpaque(QImage &image) {
    if(image.format() != QImage::Format_ARGB32_Premultiplied)
        return image.format() == QImage::Format_RGB32;
    bool opaque = true;
    for(int y = 0; y < image.height(); ++y) {
        auto *row = reinterpret_cast<QRgb *>(image.scanLine(y));
        for(int x = 0; x < image.width(); ++x) {
            const QRgb p = row[x];
            const int a = qAlpha(p);
            if(a == 255)
                continue;
            opaque = false;
            row[x] = qRgba(std::min(qRed(p), a), std::min(qGreen(p), a), std::min(qBlue(p), a), a);
        }
    }
    return opaque;
}
} // namespace

std::unique_ptr<QImage> ImageLib::scaled(const std::shared_ptr<const QImage> &source, QSize destSize,
                                         ScalingFilter filter) {
    if(!source || source->isNull() || destSize.isEmpty())
        return std::make_unique<QImage>();
    if(source->size() == destSize)
        return std::make_unique<QImage>(*source);

    const bool highQuality = usesHighQualityResampling(filter);
    const bool sharpen = (filter == QI_FILTER_HIGH_QUALITY_SHARPEN || filter == QI_FILTER_BILINEAR_SHARPEN) &&
                         destSize.width() <= source->width() && destSize.height() <= source->height();
    // Keep higher precision channels on Qt's native path.
    if(source->pixelFormat().redSize() > 8 || (!highQuality && !sharpen)) {
        const auto mode = filter == QI_FILTER_NEAREST ? Qt::FastTransformation : Qt::SmoothTransformation;
        const auto input = source->format() == QImage::Format_Indexed8 ? displayFormOf(source) : source;
        return std::make_unique<QImage>(input->scaled(destSize, Qt::IgnoreAspectRatio, mode));
    }

    const auto input = displayFormOf(source);
    QImage result;
    if(highQuality)
        result = resample(*input, destSize);
    if(result.isNull())
        result = input->scaled(destSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    const bool opaque = clampAndCheckOpaque(result);
    if(sharpen && opaque) {
        const auto started = Diagnostics::nowUs();
        if(!EngineResample::sharpen({result.bits(), size_t(result.sizeInBytes())}, result.size()))
            qWarning("Sharpening failed, displaying the scaled image");
        Diagnostics::record(Diagnostics::Metric::Sharpen, started);
    }
    return std::make_unique<QImage>(std::move(result));
}
