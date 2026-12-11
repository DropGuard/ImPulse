#include "fileprimitives.h"
#include "qimgv_engine.h"

static_assert(int(EngineFilePrimitives::ResultCode::Success) == QIMGV_FILE_RESULT_SUCCESS);
static_assert(int(EngineFilePrimitives::ResultCode::DestinationFileExists) ==
              QIMGV_FILE_RESULT_DESTINATION_FILE_EXISTS);
static_assert(int(EngineFilePrimitives::ResultCode::DestinationDirExists) == QIMGV_FILE_RESULT_DESTINATION_DIR_EXISTS);
static_assert(int(EngineFilePrimitives::ResultCode::SourceNotWritable) == QIMGV_FILE_RESULT_SOURCE_NOT_WRITABLE);
static_assert(int(EngineFilePrimitives::ResultCode::DestinationNotWritable) ==
              QIMGV_FILE_RESULT_DESTINATION_NOT_WRITABLE);
static_assert(int(EngineFilePrimitives::ResultCode::SourceDoesNotExist) == QIMGV_FILE_RESULT_SOURCE_DOES_NOT_EXIST);
static_assert(int(EngineFilePrimitives::ResultCode::DestinationDoesNotExist) ==
              QIMGV_FILE_RESULT_DESTINATION_DOES_NOT_EXIST);
static_assert(int(EngineFilePrimitives::ResultCode::DirectoryNotEmpty) == QIMGV_FILE_RESULT_DIRECTORY_NOT_EMPTY);
static_assert(int(EngineFilePrimitives::ResultCode::NothingToDo) == QIMGV_FILE_RESULT_NOTHING_TO_DO);
static_assert(int(EngineFilePrimitives::ResultCode::SourceNotRemoved) == QIMGV_FILE_RESULT_SOURCE_NOT_REMOVED);
static_assert(int(EngineFilePrimitives::ResultCode::OtherError) == QIMGV_FILE_RESULT_OTHER_ERROR);
static_assert(int(EngineFilePrimitives::DisplaceOperation::RenameNoReplace) == QIMGV_FILE_DISPLACE_RENAME_NO_REPLACE);
static_assert(int(EngineFilePrimitives::DisplaceOperation::Backup) == QIMGV_FILE_DISPLACE_BACKUP);
static_assert(int(EngineFilePrimitives::DisplaceOperation::Restore) == QIMGV_FILE_DISPLACE_RESTORE);
static_assert(int(EngineFilePrimitives::TransferOperation::Copy) == QIMGV_FILE_TRANSFER_COPY);
static_assert(int(EngineFilePrimitives::TransferOperation::Move) == QIMGV_FILE_TRANSFER_MOVE);
static_assert(int(EngineFilePrimitives::TransferOperation::Rename) == QIMGV_FILE_TRANSFER_RENAME);
static_assert(int(EngineFilePrimitives::TransferOperation::LegacyCopyRemoveMove) ==
              QIMGV_FILE_TRANSFER_LEGACY_COPY_REMOVE_MOVE);
static_assert(int(EngineFilePrimitives::TransferOperation::LegacyCopyToDirectory) ==
              QIMGV_FILE_TRANSFER_LEGACY_COPY_TO_DIRECTORY);

namespace {
extern "C" void receiveResult(void *user, int code, int nativeError, const uint8_t *detail, size_t detailLength,
                              const uint8_t *path, size_t pathLength, int sourceRemoved) {
    auto *result = static_cast<EngineFilePrimitives::Result *>(user);
    result->code = code;
    result->nativeError = nativeError;
    result->detail = QString::fromUtf8(reinterpret_cast<const char *>(detail), qsizetype(detailLength));
    result->path = QString::fromUtf8(reinterpret_cast<const char *>(path), qsizetype(pathLength));
    result->sourceRemoved = sourceRemoved != 0;
}

template <typename Invoke> EngineFilePrimitives::Result invokeWithResult(Invoke &&invoke) {
    EngineFilePrimitives::Result result;
    // Each Rust entry invokes this callback synchronously before returning.
    // Copy the borrowed payload once; on an ABI-level refusal, the thread-local
    // diagnostic is still valid on this calling thread.
    const int status = invoke(&receiveResult, &result);
    if(status != QIMGV_OK)
        result.detail = QString::fromUtf8(qimgv_last_error());
    return result;
}
}

EngineFilePrimitives::Result EngineFilePrimitives::transfer(const QString &source, const QString &destination,
                                                            TransferOperation operation, bool overwrite) {
    const QByteArray from = source.toUtf8();
    const QByteArray to = destination.toUtf8();
    return invokeWithResult([&](qimgv_file_result_fn callback, void *user) {
        return qimgv_file_transfer(from.constData(), to.constData(), int(operation), overwrite ? 1 : 0, callback, user);
    });
}

EngineFilePrimitives::Result EngineFilePrimitives::displace(DisplaceOperation operation, const QString &source,
                                                            const QString &destination) {
    const QByteArray from = source.toUtf8();
    const QByteArray to = destination.toUtf8();
    return invokeWithResult([&](qimgv_file_result_fn callback, void *user) {
        return qimgv_file_displace(int(operation), from.constData(), to.constData(), callback, user);
    });
}

EngineFilePrimitives::Result EngineFilePrimitives::restoreTimestamps(const QString &path, qint64 modifiedMs,
                                                                     qint64 accessedMs) {
    const QByteArray encoded = path.toUtf8();
    return invokeWithResult([&](qimgv_file_result_fn callback, void *user) {
        return qimgv_file_restore_timestamps(encoded.constData(), modifiedMs, accessedMs, callback, user);
    });
}
