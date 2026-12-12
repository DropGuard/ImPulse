#pragma once
#include <cstddef>
#include <cstdint>
#include "fileoperationtypes.h"

// Allocation-free, synchronous Rust seam. Spans and diagnostic pointers are
// borrowed only during the call (Status::detail until the next Rust call on
// this thread). Consumers must copy on the EH-enabled side. No Qt/codec values
// or allocating callbacks may enter this target.
namespace EngineSeam {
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
using FileSink = void (*)(void *, const FileResultView &) noexcept;
using TextSink = void (*)(void *, Bytes, Bytes) noexcept;
struct [[nodiscard]] Status {
    int code;
    const char *detail;
    bool ok() const noexcept {
        return code == 0;
    }
};
[[nodiscard]] Status transfer(const char *source, const char *destination, TransferOperation operation, bool overwrite,
                              FileSink sink, void *context) noexcept;
[[nodiscard]] Status displace(DisplaceOperation operation, const char *source, const char *destination, FileSink sink,
                              void *context) noexcept;
[[nodiscard]] Status restoreTimestamps(const char *path, std::int64_t modifiedMs, std::int64_t accessedMs,
                                       FileSink sink, void *context) noexcept;
[[nodiscard]] Status pngText(const char *path, TextSink sink, void *context) noexcept;
}
