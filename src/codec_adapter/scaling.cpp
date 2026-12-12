#include "codecadapter.h"
#include "codecimplementation.h"
#include <QDebug>
#include <new>
#ifdef USE_OPENCV
#include "3rdparty/cvmatandqimage.h"
#include <opencv2/imgproc.hpp>
#endif
#ifdef USE_OPENCV
// this probably leaks, needs checking
std::unique_ptr<QImage> CodecAdapter::scaled(const std::shared_ptr<const QImage> &source, QSize destSize,
                                             Filter requestedFilter, int sharpen) noexcept try {
    auto filter = requestedFilter == Filter::Linear ? cv::INTER_LINEAR : cv::INTER_CUBIC;
    if(!source)
        return std::make_unique<QImage>();
    QtOcv::MatColorOrder order;
    cv::Mat srcMat = QtOcv::image2Mat_shared(*source.get(), &order);
    cv::Size destSizeCv(destSize.width(), destSize.height());
    QImage dest;
    if(destSize == source->size()) {
        // TODO: should this return a copy?
        //result.reset(new StaticImageContainer(std::make_shared<cv::Mat>(srcMat)));
    } else if(destSize.width() > source.get()->width()) { // upscale
        cv::Mat dstMat(destSizeCv, srcMat.type());
        cv::resize(srcMat, dstMat, destSizeCv, 0, 0, filter);
        dest = QtOcv::mat2Image(dstMat, order, source->format());
    } else { // downscale
        float scale = static_cast<float>(destSize.width()) / source->width();
        if(scale < 0.5f && filter != cv::INTER_NEAREST) {
            if(filter == cv::INTER_CUBIC)
                sharpen = 1;
            filter = cv::INTER_AREA;
        }
        cv::Mat dstMat(destSizeCv, srcMat.type());
        cv::resize(srcMat, dstMat, destSizeCv, 0, 0, filter);
        if(!sharpen || filter == cv::INTER_NEAREST) {
            dest = QtOcv::mat2Image(dstMat, order, source->format());
        } else {
            // todo: tweak this
            double amount = 0.25 * sharpen;
            // unsharp mask
            cv::Mat dstMat_sharpened;
            cv::GaussianBlur(dstMat, dstMat_sharpened, cv::Size(0, 0), 2);
            cv::addWeighted(dstMat, 1.0 + amount, dstMat_sharpened, -amount, 0, dstMat_sharpened);
            dest = QtOcv::mat2Image(dstMat_sharpened, order, source->format());
        }
    }
    return std::make_unique<QImage>(std::move(dest));
} catch(const std::bad_alloc &) {
    allocationFailure();
} catch(const cv::Exception &error) {
    if(error.code == cv::Error::StsNoMem)
        qFatal("OpenCV allocation failed: %s", error.what());
    qWarning() << "OpenCV scaling failed:" << error.what();
    return std::make_unique<QImage>();
} catch(...) {
    unexpectedException();
}
#else
std::unique_ptr<QImage> CodecAdapter::scaled(const std::shared_ptr<const QImage> &, QSize, Filter, int) noexcept {
    return std::make_unique<QImage>();
}
#endif

bool CodecAdapter::supports(QImage::Format format) noexcept {
#ifdef USE_OPENCV
    return QtOcv::isSupported(format);
#else
    Q_UNUSED(format)
    return false;
#endif
}
