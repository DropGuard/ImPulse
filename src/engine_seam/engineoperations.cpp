#include "engineoperations.h"
#include "qimgv_engine.h"
#include <cstdlib>

static_assert(sizeof(EngineSeam::PngDecodeResult) == sizeof(qimgv_png_decode_result));
static_assert(offsetof(EngineSeam::PngDecodeResult, width) == offsetof(qimgv_png_decode_result, width));
static_assert(offsetof(EngineSeam::PngDecodeResult, height) == offsetof(qimgv_png_decode_result, height));
static_assert(offsetof(EngineSeam::PngDecodeResult, dotsPerMeterX) ==
              offsetof(qimgv_png_decode_result, dots_per_meter_x));
static_assert(offsetof(EngineSeam::PngDecodeResult, dotsPerMeterY) ==
              offsetof(qimgv_png_decode_result, dots_per_meter_y));
static_assert(offsetof(EngineSeam::PngDecodeResult, srgb) == offsetof(qimgv_png_decode_result, srgb));
static_assert(offsetof(EngineSeam::PngDecodeResult, hasAlpha) == offsetof(qimgv_png_decode_result, has_alpha));
static_assert(offsetof(EngineSeam::PngDecodeResult, indexed) == offsetof(qimgv_png_decode_result, indexed));
static_assert(offsetof(EngineSeam::PngDecodeResult, palette) == offsetof(qimgv_png_decode_result, palette));
static_assert(offsetof(EngineSeam::PngDecodeResult, paletteLength) == offsetof(qimgv_png_decode_result, palette_len));
static_assert(offsetof(EngineSeam::PngDecodeResult, transparency) == offsetof(qimgv_png_decode_result, transparency));
static_assert(offsetof(EngineSeam::PngDecodeResult, transparencyLength) ==
              offsetof(qimgv_png_decode_result, transparency_len));
static_assert(offsetof(EngineSeam::PngDecodeResult, iccProfile) == offsetof(qimgv_png_decode_result, icc_profile));
static_assert(offsetof(EngineSeam::PngDecodeResult, iccProfileLength) ==
              offsetof(qimgv_png_decode_result, icc_profile_len));
static_assert(EngineSeam::PngOutputBgra32 == QIMGV_PNG_OUTPUT_BGRA32);
static_assert(EngineSeam::PngOutputGray8 == QIMGV_PNG_OUTPUT_GRAY8);
static_assert(EngineSeam::PngOutputIndexed8 == QIMGV_PNG_OUTPUT_INDEXED8);
static_assert(int(EngineSeam::ResultCode::Success) == QIMGV_FILE_RESULT_SUCCESS);
static_assert(int(EngineSeam::ResultCode::DestinationFileExists) == QIMGV_FILE_RESULT_DESTINATION_FILE_EXISTS);
static_assert(int(EngineSeam::ResultCode::DestinationDirExists) == QIMGV_FILE_RESULT_DESTINATION_DIR_EXISTS);
static_assert(int(EngineSeam::ResultCode::SourceNotWritable) == QIMGV_FILE_RESULT_SOURCE_NOT_WRITABLE);
static_assert(int(EngineSeam::ResultCode::DestinationNotWritable) == QIMGV_FILE_RESULT_DESTINATION_NOT_WRITABLE);
static_assert(int(EngineSeam::ResultCode::SourceDoesNotExist) == QIMGV_FILE_RESULT_SOURCE_DOES_NOT_EXIST);
static_assert(int(EngineSeam::ResultCode::DestinationDoesNotExist) == QIMGV_FILE_RESULT_DESTINATION_DOES_NOT_EXIST);
static_assert(int(EngineSeam::ResultCode::DirectoryNotEmpty) == QIMGV_FILE_RESULT_DIRECTORY_NOT_EMPTY);
static_assert(int(EngineSeam::ResultCode::NothingToDo) == QIMGV_FILE_RESULT_NOTHING_TO_DO);
static_assert(int(EngineSeam::ResultCode::SourceNotRemoved) == QIMGV_FILE_RESULT_SOURCE_NOT_REMOVED);
static_assert(int(EngineSeam::ResultCode::OtherError) == QIMGV_FILE_RESULT_OTHER_ERROR);
static_assert(int(EngineSeam::DisplaceOperation::RenameNoReplace) == QIMGV_FILE_DISPLACE_RENAME_NO_REPLACE);
static_assert(int(EngineSeam::DisplaceOperation::Backup) == QIMGV_FILE_DISPLACE_BACKUP);
static_assert(int(EngineSeam::DisplaceOperation::Restore) == QIMGV_FILE_DISPLACE_RESTORE);
static_assert(int(EngineSeam::TransferOperation::Copy) == QIMGV_FILE_TRANSFER_COPY);
static_assert(int(EngineSeam::TransferOperation::Move) == QIMGV_FILE_TRANSFER_MOVE);
static_assert(int(EngineSeam::TransferOperation::Rename) == QIMGV_FILE_TRANSFER_RENAME);

namespace {
void requireSpan(const std::uint8_t *data, std::size_t size) noexcept {
    if(!data && size)
        std::abort(); // Rust violated the borrowed-span protocol; no recovery.
}
struct FileDelivery {
    EngineSeam::FileSink sink = nullptr;
    void *context = nullptr;
    bool received = false;
};
extern "C" void receive(void *opaque, int code, int nativeError, const uint8_t *detail, size_t detailLength,
                        const uint8_t *path, size_t pathLength, int sourceRemoved) noexcept {
    auto &delivery = *static_cast<FileDelivery *>(opaque);
    if(delivery.received)
        std::abort(); // Each file operation has precisely one domain result.
    requireSpan(detail, detailLength);
    requireSpan(path, pathLength);
    delivery.received = true;
    delivery.sink(delivery.context,
                  {code, nativeError, {detail, detailLength}, {path, pathLength}, sourceRemoved != 0});
}
EngineSeam::Status status(int code) noexcept {
    return {code, code == QIMGV_OK ? nullptr : qimgv_last_error()};
}
EngineSeam::Status complete(int code, const FileDelivery &delivery) noexcept {
    if(code == QIMGV_OK && !delivery.received)
        std::abort();
    return status(code);
}
FileDelivery delivery(EngineSeam::FileSink sink, void *context) noexcept {
    if(!sink)
        std::abort();
    return {sink, context};
}
struct TextDelivery {
    EngineSeam::TextSink sink = nullptr;
    void *context = nullptr;
};
extern "C" void receiveText(void *opaque, const uint8_t *key, size_t keyLength, const uint8_t *value,
                            size_t valueLength) noexcept {
    const auto &delivery = *static_cast<TextDelivery *>(opaque);
    requireSpan(key, keyLength);
    requireSpan(value, valueLength);
    delivery.sink(delivery.context, {key, keyLength}, {value, valueLength});
}
}

EngineSeam::Status EngineSeam::transfer(const char *source, const char *destination, TransferOperation operation,
                                        bool overwrite, FileSink sink, void *context) noexcept {
    auto target = delivery(sink, context);
    const int code = qimgv_file_transfer(source, destination, int(operation), overwrite ? 1 : 0, &receive, &target);
    return complete(code, target);
}
EngineSeam::Status EngineSeam::displace(DisplaceOperation operation, const char *source, const char *destination,
                                        FileSink sink, void *context) noexcept {
    auto target = delivery(sink, context);
    const int code = qimgv_file_displace(int(operation), source, destination, &receive, &target);
    return complete(code, target);
}
EngineSeam::Status EngineSeam::restoreTimestamps(const char *path, std::int64_t modifiedMs, std::int64_t accessedMs,
                                                 FileSink sink, void *context) noexcept {
    auto target = delivery(sink, context);
    const int code = qimgv_file_restore_timestamps(path, modifiedMs, accessedMs, &receive, &target);
    return complete(code, target);
}
EngineSeam::Status EngineSeam::pngText(const char *path, TextSink sink, void *context) noexcept {
    if(!sink)
        std::abort();
    TextDelivery target{sink, context};
    return status(qimgv_png_text_keys(path, &receiveText, &target));
}
int EngineSeam::decodePngDirect(const std::uint8_t *data, std::size_t length, std::uint8_t *output,
                                std::size_t outputStride, int outputFormat, PngDecodeResult *result, TextSink textSink,
                                void *textContext) noexcept {
    TextDelivery target{textSink, textContext};
    return qimgv_png_decode_direct(data, length, output, outputStride, outputFormat,
                                   reinterpret_cast<qimgv_png_decode_result *>(result),
                                   textSink ? receiveText : nullptr, textSink ? &target : nullptr);
}
void EngineSeam::freePngDecodeResult(PngDecodeResult *result) noexcept {
    qimgv_png_decode_result_free(reinterpret_cast<qimgv_png_decode_result *>(result));
}
