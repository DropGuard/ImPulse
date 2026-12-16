#pragma once

#include <QString>

namespace FatalSignal {

// On Linux, append a marker line to logPath for fatal signals (SIGSEGV,
// SIGBUS, SIGILL, SIGFPE, SIGABRT) before the default action terminates the
// process. Signals already owned by another runtime (for example ASan) are
// left untouched. Other platforms are a no-op. Returns false only when Linux
// installation fails.
bool install(const QString &logPath);

} // namespace FatalSignal
