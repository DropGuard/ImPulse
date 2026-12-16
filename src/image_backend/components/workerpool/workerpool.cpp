#include "workerpool.h"
#include <algorithm>
#include <QRunnable>
#include <QThread>
#include "utils/schedlog.h"
#include "utils/diagnostics.h"

namespace {
class PoolLockCallbackScope;
extern thread_local const PoolLockCallbackScope *poolLockCallback;

class PoolLockCallbackScope {
  public:
    explicit PoolLockCallbackScope(const WorkerPool *pool) : m_pool(pool), m_previous(poolLockCallback) {
        for(const PoolLockCallbackScope *callback = poolLockCallback; callback; callback = callback->previous())
            if(callback->pool() == pool)
                qFatal("nested callback under the same WorkerPool mutex");
        poolLockCallback = this;
    }
    ~PoolLockCallbackScope() {
        poolLockCallback = m_previous;
    }
    const WorkerPool *pool() const {
        return m_pool;
    }
    const PoolLockCallbackScope *previous() const {
        return m_previous;
    }

  private:
    const WorkerPool *m_pool;
    const PoolLockCallbackScope *m_previous;
};

thread_local const PoolLockCallbackScope *poolLockCallback = nullptr;

void assertNoPoolLockCallbackReentry(const WorkerPool *pool, const char *api) {
    for(const PoolLockCallbackScope *callback = poolLockCallback; callback; callback = callback->previous())
        if(callback->pool() == pool)
            qFatal("WorkerPool::%s re-entered from a callback running under the pool mutex", api);
}

/*
 * The callback owns no pool state. It may use another WorkerPool, but a call
 * back into this one would deadlock on its non-recursive registry mutex.
 */
} // namespace

class WorkerPool::Task final : public QRunnable {
  public:
    Task(WorkerPool &pool, PoolOwner taskOwner, std::unique_ptr<PoolJob> taskJob, bool serialLane)
        : owner(taskOwner), job(std::move(taskJob)), serial(serialLane), m_pool(pool) {
        // Qt may already hold this adapter when drain() takes its job. Do not
        // let Qt delete it behind the registry's back (or introduce tryTake's
        // auto-delete ABA hazard). A taken adapter is deleted by drain(); one
        // Qt has dequeued reclaims itself in run(), even if its job is now null.
        setAutoDelete(false);
    }

    void run() override {
        std::unique_ptr<Task> self(this);
        m_pool.execute(*this);
    }

    PoolOwner owner;
    std::unique_ptr<PoolJob> job;
    bool serial;
    bool running = false; // only changes under the pool's mutex
    qint64 queuedUs = 0;
    bool foreground = false;

  private:
    WorkerPool &m_pool;
};

WorkerPool::WorkerPool(int threadCount) : m_threadCount(std::max(1, threadCount)) {
    m_workers.setMaxThreadCount(m_threadCount);
    m_serialWorker.setMaxThreadCount(1);
    // waitForOwner/All use our job barrier, leaving Qt's workers alive between
    // waves. Only destruction calls waitForDone() and joins the Qt pools.
    m_workers.setExpiryTimeout(-1);
    m_serialWorker.setExpiryTimeout(-1);
}

WorkerPool::~WorkerPool() {
    assertNoPoolLockCallbackReentry(this, "destructor");
    {
        PoolLock lock(m_mutex);
        m_stopping = true;
        // Unlike finite jobs, a pipeline can be asleep waiting for demand.
        // Its cancellation hook changes that predicate and wakes it explicitly.
        for(const Task *task : m_tasks)
            if(task->running && task->serial) {
                PoolLockCallbackScope callbackScope(this);
                task->job->requestCancelLocked();
            }
    }
    // No application mutex spans a Qt wait. Keep the registry and observer
    // alive until both pools have finished, including empty drained adapters.
    // Queued jobs reach execute() only to be discarded while stopping.
    m_workers.waitForDone();
    m_serialWorker.waitForDone();
}

void WorkerPool::submit(PoolOwner owner, int priority, std::unique_ptr<PoolJob> job) {
    enqueue(owner, priority, std::move(job), false);
}

void WorkerPool::submitSerial(PoolOwner owner, std::unique_ptr<PoolJob> job) {
    enqueue(owner, 0, std::move(job), true);
}

void WorkerPool::enqueue(PoolOwner owner, int priority, std::unique_ptr<PoolJob> job, bool serial) {
    assertNoPoolLockCallbackReentry(this, "submit");
    if(!job)
        qFatal("WorkerPool: null job");
    // Transfer a QObject job out of its submitting thread while that thread
    // still owns it. A detached job has no event loop or parent owner; drain
    // can return it safely, or the selected worker can adopt it below.
    if(auto *object = dynamic_cast<QObject *>(job.get())) {
        if(object->parent() || !object->children().isEmpty() ||
           (object->thread() && object->thread() != QThread::currentThread()))
            qFatal("WorkerPool: QObject job must be childless and owned by the submitting thread");
        object->moveToThread(nullptr);
        if(object->thread())
            qFatal("WorkerPool: QObject job detach failed");
    }
    auto task = std::make_unique<Task>(*this, owner, std::move(job), serial);
    task->queuedUs = Diagnostics::nowUs();
    task->foreground = priority >= 2;
    {
        PoolLock lock(m_mutex);
        m_tasks.push_back(task.get());
        ++m_unobserved[owner]; // outstanding until observed, however it ends
        (serial ? m_serialWorker : m_workers).start(task.release(), priority);
    }
    // Logged outside the lock: a stderr write must not pace the workers.
    qCDebug(lcSchedPool) << "submit owner" << static_cast<int>(owner) << "prio" << priority << "serial" << serial;
}

std::vector<std::unique_ptr<PoolJob>> WorkerPool::drain(PoolOwner owner) {
    assertNoPoolLockCallbackReentry(this, "drain");
    std::vector<std::unique_ptr<PoolJob>> taken;
    {
        PoolLock lock(m_mutex);
        for(auto it = m_tasks.begin(); it != m_tasks.end();) {
            Task *task = *it;
            if(task->owner != owner || task->running) {
                ++it;
                continue;
            }
            taken.push_back(std::move(task->job));
            // A false tryTake can mean Qt has dequeued the adapter and run()
            // is waiting for m_mutex, not that the job has started. Leave that
            // empty adapter to Qt; it will execute a no-op and reclaim itself.
            if((task->serial ? m_serialWorker : m_workers).tryTake(task))
                delete task;
            it = m_tasks.erase(it);
            --m_unobserved[owner]; // never started: no queued delivery to observe
        }
    }
    if(!taken.empty())
        qCDebug(lcSchedPool) << "drain owner" << static_cast<int>(owner) << "took" << taken.size();
    m_idle.notify_all();
    return taken;
}

void WorkerPool::cancel(PoolOwner owner) {
    assertNoPoolLockCallbackReentry(this, "cancel");
    PoolLock lock(m_mutex);
    for(const Task *task : m_tasks)
        if(task->owner == owner) {
            PoolLockCallbackScope callbackScope(this);
            task->job->requestCancelLocked();
        }
    // requestCancelLocked() also wakes any sleeping serial job through its
    // onCancelLocked() hook.
}

bool WorkerPool::anyQueuedOrRunning(PoolOwner owner, const std::function<bool(const PoolJob &)> &match) const {
    assertNoPoolLockCallbackReentry(this, "hasQueuedOrRunning");
    PoolLock lock(m_mutex);
    for(const Task *task : m_tasks) {
        if(task->owner != owner)
            continue;
        PoolLockCallbackScope callbackScope(this);
        if(match(*task->job))
            return true;
    }
    return false;
}

bool WorkerPool::hasOutstandingWork(PoolOwner owner) const {
    assertNoPoolLockCallbackReentry(this, "hasOutstandingWork");
    // One lock for the whole answer: observation and retirement share it.
    PoolLock lock(m_mutex);
    const auto it = m_unobserved.find(owner);
    if(it != m_unobserved.end() && it->second > 0)
        return true;
    return !ownerIdle(owner);
}

void WorkerPool::waitForOwner(PoolOwner owner) {
    assertNoPoolLockCallbackReentry(this, "waitForOwner");
    PoolLock lock(m_mutex);
    while(!ownerIdle(owner))
        lock.wait(m_idle);
}

void WorkerPool::waitForAll() {
    assertNoPoolLockCallbackReentry(this, "waitForAll");
    PoolLock lock(m_mutex);
    while(!allIdle())
        lock.wait(m_idle);
}

void WorkerPool::execute(Task &task) {
    PoolLock lock(m_mutex);
    if(!task.job)
        return; // drain() already handed this job back; only its adapter remains
    const PoolOwner owner = task.owner;
    // THE START CHECKPOINT: marking a queued job and entering running are one
    // atomic decision relative to cancel()/drain()/dedup, not Qt's dequeue.
    // A marked job never runs or reports; one already running still delivers.
    const bool discard = m_stopping || task.job->cancelRequested();
    if(discard) {
        --m_unobserved[owner]; // no run, no report, nothing to observe
    } else {
        task.running = true;
        lock.unlock(); // never hold application state across run()
        const auto started = Diagnostics::nowUs();
        const auto id = Diagnostics::nextId();
        task.job->m_jobId = id;
        if(started)
            Diagnostics::record(task.foreground ? Diagnostics::Metric::ForegroundQueue
                                                : Diagnostics::Metric::BackgroundQueue,
                                task.queuedUs, id, started);
        qCDebug(lcSchedPool) << "run owner" << static_cast<int>(owner);
        if(auto *object = dynamic_cast<QObject *>(task.job.get())) {
            object->moveToThread(QThread::currentThread());
            if(object->thread() != QThread::currentThread())
                qFatal("WorkerPool: QObject job adoption failed");
        }
        task.job->run();
        if(started) {
            if(owner == PoolOwner::Loader)
                Diagnostics::record(Diagnostics::Metric::Loader, started, id);
            else if(owner == PoolOwner::Thumbnailer)
                Diagnostics::record(Diagnostics::Metric::Thumbnail, started, id);
            else if(owner == PoolOwner::Scaler)
                Diagnostics::record(Diagnostics::Metric::Scaler, started, id);
        }
        // The same worker posts this after the job's own queued delivery. The
        // constructing thread therefore observes its result before this count
        // clears. Waiting for destruction does not pump that thread's events.
        QMetaObject::invokeMethod(
            &m_completionObserver,
            [this, owner] {
                PoolLock completionLock(m_mutex);
                --m_unobserved[owner];
            },
            Qt::QueuedConnection);
        lock.lock();
    }
    // Remove the job from query/cancel before destruction, but keep waiters
    // blocked through that destruction. All three transitions share m_mutex.
    m_tasks.remove(&task);
    ++m_retiring[owner];
    auto job = std::move(task.job);
    lock.unlock();
    job.reset(); // the pool is the single deleter, outside its state lock
    lock.lock();
    if(--m_retiring[owner] == 0)
        m_retiring.erase(owner);
    m_idle.notify_all();
}

bool WorkerPool::ownerIdle(PoolOwner owner) const {
    if(m_retiring.find(owner) != m_retiring.end())
        return false;
    return std::none_of(m_tasks.begin(), m_tasks.end(), [owner](const Task *task) {
        return task->owner == owner;
    });
}

bool WorkerPool::allIdle() const {
    return m_tasks.empty() && m_retiring.empty();
}
