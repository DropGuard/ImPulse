#include <QByteArray>
#include <cstddef>
#include <cstdint>

#include "components/directorymanager/enginebridge.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if(size > (size_t(1) << 20))
        return 0;
    const QByteArray arena(reinterpret_cast<const char *>(data), qsizetype(size));
    EngineBridge::Snapshot snapshot;
    (void)EngineBridge::parseListing(arena, snapshot);
    return 0;
}
