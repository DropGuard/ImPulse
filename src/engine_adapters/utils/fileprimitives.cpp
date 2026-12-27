module;
#include "callbackboundary.h"
#include "fileprimitivevalue.h"
#include "engineoperations.h"

module impulse.fileprimitives;

namespace {
void receiveResult(void *user, const EngineSeam::FileResultView &view) noexcept {
    CallbackBoundary::invoke([&] {
        auto &result = *static_cast<EngineFilePrimitives::Result *>(user);
        result.code = view.code;
        result.nativeError = view.nativeError;
        result.detail =
            QString::fromUtf8(reinterpret_cast<const char *>(view.detail.data), qsizetype(view.detail.size));
        result.path = QString::fromUtf8(reinterpret_cast<const char *>(view.path.data), qsizetype(view.path.size));
        result.sourceRemoved = view.sourceRemoved;
    });
}
void acceptStatus(EngineFilePrimitives::Result &result, EngineSeam::Status status) {
    if(!status.ok())
        result.detail = QString::fromUtf8(status.detail);
}
}

EngineFilePrimitives::Result EngineFilePrimitives::transfer(const QString &source, const QString &destination,
                                                            TransferOperation operation, bool overwrite) noexcept try {
    const QByteArray from = source.toUtf8();
    const QByteArray to = destination.toUtf8();
    Result result;
    acceptStatus(result, EngineSeam::transfer(from.constData(), to.constData(), operation, overwrite,
                                              {&receiveResult, &result}));
    return result;
} catch(...) {
    qFatal("file transfer value conversion failed");
}

EngineFilePrimitives::Result EngineFilePrimitives::displace(DisplaceOperation operation, const QString &source,
                                                            const QString &destination) noexcept try {
    const QByteArray from = source.toUtf8();
    const QByteArray to = destination.toUtf8();
    Result result;
    acceptStatus(result, EngineSeam::displace(operation, from.constData(), to.constData(), {&receiveResult, &result}));
    return result;
} catch(...) {
    qFatal("file displacement value conversion failed");
}

EngineFilePrimitives::Result EngineFilePrimitives::restoreTimestamps(const QString &path, qint64 modifiedMs,
                                                                     qint64 accessedMs) noexcept try {
    const QByteArray encoded = path.toUtf8();
    Result result;
    acceptStatus(result,
                 EngineSeam::restoreTimestamps(encoded.constData(), modifiedMs, accessedMs, {&receiveResult, &result}));
    return result;
} catch(...) {
    qFatal("timestamp value conversion failed");
}
