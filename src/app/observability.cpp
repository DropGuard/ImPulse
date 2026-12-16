#include "observability.h"

#include "components/directorymanager/enginebridge.h"
#include "utils/diagnostics.h"
#include "utils/filelog.h"

#include <QDebug>

namespace Observability {

std::unique_ptr<Diagnostics::Session> install(const QString &cacheDir) {
    FileLog::install(cacheDir + "/logs");
    if(!EngineBridge::installLogSink(FileLog::rustSink()))
        qWarning() << "Rust log sink unavailable, keeping the existing logger";
    return std::make_unique<Diagnostics::Session>(cacheDir + "/diagnostics");
}

} // namespace Observability
