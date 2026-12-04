#include "gtest_qt.h"
#include "components/animationsession.h"
#include "components/workerpool/workerpool.h"
#include <QDeadlineTimer>
#include <QSignalSpy>
#include <QThread>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace {
QByteArray twoFrameGif() {
    return QByteArray::fromBase64("R0lGODlhAgACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACw"
                                  "AAAAAAgACAAAIBgABCAQQEAAh+QQBCgABACwAAAAAAgACAIEAAP8AAAAAAAAAAAAIBgABCAQ"
                                  "QEAA7");
}

std::shared_ptr<AnimationSource> source() {
    auto input = std::make_shared<AnimationSource>();
    input->bytes = twoFrameGif();
    input->format = "gif";
    auto first = std::make_shared<QImage>(2, 2, QImage::Format_ARGB32);
    first->fill(Qt::red);
    input->firstFrame = std::move(first);
    input->firstDelayMs = 100;
    input->frameCount = 2;
    return input;
}

// Deliberately leave the GUI event queue stalled while the lane makes progress.
// No state lock spans the sleep; a broken lane has a finite test deadline.
template <typename Predicate> bool withoutEvents(Predicate predicate) {
    QDeadlineTimer deadline(5000);
    while(!predicate()) {
        if(deadline.hasExpired())
            return false;
        QThread::msleep(1);
    }
    return true;
}

struct Gate {
    std::mutex mutex;
    std::condition_variable changed;
    bool started = false;
    bool released = false;
    bool destroyed = false;
    std::thread::id runner;
    std::thread::id destroyer;

    bool waitStarted() {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(5), [this] {
            return started;
        });
    }
    void release() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            released = true;
        }
        changed.notify_all();
    }
};

class GateJob final : public PoolJob {
  public:
    explicit GateJob(std::shared_ptr<Gate> gate) : m_gate(std::move(gate)) {
    }
    ~GateJob() override {
        {
            std::lock_guard<std::mutex> lock(m_gate->mutex);
            m_gate->destroyer = std::this_thread::get_id();
            m_gate->destroyed = true;
        }
        m_gate->changed.notify_all();
    }
    void run() override {
        std::unique_lock<std::mutex> lock(m_gate->mutex);
        m_gate->runner = std::this_thread::get_id();
        m_gate->started = true;
        m_gate->changed.notify_all();
        m_gate->changed.wait(lock, [this] {
            return m_gate->released;
        });
    }

  protected:
    void onCancel() override {
        m_gate->release();
    }

  private:
    std::shared_ptr<Gate> m_gate;
};

class CountJob final : public PoolJob {
  public:
    explicit CountJob(std::atomic_int &count) : m_count(count) {
    }
    void run() override {
        ++m_count;
    }

  private:
    std::atomic_int &m_count;
};
} // namespace

TEST(Animation, SerialLaneDoesNotOccupyTheOnlyOrdinaryWorker) {
    WorkerPool pool(1);
    auto gate = std::make_shared<Gate>();
    pool.submitSerial(PoolOwner::Animation, std::make_unique<GateJob>(gate));
    ASSERT_TRUE(gate->waitStarted());
    EXPECT_TRUE(pool.hasOutstandingWork(PoolOwner::Animation));
    std::atomic_int loads{0};
    std::atomic_int thumbs{0};
    pool.submit(PoolOwner::Loader, 0, std::make_unique<CountJob>(loads));
    pool.submit(PoolOwner::Thumbnailer, 0, std::make_unique<CountJob>(thumbs));
    ASSERT_TRY_EQ(loads.load(), 1);
    ASSERT_TRY_EQ(thumbs.load(), 1);
    // cancel must wake a sleeping lane, and the pool retires its job there.
    pool.cancel(PoolOwner::Animation);
    ASSERT_TRUE(withoutEvents([&] {
        std::lock_guard<std::mutex> lock(gate->mutex);
        return gate->destroyed;
    }));
    std::lock_guard<std::mutex> lock(gate->mutex);
    EXPECT_EQ(gate->runner, gate->destroyer);
    EXPECT_NE(gate->runner, std::this_thread::get_id());
}

TEST(Animation, PoolShutdownWakesAndJoinsItsIdleSerialLane) {
    auto gate = std::make_shared<Gate>();
    {
        WorkerPool pool(1);
        pool.submitSerial(PoolOwner::Animation, std::make_unique<GateJob>(gate));
        ASSERT_TRUE(gate->waitStarted());
    }
    std::lock_guard<std::mutex> lock(gate->mutex);
    EXPECT_TRUE(gate->destroyed);
    EXPECT_EQ(gate->runner, gate->destroyer);
}

TEST(Animation, StalledGuiHasOneByteBoundedSlotAndOneNotification) {
    WorkerPool pool(1);
    const auto input = source();
    // GIF does not report its output format, so preflight reserves 128 bpp.
    AnimationSession session(pool, input, 2 * 2 * 16);
    QSignalSpy ready(&session, &AnimationSession::framesAvailable);
    for(int i = 0; i < 10000; ++i)
        session.requestNext();
    ASSERT_TRUE(withoutEvents([&] {
        return session.bufferStats().queuedFrames == 1;
    }));
    auto stats = session.bufferStats();
    EXPECT_EQ(stats.inputBytes, input->bytes.size());
    EXPECT_EQ(stats.firstFrameBytes, input->firstFrame->sizeInBytes());
    EXPECT_EQ(stats.queuedBytes, input->firstFrame->sizeInBytes());
    EXPECT_EQ(stats.reservedBytes, 0);
    EXPECT_LE(stats.queuedBytes + stats.reservedBytes, stats.byteLimit);
    EXPECT_EQ(stats.notifications, 1u);
    EXPECT_EQ(ready.count(), 0);
    ASSERT_TRY_EQ(ready.count(), 1);
    const auto frame = session.takeFrame();
    ASSERT_TRUE(frame.has_value());
    EXPECT_EQ(frame->image->pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(frame->index, 1);
    EXPECT_EQ(frame->generation, session.generation());
    EXPECT_EQ(frame->revision, session.revision());
    EXPECT_TRUE(frame->terminal);
    EXPECT_TRUE(session.atEnd());
    session.stop();
    pool.waitForOwner(PoolOwner::Animation);
    EXPECT_EQ(session.bufferStats().queuedBytes, 0);
}

TEST(Animation, TakingAFullMailboxWakesAnAlreadyPendingDemand) {
    WorkerPool pool(1);
    AnimationSession session(pool, source());
    QSignalSpy ready(&session, &AnimationSession::framesAvailable);
    ASSERT_TRUE(session.seek(0));
    ASSERT_TRY_EQ(ready.count(), 1);
    ASSERT_EQ(session.bufferStats().queuedFrames, 1);
    session.requestNext(); // the lane cannot fulfil this while frame zero occupies the slot
    // Leave the slot full long enough for the producer to return to its wait.
    QThread::msleep(10);
    auto first = session.takeFrame();
    ASSERT_TRUE(first);
    EXPECT_EQ(first->index, 0);
    first.reset();
    ASSERT_TRY_EQ(session.bufferStats().queuedFrames, 1);
    const auto second = session.takeFrame();
    ASSERT_TRUE(second);
    EXPECT_EQ(second->index, 1);
    EXPECT_TRUE(second->terminal);
}

TEST(Animation, OversizeFrameFailsWithoutUnboundedAllocationOrBusyRetry) {
    WorkerPool pool(1);
    AnimationSession session(pool, source(), 1);
    QSignalSpy ready(&session, &AnimationSession::framesAvailable);
    session.requestNext();
    ASSERT_TRY_TRUE(!session.error().isEmpty());
    ASSERT_TRY_EQ(ready.count(), 1);
    for(int i = 0; i < 10000; ++i)
        session.requestNext();
    const auto stats = session.bufferStats();
    EXPECT_EQ(stats.queuedBytes, 0);
    EXPECT_EQ(stats.reservedBytes, 0);
    EXPECT_EQ(stats.notifications, 1u);
    EXPECT_FALSE(stats.decoding);
    EXPECT_FALSE(session.takeFrame());
}

TEST(Animation, BudgetUsesTheEncodedFrameRatherThanTheCachedFirstFrameSize) {
    WorkerPool pool(1);
    auto inconsistent = std::make_shared<AnimationSource>(*source());
    inconsistent->firstFrame = std::make_shared<const QImage>(1, 1, QImage::Format_ARGB32);
    AnimationSession session(pool, inconsistent, 4);
    EXPECT_EQ(session.bufferStats().firstFrameBytes, 4);
    session.requestNext();
    ASSERT_TRY_TRUE(!session.error().isEmpty());
    EXPECT_FALSE(session.takeFrame());
    const auto stats = session.bufferStats();
    EXPECT_EQ(stats.queuedBytes, 0);
    EXPECT_EQ(stats.reservedBytes, 0);
    EXPECT_FALSE(stats.decoding);
    EXPECT_LE(stats.queuedBytes + stats.reservedBytes, stats.byteLimit);
}

TEST(Animation, LatestSeekWinsBeforeTheLaneCanStartAndInvalidSeekChangesNothing) {
    WorkerPool pool(1);
    auto gate = std::make_shared<Gate>();
    pool.submitSerial(PoolOwner::Maintenance, std::make_unique<GateJob>(gate));
    ASSERT_TRUE(gate->waitStarted());
    AnimationSession session(pool, source());
    for(int i = 0; i < 2000; ++i)
        ASSERT_TRUE(session.seek(i % 2));
    ASSERT_TRUE(session.seek(0));
    const quint64 revision = session.revision();
    EXPECT_FALSE(session.seek(-1));
    EXPECT_FALSE(session.seek(2));
    EXPECT_EQ(session.revision(), revision);
    gate->release();
    ASSERT_TRY_EQ(session.bufferStats().queuedFrames, 1);
    const auto frame = session.takeFrame();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->index, 0);
    EXPECT_EQ(frame->revision, revision);
    EXPECT_EQ(frame->image->pixelColor(0, 0), QColor(Qt::red));
    EXPECT_FALSE(session.atEnd());
    session.requestNext();
    ASSERT_TRY_EQ(session.bufferStats().queuedFrames, 1);
    EXPECT_EQ(session.takeFrame()->index, 1);
}

TEST(Animation, SeekSupersedesAnUndeliveredFrameAndRecoversFromDecodeError) {
    WorkerPool pool(1);
    auto input = source();
    input->frameCount = 0; // metadata may be unknown independently of the codec
    AnimationSession session(pool, input);
    session.requestNext();
    ASSERT_TRUE(withoutEvents([&] {
        return session.bufferStats().queuedFrames == 1;
    }));
    ASSERT_TRUE(session.seek(50));
    ASSERT_TRY_TRUE(!session.error().isEmpty());
    EXPECT_FALSE(session.takeFrame());
    ASSERT_TRUE(session.seek(0));
    ASSERT_TRY_EQ(session.bufferStats().queuedFrames, 1);
    const auto frame = session.takeFrame();
    ASSERT_TRUE(frame);
    EXPECT_EQ(frame->index, 0);
    EXPECT_EQ(frame->revision, session.revision());
    EXPECT_TRUE(session.error().isEmpty());
}

TEST(Animation, SupersededSessionAndStopCannotDeliverQueuedPixels) {
    WorkerPool pool(1);
    AnimationSession old(pool, source());
    QSignalSpy oldReady(&old, &AnimationSession::framesAvailable);
    old.requestNext();
    ASSERT_TRUE(withoutEvents([&] {
        return old.bufferStats().queuedFrames == 1;
    }));
    AnimationSession current(pool, source());
    EXPECT_GT(current.generation(), old.generation());
    current.requestNext();
    ASSERT_TRY_EQ(current.bufferStats().queuedFrames, 1);
    EXPECT_FALSE(old.takeFrame());
    EXPECT_EQ(oldReady.count(), 0);
    QSignalSpy currentReady(&current, &AnimationSession::framesAvailable);
    current.stop();
    QCoreApplication::processEvents();
    EXPECT_FALSE(current.takeFrame());
    EXPECT_EQ(currentReady.count(), 0);
    EXPECT_FALSE(current.seek(0));
    pool.waitForOwner(PoolOwner::Animation);
}

TEST(Animation, ClosingIdleSessionDoesNotWaitForTheLaneOrRetainPixels) {
    WorkerPool pool(1);
    auto gate = std::make_shared<Gate>();
    pool.submitSerial(PoolOwner::Maintenance, std::make_unique<GateJob>(gate));
    ASSERT_TRUE(gate->waitStarted());
    std::weak_ptr<const AnimationSource> captured;
    std::weak_ptr<const QImage> pixels;
    {
        auto input = source();
        captured = input;
        pixels = input->firstFrame;
        AnimationSession session(pool, input);
        input.reset();
        session.requestNext();
        session.stop();
        EXPECT_EQ(session.bufferStats().queuedBytes, 0);
    }
    EXPECT_TRUE(captured.expired());
    EXPECT_TRUE(pixels.expired());
    // Reaching this before release proves close did not join/wait for playback,
    // and the queued job retains neither captured bytes nor the first frame.
    gate->release();
    pool.waitForAll();
}

TEST(Animation, MissingFirstFrameFailsBeforeSubmittingAJob) {
    WorkerPool pool(1);
    auto input = source();
    input->firstFrame.reset();
    AnimationSession session(pool, input);
    EXPECT_FALSE(session.error().isEmpty());
    EXPECT_FALSE(session.seek(0));
    EXPECT_FALSE(pool.hasOutstandingWork(PoolOwner::Animation));
}
