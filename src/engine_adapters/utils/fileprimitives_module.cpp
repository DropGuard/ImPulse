module;
#include "fileoperationtypes.h"
#include "fileprimitivefwd.h"
#include <QtContainerFwd>

export module impulse.fileprimitives;

export {
    namespace EngineFilePrimitives {
    using EngineFile::DisplaceOperation;
    using EngineFile::TransferOperation;
    // Stateless and synchronous. Rust owns the no-replace rename and backup claim.
    Result restoreTimestamps(const QString &path, qint64 modifiedMs, qint64 accessedMs) noexcept;
    Result displace(DisplaceOperation operation, const QString &source, const QString &destination) noexcept;
    Result transfer(const QString &source, const QString &destination, TransferOperation operation,
                    bool overwrite) noexcept;
    }
}
