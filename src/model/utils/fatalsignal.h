#pragma once

#include <QString>

namespace FatalSignal {

// On Linux, append a marker line to logPath for fatal signals (SIGSEGV,
// SIGBUS, SIGILL, SIGFPE, SIGABRT) before the default action terminates the
// process. On Windows, record unhandled access violations and similar fatal
// exceptions through SetUnhandledExceptionFilter. Handlers already owned by
// another runtime (for example ASan) are left untouched. Other platforms are a
// no-op. Returns false only when setup of the marker file or filter fails.
bool install(const QString &logPath);

} // namespace FatalSignal
