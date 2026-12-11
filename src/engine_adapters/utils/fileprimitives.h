#pragma once
#include <QString>

namespace EngineFilePrimitives {
enum class ResultCode : int {
    Success = 0,
    DestinationFileExists = 1,
    DestinationDirExists = 2,
    SourceNotWritable = 3,
    DestinationNotWritable = 4,
    SourceDoesNotExist = 5,
    DestinationDoesNotExist = 6,
    DirectoryNotEmpty = 7,
    NothingToDo = 8,
    SourceNotRemoved = 9,
    OtherError = 10,
};

enum class DisplaceOperation {
    RenameNoReplace = 0,
    Backup = 1,
    Restore = 2,
};

enum class TransferOperation {
    Copy = 0,
    Move = 1,
    Rename = 2,
    LegacyCopyRemoveMove = 3,
    LegacyCopyToDirectory = 4,
};

struct Result {
    int code = 10;
    int nativeError = 0;
    QString detail;
    QString path;
    bool sourceRemoved = false;
};
// Stateless and synchronous. Rust owns the no-replace rename and backup claim.
Result restoreTimestamps(const QString &path, qint64 modifiedMs, qint64 accessedMs);
Result displace(DisplaceOperation operation, const QString &source, const QString &destination = {});
Result transfer(const QString &source, const QString &destination, TransferOperation operation, bool overwrite);
}
