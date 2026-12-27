module;
#include <QByteArray>

#include "qimgv_engine.h"

#include <cstddef>

module impulse.media;

// The Qt-facing enum keeps the raw ABI private to engine_adapters. Pin every
// value here because the adapter below deliberately uses one checked cast.
static_assert(int(EngineMetaProbe::Format::Unknown) == QIMGV_FMT_UNKNOWN);
static_assert(int(EngineMetaProbe::Format::Jpeg) == QIMGV_FMT_JPEG);
static_assert(int(EngineMetaProbe::Format::Png) == QIMGV_FMT_PNG);
static_assert(int(EngineMetaProbe::Format::Gif) == QIMGV_FMT_GIF);
static_assert(int(EngineMetaProbe::Format::WebP) == QIMGV_FMT_WEBP);
static_assert(int(EngineMetaProbe::Format::Avif) == QIMGV_FMT_AVIF);
static_assert(int(EngineMetaProbe::Format::Jxl) == QIMGV_FMT_JXL);
static_assert(int(EngineMetaProbe::Format::Bmp) == QIMGV_FMT_BMP);
static_assert(int(EngineMetaProbe::Format::Tiff) == QIMGV_FMT_TIFF);

std::optional<EngineMetaProbe::Result> EngineMetaProbe::probeCapturedBytes(const QByteArray &bytes) {
    qimgv_probe_result raw{};
    const auto *data = reinterpret_cast<const std::uint8_t *>(bytes.constData());
    const auto length = static_cast<std::size_t>(bytes.size());
    if(qimgv_engine_probe_bytes(data, length, &raw) != QIMGV_OK)
        return std::nullopt;
    if(raw.format < QIMGV_FMT_UNKNOWN || raw.format > QIMGV_FMT_TIFF)
        return std::nullopt;
    return Result{static_cast<Format>(raw.format), raw.animated != 0, raw.orientation,
                  static_cast<std::uint32_t>(raw.width), static_cast<std::uint32_t>(raw.height)};
}
