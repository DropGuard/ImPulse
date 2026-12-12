#pragma once
#include <QString>
#include "fileoperationtypes.h"

namespace EngineFilePrimitives {
using EngineFile::DisplaceOperation;
using EngineFile::ResultCode;
using EngineFile::TransferOperation;

struct [[nodiscard]] Result {
    int code = 10;
    int nativeError = 0;
    QString detail;
    QString path;
    bool sourceRemoved = false;
};
// Stateless and synchronous. Rust owns the no-replace rename and backup claim.
Result restoreTimestamps(const QString &path, qint64 modifiedMs, qint64 accessedMs) noexcept;
Result displace(DisplaceOperation operation, const QString &source, const QString &destination = {}) noexcept;
Result transfer(const QString &source, const QString &destination, TransferOperation operation,
                bool overwrite) noexcept;
}
