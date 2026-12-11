#include <QScopeGuard>
#include <QThread>
#include <atomic>
#include <chrono>
#include <future>
#include <thread>
#include <tuple>
#include <unordered_set>
#if defined(Q_OS_UNIX)
#include <sys/resource.h>
#endif

#include "gtest_qt.h"
#include "engine_stack_fixture.h"
#include "components/workerpool/workerpool.h"

// The WorkerPool's own contracts, independent of any component using it:
// explicit ownership (drain returns unstarted jobs, the pool is the single
// deleter), priority order, cancellation, and per-owner waiting.
class TestWorkerPool : public ::testing::Test, protected EngineStackFixture {
  protected:
    TestWorkerPool() : EngineStackFixture("workerpool") {
    }
};

namespace {

class CountingJob : public PoolJob {
  public:
    CountingJob(std::atomic_int *_runs, std::atomic_int *_deaths) : m_runs(_runs), m_deaths(_deaths) {
    }
    ~CountingJob() override {
        m_deaths->fetch_add(1);
    }
    void run() override {
        m_runs->fetch_add(1);
    }

  private:
    std::atomic_int *m_runs;
    std::atomic_int *m_deaths;
};

// occupies its worker until released, so the test controls what stays queued
class GatedJob : public PoolJob {
  public:
    GatedJob(std::atomic_bool *_gate, std::atomic_int *_starts, std::atomic_int *_deaths)
        : m_gate(_gate), m_starts(_starts), m_deaths(_deaths) {
    }
    ~GatedJob() override {
        m_deaths->fetch_add(1);
    }
    void run() override {
        m_starts->fetch_add(1);
        while(!m_gate->load())
            QThread::msleep(1);
    }

  private:
    std::atomic_bool *m_gate;
    std::atomic_int *m_starts;
    std::atomic_int *m_deaths;
};

// A job type that must never appear under PoolOwner::Thumbnailer. It pins the
// type guard in hasQueuedOrRunning<Job>: the pool asserts that an owner holds
// one kind of job, so a second kind fails by name at the query instead of
// reaching the caller's lambda as a mis-typed reference.
class ForeignJob : public PoolJob {
  public:
    void run() override {
    }
};

class OrderJob : public PoolJob {
  public:
    OrderJob(int _marker, std::atomic_int *_next, int *_order) : m_marker(_marker), m_next(_next), m_order(_order) {
    }
    void run() override {
        m_order[m_next->fetch_add(1)] = m_marker;
    }

  private:
    int m_marker;
    std::atomic_int *m_next;
    int *m_order;
};

// Holds the real worker inside destruction, after run() has ended. This makes
// the resource-release boundary observable without a hook in the pool.
class DestructionGatedJob : public PoolJob {
  public:
    DestructionGatedJob(std::atomic_bool &entered, std::atomic_bool &release, std::atomic_int &runs,
                        std::atomic_int &deaths, std::atomic_int &marks)
        : m_entered(entered), m_release(release), m_runs(runs), m_deaths(deaths), m_marks(marks) {
    }
    ~DestructionGatedJob() override {
        m_entered.store(true);
        while(!m_release.load())
            QThread::msleep(1);
        m_deaths.fetch_add(1);
    }
    void run() override {
        m_runs.fetch_add(1);
    }

  protected:
    void onCancelLocked() override {
        m_marks.fetch_add(1);
    }

  private:
    std::atomic_bool &m_entered;
    std::atomic_bool &m_release;
    std::atomic_int &m_runs;
    std::atomic_int &m_deaths;
    std::atomic_int &m_marks;
};

enum class RetirementPath {
    Completed,
    CancelledBeforeRun,
    Serial
};

// Spins until cancellation, standing in for a cancel inside run(). Each test
// also cancels on scope exit, so a fatal assertion cannot strand the worker.
// Keep the bounded spin as a second backstop for a broken cancel implementation.
class CancelGatedJob : public PoolJob {
  public:
    CancelGatedJob(std::atomic_bool *_sawMark, std::atomic_int *_starts, std::atomic_int *_deaths)
        : m_sawMark(_sawMark), m_starts(_starts), m_deaths(_deaths) {
    }
    ~CancelGatedJob() override {
        m_deaths->fetch_add(1);
    }
    void run() override {
        m_starts->fetch_add(1);
        // 15000 × 1ms ≫ the 10s ASSERT_TRY_EQ_TIMEOUT ceilings, so a mark that
        // will ever arrive wins the race against this deadline
        for(int i = 0; i < 15000 && !cancelRequested(); ++i)
            QThread::msleep(1);
        if(cancelRequested())
            m_sawMark->store(true);
    }

  private:
    std::atomic_bool *m_sawMark;
    std::atomic_int *m_starts;
    std::atomic_int *m_deaths;
};

class ReenteringCancelJob final : public PoolJob {
  public:
    explicit ReenteringCancelJob(WorkerPool &pool) : m_pool(pool) {
    }
    void run() override {
        while(!cancelRequested())
            QThread::msleep(1);
    }

  protected:
    void onCancelLocked() override {
        m_pool.cancel(PoolOwner::Loader);
    }

  private:
    WorkerPool &m_pool;
};

void preparePoolCallbackDeathTest() {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
#if defined(Q_OS_UNIX)
    const rlimit noCoreDump{0, 0};
    if(setrlimit(RLIMIT_CORE, &noCoreDump) != 0)
        qFatal("WorkerPool death test could not disable child core dumps");
#endif
}

} // namespace

class WorkerPoolRetirementTests : public TestWorkerPool,
                                  public ::testing::WithParamInterface<std::tuple<RetirementPath, bool>> {};

TEST_P(WorkerPoolRetirementTests, waitIncludesDestructionWithoutExposingTheRetiringJob) {
    const auto path = std::get<0>(GetParam());
    const bool waitAll = std::get<1>(GetParam());
    const PoolOwner owner = path == RetirementPath::Serial ? PoolOwner::Animation : PoolOwner::Loader;
    std::atomic_bool workerRelease{false}, destructionEntered{false}, destructionRelease{false};
    std::atomic_int blockerStarts{0}, blockerDeaths{0}, runs{0}, deaths{0}, marks{0};
    WorkerPool pool(1);
    std::promise<void> waiterEntered;
    auto entered = waiterEntered.get_future();
    std::packaged_task<int()> wait([&] {
        waiterEntered.set_value();
        if(waitAll)
            pool.waitForAll();
        else
            pool.waitForOwner(owner);
        return deaths.load();
    });
    auto result = wait.get_future();
    std::thread waiter;
    const auto release = qScopeGuard([&] {
        workerRelease.store(true);
        destructionRelease.store(true);
        if(waiter.joinable())
            waiter.join();
        pool.waitForAll();
    });
    if(path == RetirementPath::CancelledBeforeRun) {
        pool.submit(PoolOwner::Maintenance, 0,
                    std::make_unique<GatedJob>(&workerRelease, &blockerStarts, &blockerDeaths));
        ASSERT_TRY_EQ_TIMEOUT(blockerStarts.load(), 1, 10000);
    }
    auto job = std::make_unique<DestructionGatedJob>(destructionEntered, destructionRelease, runs, deaths, marks);
    if(path == RetirementPath::Serial)
        pool.submitSerial(owner, std::move(job));
    else
        pool.submit(owner, 0, std::move(job));
    if(path == RetirementPath::CancelledBeforeRun) {
        pool.cancel(owner);
        workerRelease.store(true);
    }
    ASSERT_TRY_EQ_TIMEOUT(destructionEntered.load(), true, 10000);
    EXPECT_EQ(runs.load(), path == RetirementPath::CancelledBeforeRun ? 0 : 1);
    EXPECT_TRUE(pool.hasOutstandingWork(owner));
    EXPECT_FALSE(pool.hasQueuedOrRunning<DestructionGatedJob>(owner, [](const DestructionGatedJob &) {
        return true;
    }));
    pool.cancel(owner);
    EXPECT_EQ(marks.load(), path == RetirementPath::CancelledBeforeRun ? 1 : 0);
    pool.waitForOwner(PoolOwner::Scaler); // another owner's retirement is independent

    waiter = std::thread(std::move(wait));
    ASSERT_EQ(entered.wait_for(std::chrono::seconds(10)), std::future_status::ready);
    EXPECT_EQ(result.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout);
    destructionRelease.store(true);
    ASSERT_EQ(result.wait_for(std::chrono::seconds(10)), std::future_status::ready);
    EXPECT_EQ(result.get(), 1);
    EXPECT_EQ(deaths.load(), 1);
}

INSTANTIATE_TEST_SUITE_P(AllPaths, WorkerPoolRetirementTests,
                         ::testing::Combine(::testing::Values(RetirementPath::Completed,
                                                              RetirementPath::CancelledBeforeRun,
                                                              RetirementPath::Serial),
                                            ::testing::Bool()),
                         [](const ::testing::TestParamInfo<WorkerPoolRetirementTests::ParamType> &caseInfo) {
                             std::string name;
                             switch(std::get<0>(caseInfo.param)) {
                             case RetirementPath::Completed: name = "Completed"; break;
                             case RetirementPath::CancelledBeforeRun: name = "CancelledBeforeRun"; break;
                             case RetirementPath::Serial: name = "Serial"; break;
                             }
                             return name + (std::get<1>(caseInfo.param) ? "All" : "Owner");
                         });

TEST_F(TestWorkerPool, drainReturnsExactlyTheUnstartedJobs) {
    constexpr int queuedCount = 256;
    std::atomic_bool gate{false};
    std::atomic_int starts{0}, blockerDeaths{0}, runs{0}, deaths{0}, otherRuns{0}, otherDeaths{0};
    WorkerPool pool(1);
    auto release = qScopeGuard([&] {
        gate.store(true);
        pool.waitForAll();
    });
    // Occupy both lanes so every later job is certainly still queued.
    pool.submit(PoolOwner::Loader, 0, std::make_unique<GatedJob>(&gate, &starts, &blockerDeaths));
    pool.submitSerial(PoolOwner::Loader, std::make_unique<GatedJob>(&gate, &starts, &blockerDeaths));
    ASSERT_TRY_EQ_TIMEOUT(starts.load(), 2, 10000);

    std::unordered_set<PoolJob *> queued;
    for(int i = 0; i < queuedCount; ++i) {
        auto job = std::make_unique<CountingJob>(&runs, &deaths);
        queued.insert(job.get());
        if(i % 2)
            pool.submitSerial(PoolOwner::Loader, std::move(job));
        else
            pool.submit(PoolOwner::Loader, 0, std::move(job));
    }
    pool.submit(PoolOwner::Thumbnailer, 0, std::make_unique<CountingJob>(&otherRuns, &otherDeaths));
    pool.submitSerial(PoolOwner::Thumbnailer, std::make_unique<CountingJob>(&otherRuns, &otherDeaths));

    auto taken = pool.drain(PoolOwner::Loader);
    ASSERT_EQ(taken.size(), queuedCount) << "only this owner's queued jobs come back, from both lanes";
    for(const auto &job : taken)
        EXPECT_EQ(queued.erase(job.get()), 1u) << "drain must return each original job exactly once";
    EXPECT_TRUE(queued.empty());
    EXPECT_TRUE(pool.drain(PoolOwner::Loader).empty()) << "the two running jobs stay in the pool";
    EXPECT_EQ(runs.load(), 0);
    EXPECT_EQ(deaths.load(), 0);
    EXPECT_EQ(otherRuns.load(), 0);
    EXPECT_EQ(otherDeaths.load(), 0);

    // Caller deletion and resubmission both transfer the same unique_ptr back
    // out of the pool; a drained Qt runnable must never retain that ownership.
    for(int i = 0; i < queuedCount / 2; ++i)
        taken[i].reset();
    EXPECT_EQ(deaths.load(), queuedCount / 2);
    for(int i = queuedCount / 2; i < queuedCount; ++i) {
        if(i % 2)
            pool.submitSerial(PoolOwner::Loader, std::move(taken[i]));
        else
            pool.submit(PoolOwner::Loader, 0, std::move(taken[i]));
    }
    EXPECT_EQ(runs.load(), 0);

    gate.store(true);
    pool.waitForAll();
    EXPECT_EQ(runs.load(), queuedCount / 2);
    EXPECT_EQ(deaths.load(), queuedCount);
    EXPECT_EQ(blockerDeaths.load(), 2);
    EXPECT_EQ(otherRuns.load(), 2) << "draining Loader must leave the other owner's jobs in both lanes";
    EXPECT_EQ(otherDeaths.load(), 2);
}

// The typed query refuses to reinterpret a job it does not own. An owner holds
// one kind of job by construction; a second kind is a programming error, and
// the query answers "no match" with a warning naming both, instead of handing
// the caller a mis-typed reference. Observed through the return value rather
// than a death test, so a query can never take the process down.
TEST_F(TestWorkerPool, typedQueryRejectsAForeignJob) {
    std::atomic_bool gate{false};
    std::atomic_int starts{0}, deaths{0};
    WorkerPool pool(1);
    // RAII: a failing QVERIFY returns from the function, and the gate must
    // still open or waitForOwner below would block forever (this hung the
    // suite once already).
    auto release = qScopeGuard([&gate] {
        gate.store(true);
    });

    // hold the only worker with a Maintenance job so the foreign one stays
    // QUEUED — a queued job is what the query walks first
    pool.submit(PoolOwner::Maintenance, 0, std::make_unique<GatedJob>(&gate, &starts, &deaths));
    ASSERT_TRY_EQ_TIMEOUT(starts.load(), 1, 10000);

    // the only job under Thumbnailer is the foreign type
    pool.submit(PoolOwner::Thumbnailer, 0, std::make_unique<ForeignJob>());

    bool reached = false;
    // The warning is the contract, not decoration: a typed query that meets a
    // foreign job must SAY so where the query runs, because the alternative —
    // a silent "no match" — is indistinguishable from a genuine one. QTest's
    // ignoreMessage only works inside QTest::qExec (measured: it is a no-op
    // here, the message prints and nothing is checked), so the handler is ours.
    // the message is matched on its own words: typeid(...).name() is the mangled
    // spelling, and pinning that would pin the compiler.
    static QStringList warned;
    warned.clear();
    QtMessageHandler previous =
        qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &, const QString &message) {
            if(type == QtWarningMsg)
                warned << message;
        });
    const bool found = pool.hasQueuedOrRunning<GatedJob>(PoolOwner::Thumbnailer, [&](const GatedJob &) {
        reached = true;
        return true;
    });
    qInstallMessageHandler(previous);
    EXPECT_TRUE(!found) << "the query reported a match for a job it could not type";
    EXPECT_TRUE(!reached) << "the caller's lambda ran on a job of the wrong type";
    EXPECT_EQ(warned.size(), 1);
    EXPECT_TRUE(!warned.isEmpty() && warned.first().startsWith(QStringLiteral("hasQueuedOrRunning: owner")));

    gate.store(true);
    pool.waitForOwner(PoolOwner::Thumbnailer);
    pool.waitForOwner(PoolOwner::Maintenance);
}

TEST_F(TestWorkerPool, priorityOrderIsHonoredWithinASharedPool) {
    std::atomic_bool gate{false};
    std::atomic_int starts{0}, next{0}, deaths{0};
    int order[6] = {-1, -1, -1, -1, -1, -1};
    WorkerPool pool(1);
    auto release = qScopeGuard([&] {
        gate.store(true);
        pool.waitForAll();
    });
    pool.submit(PoolOwner::Scaler, 0, std::make_unique<GatedJob>(&gate, &starts, &deaths)); // occupies
    ASSERT_TRY_EQ_TIMEOUT(starts.load(), 1, 10000);
    // Higher priorities go first; ties retain submission order across owners.
    pool.submit(PoolOwner::Loader, 0, std::make_unique<OrderJob>(0, &next, order));
    pool.submit(PoolOwner::Loader, 2, std::make_unique<OrderJob>(20, &next, order));
    pool.submit(PoolOwner::Scaler, 1, std::make_unique<OrderJob>(10, &next, order));
    pool.submit(PoolOwner::Scaler, 0, std::make_unique<OrderJob>(1, &next, order));
    pool.submit(PoolOwner::Scaler, 2, std::make_unique<OrderJob>(21, &next, order));
    pool.submit(PoolOwner::Loader, 1, std::make_unique<OrderJob>(11, &next, order));
    gate = true;
    pool.waitForAll();
    EXPECT_EQ(next.load(), 6);
    EXPECT_EQ(order[0], 20);
    EXPECT_EQ(order[1], 21);
    EXPECT_EQ(order[2], 10);
    EXPECT_EQ(order[3], 11);
    EXPECT_EQ(order[4], 0);
    EXPECT_EQ(order[5], 1);
}

TEST_F(TestWorkerPool, waitForOwnerWaitsOnlyForItsOwner) {
    std::atomic_bool gate{false};
    std::atomic_int starts{0}, runs{0}, deaths{0};
    WorkerPool pool(2);
    auto release = qScopeGuard([&gate] {
        gate.store(true);
    });
    pool.submit(PoolOwner::Loader, 0, std::make_unique<GatedJob>(&gate, &starts, &deaths));
    ASSERT_TRY_EQ_TIMEOUT(starts.load(), 1, 10000);
    pool.submit(PoolOwner::Thumbnailer, 0, std::make_unique<CountingJob>(&runs, &deaths));
    // returns while Loader is still held: ownership scopes the wait
    pool.waitForOwner(PoolOwner::Thumbnailer);
    EXPECT_EQ(runs.load(), 1);
    EXPECT_EQ(starts.load(), 1);
    EXPECT_TRUE(!gate.load()) << "waitForOwner(Thumbnailer) must not wait out the Loader job";
    gate = true;
    pool.waitForOwner(PoolOwner::Loader);
    pool.waitForAll();
}

// waitForAll (kept as the pool's whole-drain primitive; no product caller uses
// it now, the settings bus moved to the narrow forms) must wait out EVERY owner,
// not just the one whose pipeline the caller cares about. This pins the width,
// because that width is what a caller reaching for the global drain would pay on
// the UI thread.
TEST_F(TestWorkerPool, waitForAllWaitsForEveryOwner) {
    std::atomic_bool gate{false};
    std::atomic_int loaderStarts{0}, thumbRuns{0}, deaths{0};
    WorkerPool pool(2);
    auto release = qScopeGuard([&gate] {
        gate.store(true);
    });
    pool.submit(PoolOwner::Loader, 0, std::make_unique<GatedJob>(&gate, &loaderStarts, &deaths));
    ASSERT_TRY_EQ_TIMEOUT(loaderStarts.load(), 1, 10000);
    pool.submit(PoolOwner::Thumbnailer, 0, std::make_unique<CountingJob>(&thumbRuns, &deaths));
    pool.waitForOwner(PoolOwner::Thumbnailer);
    EXPECT_EQ(thumbRuns.load(), 1);        // one owner is provably finished with...
    EXPECT_TRUE(loaderStarts.load() == 1); // ...while another is still inside a job

    std::promise<void> entered;
    auto started = entered.get_future();
    std::packaged_task<bool()> wait([&] {
        entered.set_value();
        pool.waitForAll();
        return gate.load();
    });
    auto returned = wait.get_future();
    std::thread waiter(std::move(wait));
    auto join = qScopeGuard([&] {
        gate.store(true);
        waiter.join();
    });
    ASSERT_EQ(started.wait_for(std::chrono::seconds(10)), std::future_status::ready);
    EXPECT_EQ(returned.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout)
        << "waitForAll() returned while a Loader job was still running";
    gate.store(true);
    EXPECT_TRUE(returned.get()) << "waitForAll() returned before the job was released";
    EXPECT_EQ(deaths.load(), 2);
}

// cancel() marks; what the pool does with the mark is exactly three facts: a
// job marked while queued is discarded at the start checkpoint and never starts,
// a job marked inside run() observes the mark at its own seam, the mark
// reaches nothing outside the owner it was given, and it satisfies no waiter
// — only a retire does.
TEST_F(TestWorkerPool, cancelReachesQueuedJobs) {
    std::atomic_bool gate{false};
    std::atomic_int starts{0}, runs{0}, deaths{0};
    WorkerPool pool(1);
    auto release = qScopeGuard([&gate] {
        gate.store(true);
    });
    pool.submit(PoolOwner::Loader, 0, std::make_unique<GatedJob>(&gate, &starts, &deaths));
    ASSERT_TRY_EQ_TIMEOUT(starts.load(), 1, 10000);
    pool.submit(PoolOwner::Loader, 0, std::make_unique<CountingJob>(&runs, &deaths));
    pool.cancel(PoolOwner::Loader);
    gate = true;
    pool.waitForOwner(PoolOwner::Loader);
    // the start checkpoint is where cancel reaches a queued job: the marked job
    // is discarded there, so it never runs — cancel reaches queued jobs by
    // making sure they never start
    EXPECT_EQ(runs.load(), 0);
    EXPECT_EQ(deaths.load(), 2);
}

TEST_F(TestWorkerPool, cancelReachesAJobInsideRun) {
    std::atomic_bool sawMark{false};
    std::atomic_int starts{0}, deaths{0};
    WorkerPool pool(1);
    auto cancel = qScopeGuard([&pool] {
        pool.cancel(PoolOwner::Loader);
    });
    pool.submit(PoolOwner::Loader, 0, std::make_unique<CancelGatedJob>(&sawMark, &starts, &deaths));
    // it is inside run(), spinning on the mark — cancelling before the start
    // would discard the job at the checkpoint instead of marking it, and this
    // test pins the running-job path, not the queued one
    ASSERT_TRY_EQ_TIMEOUT(starts.load(), 1, 10000);
    pool.cancel(PoolOwner::Loader);
    // this is the waitForOwner the consumers' clearTasks/dtor pair leans on:
    // it can only return once the running record was retired, so a record
    // that leaked would hang here rather than pass
    pool.waitForOwner(PoolOwner::Loader);
    EXPECT_EQ(sawMark.load(), true);
    EXPECT_EQ(deaths.load(), 1);
}

TEST_F(TestWorkerPool, cancelSparesOtherOwners) {
    std::atomic_bool loaderMark{false}, scalerMark{false};
    std::atomic_int starts{0}, deaths{0};
    WorkerPool pool(2);
    auto cancel = qScopeGuard([&pool] {
        pool.cancel(PoolOwner::Loader);
        pool.cancel(PoolOwner::Scaler);
    });
    pool.submit(PoolOwner::Loader, 0, std::make_unique<CancelGatedJob>(&loaderMark, &starts, &deaths));
    pool.submit(PoolOwner::Scaler, 0, std::make_unique<CancelGatedJob>(&scalerMark, &starts, &deaths));
    // Both jobs must be running before cancellation: cancelling a queued job
    // discards it at the start checkpoint instead of setting loaderMark.
    // The scope guard cancels both owners if this assertion returns early.
    ASSERT_TRY_EQ_TIMEOUT(starts.load(), 2, 10000);
    pool.cancel(PoolOwner::Loader);
    ASSERT_TRY_EQ_TIMEOUT(loaderMark.load(), true, 10000);
    pool.waitForOwner(PoolOwner::Loader);
    EXPECT_TRUE(pool.hasQueuedOrRunning<CancelGatedJob>(PoolOwner::Scaler, [](const CancelGatedJob &job) {
        return !job.cancelRequested();
    }));
    EXPECT_FALSE(scalerMark.load()) << "cancel(Loader) marked a job that belongs to Scaler";
    pool.cancel(PoolOwner::Scaler);
    pool.waitForAll();
    EXPECT_EQ(scalerMark.load(), true);
    EXPECT_EQ(deaths.load(), 2);
}

TEST_F(TestWorkerPool, cancelDoesNotSatisfyWaiters) {
    std::atomic_bool gate{false};
    std::atomic_int starts{0}, deaths{0};
    WorkerPool pool(1);
    auto release = qScopeGuard([&gate] {
        gate.store(true);
    });
    pool.submit(PoolOwner::Loader, 0, std::make_unique<GatedJob>(&gate, &starts, &deaths));
    ASSERT_TRY_EQ_TIMEOUT(starts.load(), 1, 10000);
    std::promise<void> entered;
    auto started = entered.get_future();
    std::packaged_task<bool()> wait([&] {
        entered.set_value();
        pool.waitForOwner(PoolOwner::Loader);
        return gate.load();
    });
    auto returned = wait.get_future();
    std::thread waiter(std::move(wait));
    auto join = qScopeGuard([&] {
        gate.store(true);
        waiter.join();
    });
    ASSERT_EQ(started.wait_for(std::chrono::seconds(10)), std::future_status::ready);
    EXPECT_EQ(returned.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout);
    pool.cancel(PoolOwner::Loader);
    EXPECT_EQ(returned.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout)
        << "cancel() satisfied a waiter without a retire";
    gate.store(true);
    EXPECT_TRUE(returned.get()) << "waitForOwner() returned before the job was released";
    EXPECT_EQ(deaths.load(), 1);
}

TEST(WorkerPoolCallbackDeathTests, cancelHookCannotReenterThePool) {
    preparePoolCallbackDeathTest();
    ASSERT_DEATH(([] {
                     WorkerPool pool(1);
                     pool.submit(PoolOwner::Loader, 0, std::make_unique<ReenteringCancelJob>(pool));
                     pool.cancel(PoolOwner::Loader);
                 }()),
                 "WorkerPool::cancel re-entered from a callback");
}

TEST(WorkerPoolCallbackDeathTests, queryMatchCannotReenterThePool) {
    preparePoolCallbackDeathTest();
    ASSERT_DEATH(([] {
                     WorkerPool pool(1);
                     std::atomic_bool gate{false};
                     std::atomic_int starts{0}, deaths{0};
                     pool.submit(PoolOwner::Loader, 0, std::make_unique<GatedJob>(&gate, &starts, &deaths));
                     pool.hasQueuedOrRunning<GatedJob>(PoolOwner::Loader, [&](const GatedJob &) {
                         return pool.hasQueuedOrRunning<GatedJob>(PoolOwner::Loader, [](const GatedJob &) {
                             return false;
                         });
                     });
                 }()),
                 "WorkerPool::hasQueuedOrRunning re-entered from a callback");
}
