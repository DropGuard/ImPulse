#pragma once

#include <QByteArray>
#include <cstdint>
#include <optional>

namespace EngineMetaProbe {

enum class Format : int {
    Unknown = 0,
    Jpeg = 1,
    Png = 2,
    Gif = 3,
    WebP = 4,
    Avif = 5,
    Jxl = 6,
    Bmp = 7,
    Tiff = 8
};

struct Result {
    Format format = Format::Unknown;
    bool animated = false;
    int orientation = 1; // Raw EXIF orientation 1..8, not Qt transformation flags.
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

// Synchronous, worker-safe and stateless. The result owns no part of bytes;
// the caller may release or replace the capture as soon as this returns.
std::optional<Result> probeCapturedBytes(const QByteArray &bytes);

} // namespace EngineMetaProbe
