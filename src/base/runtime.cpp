module;
#include <QCoreApplication>
#include <QStringList>
#include <QElapsedTimer>
#include <QThread>
#include <QtCore/qtenvironmentvariables.h>

module impulse.runtime;

void ThreadContract::requireOwner(const QObject *object, const char *operation) {
    if(!object || QThread::currentThread() != object->thread())
        qFatal("%s: QObject owner thread required", operation);
}

void ThreadContract::requireApplication(const char *operation, bool allowBeforeApplication) {
    const auto *app = QCoreApplication::instance();
    if(!app) {
        if(allowBeforeApplication)
            return;
        qFatal("%s: application required", operation);
    }
    requireOwner(app, operation);
}

// Milliseconds since this binary's first startup checkpoint ran. The epoch is
// the FIRST call (main entry on every real startup), not the process's exec —
// loader and static-init time ahead of main is a linker property, not an app
// cost, and measuring it would put a constant in every number.
qint64 startupMs() {
    static const QElapsedTimer clock = [] {
        QElapsedTimer c;
        c.start();
        return c;
    }();
    return clock.elapsed();
}

// All diagnostic switches require a literal 1, including the textual directory trace.
bool environmentFlag(const char *name) {
    return qgetenv(name) == QByteArrayLiteral("1");
}

bool DirectoryTrace::enabled() {
    static const bool on = environmentFlag("QIMGV_DIR_TRACE");
    return on;
}

QElapsedTimer DirectoryTrace::timer() {
    QElapsedTimer clock;
    if(enabled())
        clock.start();
    return clock;
}

qint64 stallThresholdMs() {
    bool ok = false;
    const qint64 explicitMs = qEnvironmentVariableIntValue("QIMGV_STALL_MS", &ok);
    if(ok)
        return explicitMs;
    if(environmentFlag("QIMGV_DEBUG"))
        return 30;
    return environmentFlag("QIMGV_DIAGNOSTICS") ? 100 : 0;
}

QString buildOptionsText() {
    QStringList features;
#ifdef USE_MPV
    features << "USE_MPV";
#endif
#ifdef USE_EXIV2
    features << "USE_EXIV2";
#endif
#ifdef USE_KDE_BLUR
    features << "USE_KDE_BLUR";
#endif
    if(features.isEmpty())
        features << "--";
    return "Enabled build options:\n    " + features.join("\n    ") + "\n";
}
