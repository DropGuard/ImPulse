#pragma once
#include <QCoreApplication>
#include <QObject>
#include <QThread>

namespace ThreadContract {
// Object affinity remains meaningful without an application/event loop.
inline void requireOwner(const QObject *object, const char *operation) {
    if(!object || QThread::currentThread() != object->thread())
        qFatal("%s: QObject owner thread required", operation);
}
// Only Settings permits single-threaded startup before the application exists.
inline void requireApplication(const char *operation, bool allowBeforeApplication = false) {
    const auto *app = QCoreApplication::instance();
    if(!app) {
        if(allowBeforeApplication)
            return;
        qFatal("%s: application required", operation);
    }
    requireOwner(app, operation);
}
}
