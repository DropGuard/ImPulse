#pragma once

// Deferred work as a seam: "run this after N ms, unless the context is gone".
//
// A decision that waits on time (the full-res dwell was the first) used to
// call QTimer::singleShot directly. Its test then had no way in: the delay
// was a constexpr in a .cpp, so the test slept on the wall clock, measured
// the gap with QElapsedTimer and could only see the decode that followed.
// "Late" and "lost" looked identical, and a loaded machine turned the margin
// into a flake. With the delay behind this interface, production gets the
// event loop's timers and a test gets a scheduler it fires by hand.
//
// after() hands back a handle to the one call it made. The slideshow is the
// consumer whose stop has to reach its pending tick wherever the start
// happened, and a re-arm flag cannot say "no tick is coming": without a
// handle, a consumer guards at fire time instead of cancelling — two
// spellings of one decision. Dropping a handle stops nothing; the dwell
// discards its handle every flip and its call still runs.
//
// This is the usual mock-clock shape (Chromium's TaskEnvironment MOCK_TIME,
// asio's test executors), not a new mechanism: it carries no thread, no queue
// of its own and no global, and the production implementation is one timer.
// The context follows Qt's own rule: a callback whose context object has been
// destroyed never runs.

#include <QObject>
#include <QPointer>
#include <QTimer>
#include <functional>

// A handle to one deferred call. cancel() stops a call that has not fired;
// active() says whether it may still fire. Value-copied freely, and every
// copy controls the same call. A call whose context object has been
// destroyed is finished, exactly as the seam's context rule states.
class ScheduledCall {
  public:
    ScheduledCall() = default;
    static ScheduledCall from(std::function<void()> cancel, std::function<bool()> active) {
        ScheduledCall call;
        call.m_cancel = std::move(cancel);
        call.m_active = std::move(active);
        return call;
    }
    void cancel() {
        if(m_cancel)
            m_cancel();
    }
    bool active() const {
        return m_active ? m_active() : false;
    }

  private:
    std::function<void()> m_cancel;
    std::function<bool()> m_active;
};

class Scheduler {
  public:
    virtual ~Scheduler() = default;
    virtual ScheduledCall after(int ms, QObject *context, std::function<void()> task) = 0;
};

// Production: the event loop's timers, exactly as before the seam existed.
class QtScheduler final : public Scheduler {
  public:
    ScheduledCall after(int ms, QObject *context, std::function<void()> task) override {
        // The timer is a child of the context, so a destroyed context takes
        // its pending tick with it — the drop rule singleShot obeyed. It
        // deletes itself once fired; the handle's QPointer answers
        // accordingly, and a discarded handle cancels nothing.
        auto *timer = new QTimer(context);
        timer->setSingleShot(true);
        QObject::connect(timer, &QTimer::timeout, context, std::move(task));
        QObject::connect(timer, &QTimer::timeout, timer, &QObject::deleteLater);
        timer->start(ms);
        QPointer<QTimer> guard(timer);
        return ScheduledCall::from(
            [guard] {
                if(guard)
                    guard->stop();
            },
            [guard] {
                return guard && guard->isActive();
            });
    }
    // Stateless, so one instance serves every owner that is not handed another.
    static QtScheduler &instance() {
        static QtScheduler scheduler;
        return scheduler;
    }
};
