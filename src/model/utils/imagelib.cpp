#include "imagelib.h"
#include "codecadapter.h"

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
std::unique_ptr<const QImage> ImageLib::exifRotated(std::unique_ptr<const QImage> src, int orientation) {
    if(!src)
        // the empty-image answer the old raw-pointer guards used to return
        return std::make_unique<const QImage>();
    switch(orientation) {
    case 1: {
        src = ImageLib::flippedHRaw(*src);
    } break;
    case 2: {
        src = ImageLib::flippedVRaw(*src);
    } break;
    case 3: {
        src = ImageLib::flippedHRaw(*src);
        src = ImageLib::flippedVRaw(*src);
    } break;
    case 4: {
        src = ImageLib::rotatedRaw(*src, 90);
    } break;
    case 5: {
        src = ImageLib::flippedHRaw(*src);
        src = ImageLib::rotatedRaw(*src, 90);
    } break;
    case 6: {
        src = ImageLib::flippedVRaw(*src);
        src = ImageLib::rotatedRaw(*src, 90);
    } break;
    case 7: {
        src = ImageLib::rotatedRaw(*src, -90);
    } break;
    default: {
    } break;
    }
    return src;
}
//------------------------------------------------------------------------------
std::unique_ptr<QImage> ImageLib::exifRotated(std::unique_ptr<QImage> src, int orientation) {
    if(!src)
        // the empty-image answer the old raw-pointer guards used to return
        return std::make_unique<QImage>();
    switch(orientation) {
    case 1: {
        src = ImageLib::flippedHRaw(*src);
    } break;
    case 2: {
        src = ImageLib::flippedVRaw(*src);
    } break;
    case 3: {
        src = ImageLib::flippedHRaw(*src);
        src = ImageLib::flippedVRaw(*src);
    } break;
    case 4: {
        src = ImageLib::rotatedRaw(*src, 90);
    } break;
    case 5: {
        src = ImageLib::flippedHRaw(*src);
        src = ImageLib::rotatedRaw(*src, 90);
    } break;
    case 6: {
        src = ImageLib::flippedVRaw(*src);
        src = ImageLib::rotatedRaw(*src, 90);
    } break;
    case 7: {
        src = ImageLib::rotatedRaw(*src, -90);
    } break;
    default: {
    } break;
    }
    return src;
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

std::unique_ptr<QImage> ImageLib::scaled(const std::shared_ptr<const QImage> &source, QSize destSize,
                                         ScalingFilter filter) {
    if(!source)
        return std::make_unique<QImage>();
    auto scaleTarget = source;
    if(source->format() == QImage::Format_Indexed8) {
        auto newFmt = QImage::Format_RGB32;
        if(source->hasAlphaChannel())
            newFmt = QImage::Format_ARGB32;
        scaleTarget = std::make_shared<const QImage>(source->convertToFormat(newFmt));
    }
#ifdef USE_OPENCV
    if(filter > 1 && !CodecAdapter::supports(scaleTarget->format()))
        filter = QI_FILTER_BILINEAR;
#endif
    switch(filter) {
    case QI_FILTER_NEAREST: return scaled_Qt(scaleTarget, destSize, false);
    case QI_FILTER_BILINEAR: return scaled_Qt(scaleTarget, destSize, true);
#ifdef USE_OPENCV
    case QI_FILTER_CV_BILINEAR_SHARPEN:
        return CodecAdapter::scaled(scaleTarget, destSize, CodecAdapter::Filter::Linear, 0);
    case QI_FILTER_CV_CUBIC: return CodecAdapter::scaled(scaleTarget, destSize, CodecAdapter::Filter::Cubic, 0);
    case QI_FILTER_CV_CUBIC_SHARPEN: return CodecAdapter::scaled(scaleTarget, destSize, CodecAdapter::Filter::Cubic, 1);
#endif
    default: return scaled_Qt(scaleTarget, destSize, true);
    }
}

std::unique_ptr<QImage> ImageLib::scaled_Qt(const std::shared_ptr<const QImage> &source, QSize destSize, bool smooth) {
    if(!source)
        return std::make_unique<QImage>();
    Qt::TransformationMode mode = smooth ? Qt::SmoothTransformation : Qt::FastTransformation;
    return std::make_unique<QImage>(source->scaled(destSize.width(), destSize.height(), Qt::IgnoreAspectRatio, mode));
}
