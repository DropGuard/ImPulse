#include "stallwatch.h"

#include <QDebug>
#include <QMetaEnum>
#include <QThread>

import impulse.diagnostics;
import impulse.runtime;

StallWatch::StallWatch(qint64 thresholdMs) : m_threshold(thresholdMs) {
    report = [](const Stall &s) {
        const auto end = Diagnostics::nowUs();
        if(end)
            Diagnostics::record(Diagnostics::Metric::GuiEvent, end - s.ms * 1000, quint64(s.type), end);
        const char *name = QMetaEnum::fromType<QEvent::Type>().valueToKey(s.type);
        qInfo().noquote() << QStringLiteral("[stall] %1 ms  %2 -> %3 (depth %4)")
                                 .arg(QString::number(s.ms),
                                      name ? QString::fromLatin1(name) : QString::number(int(s.type)), s.receiverClass,
                                      QString::number(s.depth));
    };
}

bool StallWatch::measure(const QObject *receiver, const QEvent *event, const std::function<bool()> &deliver) {
    if(!armed())
        return deliver();
    // read before delivery: the handler may delete the receiver or the event
    const QEvent::Type type = event ? event->type() : QEvent::None;
    const QString cls = receiver ? QString::fromLatin1(receiver->metaObject()->className()) : QStringLiteral("?");
    const int depth = m_depth++;
    QElapsedTimer t;
    t.start();
    const bool handled = deliver();
    const qint64 ms = t.elapsed();
    --m_depth;
    // a nested loop (a modal exec(), a drag) holds its outer event for as long
    // as the user keeps it open; only the innermost slow delivery is the stall,
    // so an event that spun its own loop is reported with its depth and the
    // reader can tell the two apart
    if(ms >= m_threshold && report)
        report(Stall{ms, type, cls, depth});
    return handled;
}

ImpulseApplication::ImpulseApplication(int &argc, char **argv) : QApplication(argc, argv), m_watch(stallThresholdMs()) {
    if(m_watch.armed())
        qInfo() << "[stall] watchdog armed:" << stallThresholdMs() << "ms";
}

bool ImpulseApplication::notify(QObject *receiver, QEvent *event) {
    // Worker-thread deliveries have their own event loops and must not
    // participate in the GUI thread's nesting depth or stall measurements.
    if(!m_watch.armed() || QThread::currentThread() != thread())
        return QApplication::notify(receiver, event);
    return m_watch.measure(receiver, event, [&] {
        return QApplication::notify(receiver, event);
    });
}
