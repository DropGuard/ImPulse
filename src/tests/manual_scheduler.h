#pragma once

// The test half of utils/scheduler.h: deferred work is recorded, never run by
// the clock. A test reads what was scheduled (the delay, how many are
// pending) and fires it when the test decides, so a time-based decision is
// pinned as a sequence of facts instead of a wall-clock gap.
//
// Firing keeps Qt's context rule: a task whose context object is gone is
// dropped, exactly as QTimer::singleShot drops it. A handle's cancel() takes
// its one recorded call back out; handles are test-local, like the scheduler
// they point into.

#include <QObject>
#include <QPointer>
#include <algorithm>
#include <functional>
#include <vector>

#include "utils/scheduler.h"

class ManualScheduler final : public Scheduler {
  public:
    struct Pending {
        int ms = 0;
        QPointer<QObject> context;
        std::function<void()> task;
        quint64 id = 0;
    };

    ScheduledCall after(int ms, QObject *context, std::function<void()> task) override {
        const quint64 id = ++m_nextId;
        m_pending.push_back(Pending{ms, context, std::move(task), id});
        return ScheduledCall::from(
            [this, id] {
                cancelId(id);
            },
            [this, id] {
                return holdsId(id);
            });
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
    void cancelId(quint64 id) {
        m_pending.erase(std::remove_if(m_pending.begin(), m_pending.end(),
                                       [id](const Pending &p) {
                                           return p.id == id;
                                       }),
                        m_pending.end());
    }
    bool holdsId(quint64 id) const {
        return std::any_of(m_pending.cbegin(), m_pending.cend(), [id](const Pending &p) {
            return p.id == id;
        });
    }

    std::vector<Pending> m_pending;
    quint64 m_nextId = 0;
};
