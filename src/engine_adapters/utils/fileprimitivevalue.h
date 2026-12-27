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
}
