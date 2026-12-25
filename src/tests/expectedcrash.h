#pragma once

#include <QtGlobal>
#if defined(Q_OS_LINUX)
#include <sys/prctl.h>
#elif defined(Q_OS_UNIX)
#include <sys/resource.h>
#endif

// Call only in the child immediately before an intentional fatal path.
// Linux ignores RLIMIT_CORE when core_pattern pipes dumps to a service.
inline void suppressExpectedCoreDump() {
#if defined(Q_OS_LINUX)
    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
#elif defined(Q_OS_UNIX)
    const rlimit noCore{0, 0};
    setrlimit(RLIMIT_CORE, &noCore);
#endif
}
