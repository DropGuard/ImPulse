#pragma once

#include "poolmutex.h"
#include <QtGlobal>
#include <QObject>
#include <QThreadPool>
#include <atomic>
#include <functional>
#include <type_traits>
#include <typeinfo>
#include <condition_variable>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

// The one executor the image pipeline runs on. Qt owns task queues, priorities
// and thread scheduling: N ordinary workers and a separate one-worker pool for
// long-lived animation. Threads do not expire between waves; application waits
// use the job registry, not QThreadPool::waitForDone(), which joins the threads.
//
// Ownership is explicit and single:
//   - submit() transfers the job to the pool. A private QRunnable adapter owns
//     it until completion and destroys it on the worker thread. The adapter
//     uses autoDelete(false), so drain() can safely return that same job even
//     when Qt has dequeued the adapter but its run() has not started the job.
//     Parentless, childless, timerless QObject jobs detach on submit and
//     acquire the actual worker affinity before run/deletion. They carry copied signal
//     arguments, so queued delivery survives the sender.
//   - drain() hands queued-but-unstarted jobs of one owner back to the caller,
//     which decides whether to delete or re-submit them. Empty adapters already
//     held by Qt retire themselves without running the returned job.
// Nobody else ever deletes a submitted job.
//
// Priorities: Loader's tier-1 decode and Editor run at 2, Scaler at 1, Loader's
// tier-2 upgrade and Thumbnailer at 0. Qt preserves FIFO within one priority
// among queued jobs; submission is not a worker-start barrier.

enum class PoolOwner : quint8 {
    Loader,
    Scaler,
    Thumbnailer,
    EditDrafts,
    // One edit keystroke (EditJob): the transform, and the full-resolution
    // decode it needs when the cache holds none. Not EditDrafts: that owner
    // is the recovery writer, whose single-job protocol a second kind of job
    // would break.
    Editor,
    // Explicit saves: encoding, source checks and metadata writes. A save is
    // not cancelled with a decode or a recovery write.
    Saver,
    // A save's full-quality redisplay has a required continuation; ordinary
    // Loader flight-window pruning must not drop it and strand the save.
    SaveReload,
    // Clipboard PNGs and recovered edits are explicit outputs. They complete
    // independently of navigation, saves and the recovery writer's queue.
    Export,
    // Explicit full-resolution pixels requested by copy/print. This owner is
    // outside Loader's navigation window and is never pruned as preload work.
    FullPixels,
    // Background upkeep that belongs to no request: the thumbnail store's
    // sweep is the first such job. It gets its own owner rather than riding
    // Thumbnailer's, because the two have opposite lifetimes — a sweep must not
    // be cancelled by the user changing folders (clearTasks cancels every
    // Thumbnailer job), and a sweep must not keep a folder change waiting.
    Maintenance,
    // Explicit file operations have an independent cancellation lifetime.
    FileOps,
    // Long-lived playback runs on the pool's dedicated serial lane, never on
    // an ordinary worker needed by loading, file operations or thumbnails.
    Animation
};

class WorkerPool;

// One job's cancellation state, held by the job and readable by the static
// helpers its run() delegates into. Passing the handle is not passing ownership:
// whoever holds one can read it, and only WorkerPool::cancel() can set it.
class CancelToken {
  public:
    bool requested() const {
        return m_value.load(std::memory_order_relaxed);
    }
    void request() {
        m_value.store(true, std::memory_order_relaxed);
    }

  private:
    std::atomic_bool m_value{false};
};

class PoolJob {
  public:
    virtual ~PoolJob() = default;
    // runs on a worker thread; never dereferences the settings global —
    // per-request state travels inside the job (LoadPolicy, ScalerRequest)
    virtual void run() = 0;

    // Called only by WorkerPool while its mutex is held. The name makes the
    // lock context visible at the call site and keeps cancellation private to
    // the owner that serializes it with the start checkpoint.
  private:
    friend class WorkerPool;
    void requestCancelLocked() {
        m_cancel.request();
        onCancelLocked();
    }

  public:
    // The pool evaluates the mark at its start checkpoint: a job marked while
    // queued is discarded before it can enter the running registry the dedup
    // query reads.
    bool cancelRequested() const {
        return m_cancel.requested();
    }

  protected:
    quint64 jobId() const {
        return m_jobId;
    }
    // Called under the pool's mutex. A sleeping pipeline must wake only its
    // own condition variable here; it must never re-enter a pool operation.
    virtual void onCancelLocked() {
    }
    // for the static helpers a run() body hands its work to, which cannot reach
    // a member of an object they were never given
    const CancelToken &cancelToken() const {
        return m_cancel;
    }

  private:
    quint64 m_jobId = 0;
    CancelToken m_cancel;
};

class WorkerPool {
  public:
    explicit WorkerPool(int threadCount);
    // Configured ordinary-worker capacity, not the number of threads Qt has
    // lazily created. Fixed for this pool's lifetime; jobs may retain thread
    // identities. The independent serial lane is not included.
    int threadCount() const {
        return m_threadCount;
    }
    // Callers stop submitting before destruction, including from running jobs.
    ~WorkerPool();
    WorkerPool(const WorkerPool &) = delete;
    WorkerPool &operator=(const WorkerPool &) = delete;

    void submit(PoolOwner owner, int priority, std::unique_ptr<PoolJob> job);
    // Shares ownership, cancellation and observation with ordinary jobs, but
    // Qt lazily creates one independent, non-expiring pipeline thread.
    void submitSerial(PoolOwner owner, std::unique_ptr<PoolJob> job);
    // returns everything of `owner` that is queued but not started; running
    // jobs are not interrupted and complete normally
    std::vector<std::unique_ptr<PoolJob>> drain(PoolOwner owner);
    // Marks every job of `owner` — queued or inside run() — so each one can drop
    // its work at the last point where dropping is still free. It is a request,
    // not a stop: it never waits, never touches a job's result and cannot unwind
    // a call already inside a library, and a job that has passed its last
    // checkpoint runs to completion exactly as it would have. What it guarantees
    // is only that no job of this owner is still marked-unfinished when
    // waitForOwner() returns.
    //
    // Which of the two reporting rules a marked job follows is the owner's
    // business, not the pool's, and the two are not interchangeable: a
    // Thumbnailer job that never started reports nothing, and needs to: its
    // owner keeps no index that a report would settle — the pool's own
    // queued/running record IS the dedup, and this job leaves it when run()
    // returns. It also must not send an empty picture down taskEnd, or the
    // presenter would overwrite a good thumbnail with it; a Loader job that never started
    // its decode reports nothing and Loader::clearTasks() drops the task entry
    // itself, because reporting a failure for a file the user already left
    // would turn "no longer wanted" into "this file is broken".
    void cancel(PoolOwner owner);
    // Is any job of `owner` still queued or inside run() right now? The pool
    // is the only queue, so this is the question a dedup asks: "would
    // submitting this again add a second copy of work already pending?"
    //
    // Typed by the job class the caller owns: every owner submits one kind of
    // job, and the pool asserts that rather than trusting a cast. A second
    // kind appearing under the same owner fails HERE, by name, instead of
    // reaching the caller's lambda as a mis-typed reference and reading
    // garbage out of an unrelated vtable. `match` runs under the pool's mutex,
    // so it must not call back into the pool.
    //
    // Owning this fact here rather than mirroring it in the caller is the
    // point: a caller-side index has to be updated on every exit — completion,
    // drain, cancel, and a queued report arriving a wave too late — and each
    // missed exit is a duplicate decode or a request that can never be made
    // again. The pool already tracks all three states; asking it cannot drift.
    //
    // There is no strand window: a job marked while queued is discarded at the
    // start checkpoint (before it enters `running`), and one already running
    // completes and delivers — so a collapse can only land on a job that will
    // arrive. Qt dequeue is not this checkpoint: an adapter waiting for our
    // mutex still holds a queued job that cancel() or drain() can reach.
    template <typename Job, typename Match> bool hasQueuedOrRunning(PoolOwner owner, Match &&match) const {
        static_assert(std::is_base_of_v<PoolJob, Job>, "hasQueuedOrRunning: ask about a PoolJob subclass");
        return anyQueuedOrRunning(owner, [&](const PoolJob &job) {
            const auto *typed = dynamic_cast<const Job *>(&job);
            if(!typed) {
                // A second kind of job under one owner is a programming error,
                // not a state. Answer "no match" rather than aborting — a
                // QUERY must not take the process down — and say so by name so
                // the mistake is visible where the query runs. Under
                // QT_FATAL_WARNINGS=1 (the dev tripwire) this is still fatal.
                qWarning("hasQueuedOrRunning: owner %d holds a job that is not a %s", static_cast<int>(owner),
                         typeid(Job).name());
                return false;
            }
            return match(*typed);
        });
    }
    // Is there work of `owner` whose outcome has not been observed on the
    // thread this pool was constructed on — queued, inside run(), or finished
    // with its result still in flight to that thread? This is the barrier
    // question, and it is deliberately not the dedup question:
    // hasQueuedOrRunning answers "would submitting this again add a second
    // copy of work already pending", which must stay blind to a finished job
    // whose report is already queued — a fresh request inside that window is
    // legitimate and must not be swallowed. hasOutstandingWork additionally
    // counts the finished job until its queued delivery has executed, because
    // a worker going idle says nothing about the frame: delivery is a queued
    // hop the pool cannot see from run()'s return, and a barrier that cleared
    // there could act on a result that is not where it reads results from.
    //
    // One seam in that blindness belongs to the worker and cannot be closed
    // here: run() emits its result before it returns, and the running record
    // is retired only after run() — between the two, hasQueuedOrRunning can
    // still see a job whose result is already queued. A caller that must not
    // miss its submit closes the window with the barrier below, never with
    // this query.
    //
    // The accounting has one increment (submit) and one decrement per way a
    // job leaves the pool — discarded before run(), handed back by drain(), or
    // observed after run() — so it cannot leak in either direction. The
    // observation is a queued functor on `m_completionObserver`, which lives
    // on the constructing thread: a job's own delivery was posted to that
    // same queue by the same worker before run() returned, and the
    // observation is posted after, so the queue executes delivery first. A
    // job whose run() emits nothing is observed all the same — the functor
    // does not depend on what run() did.
    bool hasOutstandingWork(PoolOwner owner) const;
    // Blocks until the pool has destroyed every queued/running job of `owner`,
    // including jobs discarded before run(). Borrowed resources can then be
    // released. Queued result delivery is separate and is not pumped here.
    void waitForOwner(PoolOwner owner);
    void waitForAll();

  private:
    class Task;

    // The template supplies the type check; this owns the lock and registry walk.
    bool anyQueuedOrRunning(PoolOwner owner, const std::function<bool(const PoolJob &)> &match) const;
    void enqueue(PoolOwner owner, int priority, std::unique_ptr<PoolJob> job, bool serial);
    void execute(Task &task);
    bool ownerIdle(PoolOwner owner) const POOL_REQUIRES(m_mutex); // mutex held
    bool allIdle() const POOL_REQUIRES(m_mutex);                  // mutex held

    int m_threadCount = 1; // as constructed; see threadCount()
    QThreadPool m_workers;
    QThreadPool m_serialWorker;
    mutable PoolMutex m_mutex;
    std::condition_variable_any m_idle; // waitForOwner/waitForAll wait here
    // Ownership/cancellation registry, not a scheduling queue. Qt alone chooses
    // which task starts next. An adapter enters running under m_mutex, so drain
    // can still take its job if Qt has dequeued it but execute() has not begun.
    std::list<Task *> m_tasks POOL_GUARDED_BY(m_mutex);
    // A job leaves m_tasks before its destructor runs: cancellation and dedup
    // must never access a partially destroyed object. Waiters still account for
    // it until destruction finishes outside m_mutex.
    std::unordered_map<PoolOwner, unsigned> m_retiring POOL_GUARDED_BY(m_mutex);
    // The completion observation lands here. A QObject member rather than a
    // base: the pool itself stays a plain object, and the observer carries
    // only the thread affinity the queued functor dispatches through.
    QObject m_completionObserver;
    // Per-owner count of jobs submitted but not yet observed on the
    // constructing thread — the hasOutstandingWork leg beyond queued/running.
    // A map rather than an array over the enum so a PoolOwner added later
    // cannot silently index past a fixed size.
    std::unordered_map<PoolOwner, unsigned> m_unobserved POOL_GUARDED_BY(m_mutex);
    bool m_stopping POOL_GUARDED_BY(m_mutex) = false;
};
