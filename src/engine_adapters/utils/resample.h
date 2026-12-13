#pragma once

#include <QSize>
#include <span>

namespace EngineResample {
// Borrow disjoint, tightly packed opaque or premultiplied 32-bit pixel buffers.
[[nodiscard]] bool resize(std::span<const uchar> src, QSize size, std::span<uchar> dst, QSize target);
// Apply unsharp masking in place to tightly packed opaque 32-bit pixels.
[[nodiscard]] bool sharpen(std::span<uchar> pixels, QSize size);
}
