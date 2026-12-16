#pragma once
#include <cstddef>
#include <cstdint>
#include "fileoperationtypes.h"

// Allocation-free, synchronous Rust seam. Spans and diagnostic pointers are
// borrowed only during the call (Status::detail until the next Rust call on
// this thread). Consumers must copy on the EH-enabled side. No Qt/codec values
// or allocating callbacks may enter this target.
namespace EngineSeam {
inline constexpr int PngOutputBgra32 = 0;
inline constexpr int PngOutputGray8 = 1;
inline constexpr int PngOutputIndexed8 = 2;
using EngineFile::DisplaceOperation;
using EngineFile::ResultCode;
using EngineFile::TransferOperation;

struct Bytes {
    const std::uint8_t *data;
    std::size_t size;
};
struct FileResultView {
    int code;
    int nativeError;
    Bytes detail;
    Bytes path;
    bool sourceRemoved;
};
struct PngDecodeResult {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t dotsPerMeterX = 0;
    std::uint32_t dotsPerMeterY = 0;
    int srgb = 0;
    int hasAlpha = 0;
    int indexed = 0;
    std::uint8_t *palette = nullptr;
    std::size_t paletteLength = 0;
    std::uint8_t *transparency = nullptr;
    std::size_t transparencyLength = 0;
    std::uint8_t *iccProfile = nullptr;
    std::size_t iccProfileLength = 0;
};
using FileSink = void (*)(void *, const FileResultView &) noexcept;
using TextSink = void (*)(void *, Bytes, Bytes) noexcept;
// The opaque context travels with its sink so the seam never adapts one
// without the other. Rust trampolines cast the passed pointer to the pair.
struct FileCallback {
    FileSink sink = nullptr;
    void *context = nullptr;
};
struct TextCallback {
    TextSink sink = nullptr;
    void *context = nullptr;
};
struct [[nodiscard]] Status {
    int code;
    const char *detail;
    bool ok() const noexcept {
        return code == 0;
    }
};
[[nodiscard]] Status transfer(const char *source, const char *destination, TransferOperation operation, bool overwrite,
                              FileCallback callback) noexcept;
[[nodiscard]] Status displace(DisplaceOperation operation, const char *source, const char *destination,
                              FileCallback callback) noexcept;
[[nodiscard]] Status restoreTimestamps(const char *path, std::int64_t modifiedMs, std::int64_t accessedMs,
                                       FileCallback callback) noexcept;
[[nodiscard]] Status pngText(const char *path, TextCallback callback) noexcept;
[[nodiscard]] int decodePngDirect(const std::uint8_t *data, std::size_t length, std::uint8_t *output,
                                  std::size_t outputStride, int outputFormat, PngDecodeResult *result,
                                  TextCallback textCallback) noexcept;
void freePngDecodeResult(PngDecodeResult *result) noexcept;
}
