// The Thumbnailer's runtime behaviour: accounting across a batch, cancellation,
// process waits, temp-frame names, and the store sweep as a pool job. Split out
// of machinery_tests.cpp.
//
// These are the tests that exercise the shared WorkerPool, so they construct
// their own pool rather than reaching for Core's.
#include "gtest_qt.h"
#include "engine_stack_fixture.h"
#include "components/thumbnailer/thumbnailer.h"
#include "components/thumbnailer/thumbnailerrunnable.h"
#include "components/workerpool/workerpool.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QProcess>
#include <QScopeGuard>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>

// Occupies a worker until released, so a test can put the thumbnailer's job in
// a state the scheduler would otherwise make racy: queued behind a running job.
// Local rather than shared with workerpool_tests: each suite owns its fixtures
// (the engine_stack sources share a binary but keep their fixtures local).
class ThumbnailGateJob : public PoolJob {
  public:
    ThumbnailGateJob(std::atomic_bool *_gate, std::atomic_int *_starts) : m_gate(_gate), m_starts(_starts) {
    }
    void run() override {
        m_starts->fetch_add(1);
        while(!m_gate->load())
            QThread::msleep(1);
    }

  private:
    std::atomic_bool *m_gate;
    std::atomic_int *m_starts;
};

// The pool has recorded this real thumbnail job as running before the gate is
// reached. Cancellation and dedup therefore exercise the running-job path even
// on a fast machine, without guessing how long decoding an image takes.
class RunningThumbnailJob : public ThumbnailerRunnable {
  public:
    RunningThumbnailJob(const QString &path, const LoadPolicy &policy, std::atomic_bool *gate, std::atomic_int *starts)
        : ThumbnailerRunnable(nullptr, path, 128, false, true, policy), m_gate(gate), m_starts(starts) {
    }
    void run() override {
        m_starts->fetch_add(1);
        while(!m_gate->load())
            QThread::msleep(1);
        ThumbnailerRunnable::run();
    }

  private:
    std::atomic_bool *m_gate;
    std::atomic_int *m_starts;
};

class TestThumbnailer : public ::testing::Test, protected EngineStackFixture {
  protected:
    void submit(Thumbnailer &thumb, std::unique_ptr<ThumbnailerRunnable> job) {
        thumb.submitThumbnailJob(std::move(job));
    }
    TestThumbnailer() : EngineStackFixture("thumbnailer") {
    }
};
TEST_F(TestThumbnailer, canceledThumbnailJobStillProducesAWellFormedReport) {
    resetFixture();
    EXPECT_TRUE(writeBigImage(m_fixtureDir + "/canceled.png", "png", QSize(4, 4)));
    LoadPolicy policy = loadPolicy();
    CancelToken token;
    token.request();
    auto thumbnail = ThumbnailerRunnable::generate(nullptr, m_fixtureDir + "/canceled.png", 64, /*crop=*/false,
                                                   /*force=*/true, policy, &token);
    EXPECT_TRUE(thumbnail != nullptr);
    EXPECT_EQ(thumbnail->size(), 64);
    EXPECT_TRUE(thumbnail->info() == QStringLiteral("error"))
        << "a canceled decode must arrive as the error thumbnail, not as a decode result";
}

// waitForProcess is the seam that turns a canceled frame extraction into a
// free worker: slice-polled, kill + reap on the mark, instead of one
// waitForFinished call that would hold the worker for the whole timeout.
// Pinned against real processes, the way the header promises.
TEST_F(TestThumbnailer, waitForProcessKillsARealProcessOnTheMark) {
    CancelToken token;
    token.request();
    QProcess process;
    // sleep is coreutils — the POSIX face of "a process that runs for 30
    // seconds"; the always-present Windows spelling is ping against the
    // loopback (one second per -n beyond the first, killable mid-wait). The
    // spelling is probed, not assumed: where the host cannot start the first,
    // the second answers.
    process.start("sleep", {"30"});
    if(!process.waitForStarted(2000))
        process.start("cmd", {"/c", "ping", "-n", "31", "127.0.0.1"});
    EXPECT_TRUE(process.waitForStarted(2000));
    QElapsedTimer t;
    t.start();
    ThumbnailerRunnable::waitForProcess(process, &token, 8000);
    EXPECT_TRUE(t.elapsed() < 4000) << "a marked wait held the worker for the full timeout";
    EXPECT_EQ(process.state(), QProcess::NotRunning)
        << "after the reap nothing is left running — an orphan here is the leak the slice-poll exists to prevent";
}

TEST_F(TestThumbnailer, waitForProcessWithoutATokenWaitsInTheOneCall) {
    QProcess process;
    // probe-first spelling, same as the 30-second sibling above: "true" is
    // coreutils, cmd's exit 0 is the always-present Windows face
    process.start("true");
    if(!process.waitForStarted(2000))
        process.start("cmd", {"/c", "exit", "0"});
    EXPECT_TRUE(process.waitForStarted(2000));
    ThumbnailerRunnable::waitForProcess(process, nullptr, 8000);
    EXPECT_EQ(process.state(), QProcess::NotRunning);
}

// One frame file per extraction, even for identical requests: cancellation
// and re-request can overlap on two workers. Keep path/size/crop and process
// isolation assertions too; basename identifies a crashed run's leftovers.
TEST_F(TestThumbnailer, videoFrameTempPathSeparatesConcurrentExtractions) {
    QTemporaryDir own;
    EXPECT_TRUE(own.isValid());
    const QString dir = own.filePath("tmp") + "/";
    const QString clip = "/some/where/clip.mp4";
    const QString base = ThumbnailerRunnable::videoFrameTempPath(dir, clip, 120, false);
    EXPECT_NE(base, ThumbnailerRunnable::videoFrameTempPath(dir, clip, 120, false));
    EXPECT_TRUE(base != ThumbnailerRunnable::videoFrameTempPath(dir, clip, 240, false));
    EXPECT_TRUE(base != ThumbnailerRunnable::videoFrameTempPath(dir, clip, 120, true));
    EXPECT_TRUE(base != ThumbnailerRunnable::videoFrameTempPath(dir, "/other/clip.mp4", 120, false));
    EXPECT_TRUE(base != ThumbnailerRunnable::videoFrameTempPath(dir, "/some/where/clip.mkv", 120, false));
    EXPECT_TRUE(base.startsWith(dir));
    EXPECT_TRUE(base.contains(QStringLiteral("clip.mp4-")));
    EXPECT_TRUE(base.contains(QString::number(QCoreApplication::applicationPid())))
        << "the frame file name must be process-unique";
}

// Hold the real sweep inside run(), then destroy Thumbnailer on its owning
// thread. Only a weak pointer observes the store: keeping it alive is the job's
// responsibility. The orphan also proves the released job actually purges it.
TEST_F(TestThumbnailer, aRunningStoreSweepOwnsItsCachePastThumbnailerTeardown) {
    resetFixture();
    const QString source = m_fixtureDir + "/gone.png";
    ASSERT_FALSE(QFile::exists(source));
    QTemporaryDir cacheDir;
    ASSERT_TRUE(cacheDir.isValid());
    const ThumbnailCache seed(cacheDir.path());
    const QString cached = seed.thumbnailPath(source, 128);
    ASSERT_TRUE(QDir().mkpath(QFileInfo(cached).absolutePath()));
    QImage orphan(16, 16, QImage::Format_ARGB32);
    orphan.fill(Qt::red);
    orphan.setText(QStringLiteral("Thumb::URI"), ThumbnailCache::uriFor(source));
    orphan.setText(QStringLiteral("Thumb::MTime"), QStringLiteral("1"));
    orphan.setText(QStringLiteral("Software"), QStringLiteral("ImPulse"));
    ASSERT_TRUE(orphan.save(cached, "png"));

    struct Observation {
        std::mutex mutex;
        std::condition_variable changed;
        bool entered = false;
        bool released = false;
        bool timedOut = false;
        Qt::HANDLE ranOn = nullptr;
        std::weak_ptr<const ThumbnailCache> cache;
    };
    const auto observed = std::make_shared<Observation>();
    WorkerPool pool(1);
    auto thumb = std::make_unique<Thumbnailer>(pool, cacheDir.path());
    // Also releases the job if an entry assertion fails. Its own deadline keeps
    // a broken inline dispatch from hanging inside scheduleSweep().
    struct Release {
        WorkerPool &pool;
        std::shared_ptr<Observation> observed;
        ~Release() {
            pool.cancel(PoolOwner::Maintenance);
            std::lock_guard<std::mutex> lock(observed->mutex);
            observed->released = true;
            observed->changed.notify_all();
        }
    } release{pool, observed};
    const Qt::HANDLE caller = QThread::currentThreadId();
    thumb->scheduleSweep(15, ThumbnailCache::cacheMaxBytes, [observed](std::weak_ptr<const ThumbnailCache> cache) {
        std::unique_lock<std::mutex> lock(observed->mutex);
        observed->cache = std::move(cache);
        observed->ranOn = QThread::currentThreadId();
        observed->entered = true;
        observed->changed.notify_all();
        observed->timedOut = !observed->changed.wait_for(lock, std::chrono::seconds(10), [&observed]() {
            return observed->released;
        });
    });
    std::weak_ptr<const ThumbnailCache> cache;
    {
        std::unique_lock<std::mutex> lock(observed->mutex);
        ASSERT_TRUE(observed->changed.wait_for(lock, std::chrono::seconds(10), [&observed]() {
            return observed->entered;
        })) << "the actual sweep never entered run()";
        EXPECT_NE(observed->ranOn, caller) << "the store sweep must run on a pool worker";
        ASSERT_FALSE(observed->timedOut);
        cache = observed->cache;
    }
    ASSERT_FALSE(cache.expired());
    EXPECT_TRUE(QFile::exists(cached));

    thumb.reset();
    const bool retained = !cache.expired();
    EXPECT_TRUE(retained) << "a running sweep lost its cache when Thumbnailer was destroyed";
    // A deliberately broken lease must fail without dereferencing freed memory.
    if(!retained)
        pool.cancel(PoolOwner::Maintenance);
    {
        std::lock_guard<std::mutex> lock(observed->mutex);
        observed->released = true;
        observed->changed.notify_all();
    }
    pool.waitForOwner(PoolOwner::Maintenance);
    EXPECT_FALSE(QFile::exists(cached)) << "the real sweep did not finish purging after teardown";
    // The pool retires run() before destroying the job on its worker.
    ASSERT_TRY_TRUE_TIMEOUT(cache.expired(), 10000);
    {
        std::lock_guard<std::mutex> lock(observed->mutex);
        EXPECT_FALSE(observed->timedOut) << "the test never released the running sweep";
    }
}

TEST_F(TestThumbnailer, thumbnailerDeduplicatesQueuedRequests) {
    resetFixture();
    // Both workers held, so the three requests below are still QUEUED when the
    // third is made. With a free worker the first can finish and leave the
    // pool's records before the duplicate arrives — the dedup then answers
    // "nothing running" correctly and the third becomes a new request. That is
    // the queue's semantics, not a bug, and a fixture that claims to test
    // dedup has to hold the pool still: measured 2/20 standalone, 1/20 under
    // -j4, before this. Two threads, not one — the pool stays the shape
    // production runs.
    std::atomic_bool gate{false};
    std::atomic_int starts{0};
    WorkerPool pool(2);
    Thumbnailer thumb(pool);
    QSignalSpy ready(&thumb, &Thumbnailer::thumbnailReady);
    auto release = qScopeGuard([&] {
        gate.store(true);
        pool.waitForAll();
    });
    for(int i = 0; i < 2; ++i)
        pool.submit(PoolOwner::Maintenance, 0, std::make_unique<ThumbnailGateJob>(&gate, &starts));
    ASSERT_TRY_EQ_TIMEOUT(starts.load(), 2, 10000);
    ASSERT_TRUE(ready.isValid());

    // every request goes straight into the pool; the engine no longer
    // schedules thumbnails
    thumb.getThumbnailAsync(m_fixtureDir + "/img1.jpg", 32, false, false);
    thumb.getThumbnailAsync(m_fixtureDir + "/img2.jpg", 32, false, false);
    // a duplicate collapses instead of double-dispatching — decidable here
    // because the gate keeps all three queued
    thumb.getThumbnailAsync(m_fixtureDir + "/img1.jpg", 32, false, false);
    gate.store(true); // let the two distinct requests run
    ASSERT_TRY_EQ_TIMEOUT(ready.count(), 2, 10000);
    coretest::drainEvents();
    EXPECT_EQ(ready.count(), 2);

    pool.waitForOwner(PoolOwner::Thumbnailer);
}

// A queued cancellation is retired by the pool without entering run(). The
// Thumbnailer must neither publish an empty picture nor retain a dedup record
// that would swallow the next request for the same file.
TEST_F(TestThumbnailer, aJobMarkedBeforeItStartsForgetsItsRequest) {
    resetFixture();
    const QString path = m_fixtureDir + "/cancelme.png";
    EXPECT_TRUE(makeImageFile(path, QSize(64, 64)));

    std::atomic_bool gate{false};
    std::atomic_int starts{0};
    WorkerPool pool(1);
    Thumbnailer thumb(pool);
    QSet<QString> arrived;
    QObject::connect(&thumb, &Thumbnailer::thumbnailReady, &thumb,
                     [&arrived](std::shared_ptr<Thumbnail>, const QString &filePath) {
                         arrived.insert(filePath);
                     });

    auto release = qScopeGuard([&] {
        gate.store(true);
        pool.waitForAll();
    });

    // the only worker is busy in the gate, so the thumbnail job is queued
    pool.submit(PoolOwner::Maintenance, 0, std::make_unique<ThumbnailGateJob>(&gate, &starts));
    ASSERT_TRY_EQ_TIMEOUT(starts.load(), 1, 10000);

    thumb.getThumbnailAsync(path, 128, false, false);
    // Cancel without draining, so the pool itself must retire the queued job.
    pool.cancel(PoolOwner::Thumbnailer);
    // The marked job is discarded when the gate releases the worker. No
    // picture may reach the view, not even an empty one.
    gate.store(true);
    pool.waitForOwner(PoolOwner::Maintenance);
    pool.waitForOwner(PoolOwner::Thumbnailer);
    coretest::drainEvents();
    EXPECT_EQ(arrived.size(), 0);

    // the request must be forgotten — a stranded entry would dedup every
    // later request for this file for the life of the process
    thumb.getThumbnailAsync(path, 128, false, false);
    ASSERT_TRY_EQ_TIMEOUT(arrived.size(), 1, 15000);
    pool.waitForOwner(PoolOwner::Thumbnailer);
}

TEST_F(TestThumbnailer, aClearedBatchIsRecoveredByTheNextWave) {
    resetFixture();
    std::atomic_bool gate{false};
    std::atomic_int starts{0};
    WorkerPool pool(2);
    Thumbnailer thumb(pool);
    QStringList ready;
    QObject::connect(&thumb, &Thumbnailer::thumbnailReady, &thumb,
                     [&ready](const std::shared_ptr<Thumbnail> &thumbnail, const QString &path) {
                         ASSERT_NE(thumbnail, nullptr);
                         ASSERT_NE(thumbnail->image(), nullptr);
                         EXPECT_FALSE(thumbnail->image()->isNull());
                         EXPECT_NE(thumbnail->info(), QStringLiteral("error"));
                         ready.append(path);
                     });
    auto release = qScopeGuard([&] {
        gate.store(true);
        pool.waitForAll();
    });
    for(int i = 0; i < 2; ++i)
        pool.submit(PoolOwner::Maintenance, 0, std::make_unique<ThumbnailGateJob>(&gate, &starts));
    ASSERT_TRY_EQ_TIMEOUT(starts.load(), 2, 10000);
    const QStringList batch = {
        m_fixtureDir + "/wave1.png",
        m_fixtureDir + "/wave2.png",
        m_fixtureDir + "/wave3.png",
    };
    for(const QString &path : batch)
        ASSERT_TRUE(writeBigImage(path, "png", QSize(64, 64)));
    const int before = ThumbnailerRunnable::constructionCount().load();
    for(const QString &path : batch)
        thumb.getThumbnailAsync(path, 32, false, false);
    ASSERT_EQ(ThumbnailerRunnable::constructionCount().load() - before, batch.size());

    // Both workers are held: every old request is queued and clear must retire
    // all three. Drain the GUI before starting a separately observed new wave.
    thumb.clearTasks();
    EXPECT_FALSE(pool.hasOutstandingWork(PoolOwner::Thumbnailer));
    coretest::drainEvents();
    ASSERT_TRUE(ready.isEmpty());

    for(const QString &path : batch)
        thumb.getThumbnailAsync(path, 32, false, false);
    EXPECT_EQ(ThumbnailerRunnable::constructionCount().load() - before, 2 * batch.size());
    gate.store(true);
    ASSERT_TRY_EQ_TIMEOUT(ready.size(), batch.size(), 10000);
    pool.waitForOwner(PoolOwner::Thumbnailer);
    coretest::drainEvents();
    ASSERT_EQ(ready.size(), batch.size());
    for(const QString &path : batch)
        EXPECT_EQ(ready.count(path), 1) << path.toStdString();
}

TEST_F(TestThumbnailer, aMarkedRunningJobDoesNotSwallowTheReRequest) {
    resetFixture();
    const QString path = m_fixtureDir + "/running.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(64, 64)));
    std::atomic_bool gate{false};
    std::atomic_int starts{0};
    // The replacement request must wait behind the canceled running job so
    // the test proves it survives that job's retirement.
    WorkerPool pool(1);
    Thumbnailer thumb(pool);
    QSignalSpy ready(&thumb, &Thumbnailer::thumbnailReady);
    auto release = qScopeGuard([&] {
        gate.store(true);
        pool.waitForAll();
    });
    ASSERT_TRUE(ready.isValid());
    const int before = ThumbnailerRunnable::constructionCount().load();
    auto job = std::make_unique<RunningThumbnailJob>(path, loadPolicy(), &gate, &starts);
    QSignalSpy canceled(job.get(), &ThumbnailerRunnable::taskEnd);
    submit(thumb, std::move(job));
    ASSERT_TRY_EQ_TIMEOUT(starts.load(), 1, 10000);

    thumb.clearTasks();
    EXPECT_TRUE(
        pool.hasQueuedOrRunning<ThumbnailerRunnable>(PoolOwner::Thumbnailer, [](const ThumbnailerRunnable &running) {
            return running.cancelRequested();
        }));
    thumb.getThumbnailAsync(path, 128, false, true);
    EXPECT_EQ(ThumbnailerRunnable::constructionCount().load() - before, 2)
        << "a canceled job cannot satisfy a request made after clearTasks()";
    gate.store(true);
    ASSERT_TRY_EQ_TIMEOUT(ready.count(), 1, 10000);
    pool.waitForOwner(PoolOwner::Thumbnailer);
    coretest::drainEvents();
    ASSERT_EQ(ready.count(), 1);
    ASSERT_EQ(canceled.count(), 1);
    const auto canceledThumbnail = qvariant_cast<std::shared_ptr<Thumbnail>>(canceled.at(0).at(0));
    ASSERT_NE(canceledThumbnail, nullptr);
    EXPECT_EQ(canceledThumbnail->info(), QStringLiteral("error"));

    int canceledReports = 0;
    int usableReports = 0;
    for(const QList<QVariant> &report : ready) {
        EXPECT_EQ(report.at(1).toString(), path);
        const auto thumbnail = qvariant_cast<std::shared_ptr<Thumbnail>>(report.at(0));
        ASSERT_NE(thumbnail, nullptr);
        if(thumbnail->info() == QStringLiteral("error")) {
            ++canceledReports;
            continue;
        }
        ASSERT_NE(thumbnail->image(), nullptr);
        EXPECT_FALSE(thumbnail->image()->isNull());
        ++usableReports;
    }
    EXPECT_EQ(canceledReports, 0);
    EXPECT_EQ(usableReports, 1);
    EXPECT_EQ(ThumbnailerRunnable::constructionCount().load() - before, 2);
}

// Completion queued before clear must be invalidated too: no event processing
// occurs between the worker barrier and clearTasks().
TEST_F(TestThumbnailer, clearRejectsAnAlreadyQueuedResult) {
    resetFixture();
    const QString path = m_fixtureDir + "/queued-result.png";
    ASSERT_TRUE(writeBigImage(path, "png", QSize(64, 64)));
    WorkerPool pool(2);
    Thumbnailer thumb(pool);
    QSignalSpy ready(&thumb, &Thumbnailer::thumbnailReady);
    thumb.getThumbnailAsync(path, 128, false, true);
    pool.waitForOwner(PoolOwner::Thumbnailer);
    ASSERT_EQ(ready.count(), 0);
    thumb.clearTasks();
    coretest::drainEvents();
    EXPECT_EQ(ready.count(), 0);
    thumb.getThumbnailAsync(path, 128, false, true);
    ASSERT_TRY_EQ_TIMEOUT(ready.count(), 1, 10000);
}
