module;
#include <QElapsedTimer>
#include "qtvaluefwd.h"
#include <QtCore/qobjectdefs.h>

export module impulse.runtime;

export {
    namespace ThreadContract {
    // Object affinity remains meaningful without an application/event loop.
    void requireOwner(const QObject *object, const char *operation);
    // Only Settings permits single-threaded startup before the application exists.
    void requireApplication(const char *operation, bool allowBeforeApplication = false);
    }

    extern const QVersionNumber appVersion;
    QString buildOptionsText();
    qint64 stallThresholdMs();
    qint64 startupMs();
    bool environmentFlag(const char *name);
    namespace DirectoryTrace {
    bool enabled();
    QElapsedTimer timer();
    }
}
