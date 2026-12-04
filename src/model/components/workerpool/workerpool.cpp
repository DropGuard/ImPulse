#include "workerpool.h"
#include <algorithm>
#include "utils/schedlog.h"

WorkerPool::WorkerPool(int threadCount) {
    if(threadCount < 1)
        threadCount = 1;
    m_threadCount = threadCount;
    for(int i = 0; i < threadCount; ++i)
        m_workers.emplace_back([this] {
            workerLoop(false);
        });
    m_serialWorker = std::thread([this] {
        workerLoop(true);
    });
}

WorkerPool::~WorkerPool() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = true;
        // Unlike finite jobs, a pipeline can be asleep waiting for demand.
        // Its cancellation hook changes that predicate and wakes it explicitly.
        for(const Running &r : m_running)
            if(r.serial)
                r.job->requestCancel();
    }
    m_workAvailable.notify_all();
    for(std::thread &w : m_workers)
        w.join();
    m_serialWorker.join();
    // workers are gone, so nothing left in the queue ever ran; the pool exits
    // empty-handed rather than holding jobs whose owner may already be gone
    for(Entry &e : m_queue)
        e.job.reset();
    m_idle.notify_all();
}

void WorkerPool::submit(PoolOwner owner, int priority, std::unique_ptr<PoolJob> job) {
    enqueue(owner, priority, std::move(job), false);
}

void WorkerPool::submitSerial(PoolOwner owner, std::unique_ptr<PoolJob> job) {
    enqueue(owner, 0, std::move(job), true);
}

void WorkerPool::enqueue(PoolOwner owner, int priority, std::unique_ptr<PoolJob> job, bool serial) {
    unsigned long seq = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        seq = m_nextSeq++;
        m_queue.push_back(Entry{owner, priority, seq, std::move(job), serial});
        ++m_unobserved[owner]; // outstanding until observed, however it ends
    }
    m_workAvailable.notify_all();
    // logged outside the lock: a stderr write must not pace the workers
    qCDebug(lcSchedPool, ) << "submit owner" << static_cast<int>(owner) << "prio" << priority << "seq" << seq;
}

std::vector<std::unique_ptr<PoolJob>> WorkerPool::drain(PoolOwner owner) {
    std::vector<std::unique_ptr<PoolJob>> taken;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for(auto it = m_queue.begin(); it != m_queue.end();) {
            if(it->owner == owner) {
                taken.push_back(std::move(it->job));
                // handed back never-started: it will never run, so no delivery
                // can follow and the observation must not wait for one
                --m_unobserved[owner];
                it = m_queue.erase(it);
            } else {
                ++it;
            }
        }
    }
    if(!taken.empty())
        qCDebug(lcSchedPool, ) << "drain owner" << static_cast<int>(owner) << "took" << taken.size();
    m_idle.notify_all();
    return taken;
}

void WorkerPool::cancel(PoolOwner owner) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for(const Entry &e : m_queue)
        if(e.owner == owner)
            e.job->requestCancel();
    for(const Running &r : m_running)
        if(r.owner == owner)
            r.job->requestCancel();
    // requestCancel() also wakes any sleeping serial job through onCancel().
}

bool WorkerPool::anyQueuedOrRunning(PoolOwner owner, const std::function<bool(const PoolJob &)> &match) const {
    // mutex is mutable so this const query can read the two state lists under
    // the same lock every writer takes
    std::lock_guard<std::mutex> lock(m_mutex);
    for(const Entry &e : m_queue)
        if(e.owner == owner && match(*e.job))
            return true;
    for(const Running &r : m_running)
        if(r.owner == owner && match(*r.job))
            return true;
    return false;
}

bool WorkerPool::hasOutstandingWork(PoolOwner owner) const {
    // one lock for the whole answer: the unobserved count and the two lists
    // change under the same mutex, and answering from two locks could read a
    // submit that lands between them as already-retired
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_unobserved.find(owner);
    if(it != m_unobserved.end() && it->second > 0)
        return true;
    for(const Entry &e : m_queue)
        if(e.owner == owner)
            return true;
    for(const Running &r : m_running)
        if(r.owner == owner)
            return true;
    return false;
}

void WorkerPool::waitForOwner(PoolOwner owner) {
    std::unique_lock<std::mutex> lock(m_mutex);
    // the wait releases the lock while blocked — no state lock spans a wait
    m_idle.wait(lock, [this, owner] {
        return ownerIdle(owner);
    });
}

void WorkerPool::waitForAll() {
    std::unique_lock<std::mutex> lock(m_mutex);
    m_idle.wait(lock, [this] {
        return allIdle();
    });
}

void WorkerPool::workerLoop(bool serial) {
    std::unique_lock<std::mutex> lock(m_mutex);
    for(;;) {
        m_workAvailable.wait(lock, [this, serial] {
            return m_stopping || std::any_of(m_queue.begin(), m_queue.end(), [serial](const Entry &e) {
                       return e.serial == serial;
                   });
        });
        if(m_stopping)
            return;
        // highest priority wins, ties go to the older submission
        auto best = m_queue.end();
        for(auto it = m_queue.begin(); it != m_queue.end(); ++it)
            if(it->serial == serial && (best == m_queue.end() || it->priority > best->priority ||
                                        (it->priority == best->priority && it->seq < best->seq)))
                best = it;
        if(best == m_queue.end())
            continue;
        Entry entry = std::move(*best);
        m_queue.erase(best);
        PoolJob *job = entry.job.get();
        // THE POP CHECKPOINT: a job marked while queued dies here, before it can
        // enter `running` — same observable as the old run()-entry checkpoint
        // (no decode, no report), minus the strand window: the dedup query reads
        // this pool's queued/running lists, so a job that was installed but
        // would return silently at its entry checkpoint answered "yes" to a
        // re-request the wave makes immediately after the clear, and the silent
        // return swallowed it. Evaluated at pop, a mark can only land before
        // this check (discard — the wave's re-request submits fresh) or after
        // the job is past it (it runs to completion and delivers). No third
        // outcome, no window.
        if(job->cancelRequested()) {
            --m_unobserved[entry.owner]; // discarded at the pop: no run, no delivery, nothing to observe
            m_idle.notify_all();         // the queue just shrank: waiters re-check
            lock.unlock();
            qCDebug(lcSchedPool, ) << "discard cancelled owner" << static_cast<int>(entry.owner) << "seq" << entry.seq;
            entry.job.reset(); // destroyed outside the lock, like every job
            lock.lock();
            continue;
        }
        m_running.push_back(Running{entry.owner, job, serial});
        lock.unlock(); // the lock never spans run()
        qCDebug(lcSchedPool, ) << "run owner" << static_cast<int>(entry.owner) << "seq" << entry.seq;
        job->run(); // queued signal delivery needs nothing from us
        // Observe the completion on the constructing thread. Posted after
        // run() returned and therefore after the emit inside run() posted its
        // own delivery there — the same worker thread performs the two posts
        // in that order, so the target queue runs the delivery first and this
        // second: hasOutstandingWork clears only once the result has landed
        // where the barrier's readers read it. Posted outside the lock; if
        // the pool dies first, the functor dies with its context and the
        // count dies with the pool.
        QMetaObject::invokeMethod(
            &m_completionObserver,
            [this, owner = entry.owner] {
                std::lock_guard<std::mutex> completionLock(m_mutex);
                --m_unobserved[owner];
            },
            Qt::QueuedConnection);
        // Retire the record and the job in that order, with the record going
        // under the lock: cancel() reaches a job only through a record and only
        // while it holds this mutex, so a live record always names a live job
        // and a job that is about to die has nothing left that can mark it.
        lock.lock();
        for(auto it = m_running.begin(); it != m_running.end(); ++it) {
            if(it->job == job) {
                m_running.erase(it);
                break;
            }
        }
        m_idle.notify_all();
        lock.unlock();
        entry.job.reset(); // the pool is the single deleter
        lock.lock();
    }
}

bool WorkerPool::ownerIdle(PoolOwner owner) {
    for(const Running &r : m_running)
        if(r.owner == owner)
            return false;
    for(const Entry &e : m_queue)
        if(e.owner == owner)
            return false;
    return true;
}

bool WorkerPool::allIdle() {
    return m_running.empty() && m_queue.empty();
}
