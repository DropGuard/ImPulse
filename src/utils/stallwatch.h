#pragma once

// The dev stall watchdog: every event the UI thread delivers is timed, and one
// that holds the thread past a threshold leaves a named line in the log:
//   [stall] 87 ms  KeyPress -> NavigationController (depth 0)
// so a freeze is attributed to an event type and a receiver class instead of
// a feeling. Off by default; QIMGV_STALL_MS=<ms> arms it at that threshold,
// and QIMGV_DEBUG=1 arms it at 30 ms (one 30 Hz frame).
//
// It reports through qInfo, never qWarning: QT_FATAL_WARNINGS=1 is the dev
// tripwire, and a slow event is a measurement, not a defect to abort on.
//
// The timing is a pure recorder (StallWatch) so a test can drive it with a
// handler that takes a known time; ImpulseApplication is the only production
// caller, wrapping QApplication::notify.

#include <QApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QString>
#include <functional>

class StallWatch {
  public:
    struct Stall {
        qint64 ms = 0;
        QEvent::Type type = QEvent::None;
        QString receiverClass;
        int depth = 0; // 0 = delivered by the outermost loop
    };
    // threshold <= 0 means disarmed: measure() runs the handler and records nothing
    explicit StallWatch(qint64 thresholdMs);
    // the threshold the environment asks for: QIMGV_STALL_MS wins, then
    // QIMGV_DEBUG (30), else 0
    static qint64 thresholdFromEnvironment();
    bool armed() const {
        return m_threshold > 0;
    }
    // runs `deliver`, and reports it when it held the thread past the threshold
    bool measure(const QObject *receiver, const QEvent *event, const std::function<bool()> &deliver);
    // the sink; tests replace it, production logs through qInfo
    std::function<void(const Stall &)> report;

  private:
    qint64 m_threshold;
    int m_depth = 0;
};

class ImpulseApplication : public QApplication {
  public:
    ImpulseApplication(int &argc, char **argv);
    bool notify(QObject *receiver, QEvent *event) override;

  private:
    StallWatch m_watch;
};
