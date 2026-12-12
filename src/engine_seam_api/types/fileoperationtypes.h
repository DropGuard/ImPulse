#pragma once

// C++ transaction vocabulary; C ABI discriminants are verified in the seam.
namespace EngineFile {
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
};

}
