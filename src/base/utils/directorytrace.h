#pragma once

// Opt-in textual timing lines ([dir-trace]) for developer logs. Structured
// metrics and Perfetto traces live in Diagnostics; both flags use exact "1".
#include <QDebug>
#include <QElapsedTimer>

#include "utils/envflags.h"

namespace DirectoryTrace {

inline bool enabled() {
    static const bool on = environmentFlag("QIMGV_DIR_TRACE");
    return on;
}

inline QElapsedTimer timer() {
    QElapsedTimer clock;
    if(enabled())
        clock.start();
    return clock;
}

} // namespace DirectoryTrace
