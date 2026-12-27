module;
#include <span>
#include <QSize>
#include "qimgv_engine.h"

module impulse.media;

bool EngineResample::resize(std::span<const uchar> src, QSize size, std::span<uchar> dst, QSize target) {
    if(size.isEmpty() || target.isEmpty())
        return false;
    return qimgv_engine_resample(src.data(), src.size(), size.width(), size.height(), dst.data(), dst.size(),
                                 target.width(), target.height()) == QIMGV_OK;
}

bool EngineResample::sharpen(std::span<uchar> pixels, QSize size) {
    if(size.isEmpty())
        return false;
    return qimgv_engine_sharpen(pixels.data(), pixels.size(), size.width(), size.height()) == QIMGV_OK;
}
