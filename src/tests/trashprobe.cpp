#include "utils/fileopresult.h"
#include "stack_test_helpers.h"

import impulse.files;

namespace coretest {
Capability trashOnThisMount(const QString &baseDir) {
    const QString probeFile = baseDir + QStringLiteral("/trash-capability-probe.txt");
    if(!QFile(probeFile).open(QIODevice::WriteOnly))
        return {false, QStringLiteral("could not stage the trash probe file in ") + baseDir};
    FileOpResult result = FileOpResult::OTHER_ERROR;
    FileOperations::moveToTrash(probeFile, result);
    if(result != FileOpResult::SUCCESS)
        return {false, QStringLiteral("moveToTrash unavailable on this filesystem topology (no writable top-level "
                                      "trash for the fixture mount)")};
    return {true, QString()};
}
} // namespace coretest
