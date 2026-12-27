module;
#include "mediafwd.h"
#include <QtGlobal>
#include <cstdint>
#include <optional>
#include <span>

export module impulse.media;

export {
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

    namespace EngineResample {
    // Borrow disjoint, tightly packed opaque or premultiplied 32-bit pixel buffers.
    [[nodiscard]] bool resize(std::span<const uchar> src, QSize size, std::span<uchar> dst, QSize target);
    // Apply unsharp masking in place to tightly packed opaque 32-bit pixels.
    [[nodiscard]] bool sharpen(std::span<uchar> pixels, QSize size);
    }

    // Synchronous metadata-only reader, callable from any worker.
    QHash<QString, QString> pngTextKeys(const QString &path) noexcept;
}
