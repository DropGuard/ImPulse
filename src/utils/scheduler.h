#pragma once

// Deferred work as a seam: "run this after N ms, unless the context is gone".
//
// A decision that waits on time (the full-res dwell is the first) used to call
// QTimer::singleShot directly. Its test then had no way in: the delay was a
// constexpr in a .cpp, so the test slept on the wall clock, measured the gap
// with QElapsedTimer and could only see the decode that followed. "Late" and
// "lost" looked identical, and a loaded machine turned the margin into a flake.
// With the delay behind this interface, production gets exactly the old
// QTimer::singleShot and a test gets a scheduler it fires by hand.
//
// This is the usual mock-clock shape (Chromium's TaskEnvironment MOCK_TIME,
// asio's test executors), not a new mechanism: it carries no thread, no queue
// of its own and no global, and the production implementation is one line.
// The context follows Qt's own rule: a callback whose context object has been
// destroyed never runs.

#include <QObject>
#include <QTimer>
#include <functional>

class Scheduler {
  public:
    virtual ~Scheduler() = default;
    virtual void after(int ms, QObject *context, std::function<void()> task) = 0;
};

// Production: the event loop's timers, exactly as before the seam existed.
class QtScheduler final : public Scheduler {
  public:
    void after(int ms, QObject *context, std::function<void()> task) override {
        QTimer::singleShot(ms, context, std::move(task));
    }
    // Stateless, so one instance serves every owner that is not handed another.
    static QtScheduler &instance() {
        static QtScheduler scheduler;
        return scheduler;
    }
};
