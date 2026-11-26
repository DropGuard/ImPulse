#pragma once

// The test half of utils/scheduler.h: deferred work is recorded, never run by
// the clock. A test reads what was scheduled (the delay, how many are
// pending) and fires it when the test decides, so a time-based decision is
// pinned as a sequence of facts instead of a wall-clock gap.
//
// Firing keeps Qt's context rule: a task whose context object is gone is
// dropped, exactly as QTimer::singleShot drops it.

#include <QObject>
#include <QPointer>
#include <functional>
#include <vector>

#include "utils/scheduler.h"

class ManualScheduler final : public Scheduler {
  public:
    struct Pending {
        int ms = 0;
        QPointer<QObject> context;
        std::function<void()> task;
    };

    void after(int ms, QObject *context, std::function<void()> task) override {
        m_pending.push_back(Pending{ms, context, std::move(task)});
    }

    const std::vector<Pending> &pending() const {
        return m_pending;
    }

    // Runs the oldest pending task (if its context is alive) and reports
    // whether there was one. Tasks scheduled while it runs are queued behind
    // the rest, as a real timer queue would order them.
    bool fireNext() {
        if(m_pending.empty())
            return false;
        Pending next = std::move(m_pending.front());
        m_pending.erase(m_pending.begin());
        if(next.context)
            next.task();
        return true;
    }

    // Fires everything pending now; work those tasks schedule stays pending.
    int fireAll() {
        const auto count = m_pending.size();
        for(std::size_t i = 0; i < count; ++i)
            fireNext();
        return static_cast<int>(count);
    }

  private:
    std::vector<Pending> m_pending;
};
