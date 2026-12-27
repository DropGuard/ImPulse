#include "observability.h"

#include "components/directorymanager/enginebridge.h"

#include <QDebug>

import impulse.logging;

namespace Observability {

void installLogging(const QString &cacheDir) {
    FileLog::install(cacheDir + "/logs");
    if(!EngineBridge::installLogSink(FileLog::rustSink()))
        qWarning() << "Rust log sink unavailable, keeping the existing logger";
}

} // namespace Observability
