#include "scheduler.h"
#include <QPointer>
#include <QTimer>

namespace {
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
};
}

Scheduler &Scheduler::instance() {
    static QtScheduler scheduler;
    return scheduler;
}
