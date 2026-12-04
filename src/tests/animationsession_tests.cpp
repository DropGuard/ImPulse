#include "gtest_qt.h"
#include "components/animationsession.h"
#include "components/workerpool/workerpool.h"
#include <QCoreApplication>
#include <QMetaObject>
#include <QSignalSpy>
#include <atomic>
#include <memory>
#include <utility>

namespace {

std::shared_ptr<const AnimationSource> twoFrameSource() {
    auto source = std::make_shared<AnimationSource>();
    source->bytes = QByteArray::fromBase64(
        "R0lGODlhAgACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACwAAAAAAgACAAAIBgABCAQQEAAh"
        "+QQBCgABACwAAAAAAgACAIEAAP8AAAAAAAAAAAAIBgABCAQQEAA7");
    source->format = "gif";
    auto firstFrame = std::make_shared<QImage>(2, 2, QImage::Format_ARGB32);
    firstFrame->fill(Qt::red);
    source->firstFrame = std::move(firstFrame);
    source->firstDelayMs = 100;
    source->frameCount = 2;
    return source;
}

void expectBudgetBound(const AnimationSession::BufferStats &stats) {
    EXPECT_GE(stats.liveBytes, 0);
    EXPECT_GE(stats.queuedBytes, 0);
    EXPECT_GE(stats.displayBytes, 0);
    EXPECT_GE(stats.reservedBytes, 0);
    EXPECT_LE(stats.queuedBytes, stats.liveBytes);
    EXPECT_LE(stats.displayBytes, stats.liveBytes);
    EXPECT_LE(stats.liveBytes + stats.reservedBytes, stats.byteLimit);
}

void expectSolidImage(const QImage &image, Qt::GlobalColor color) {
    EXPECT_EQ(image.size(), QSize(2, 2));
    for(int y = 0; y < image.height(); ++y) {
        for(int x = 0; x < image.width(); ++x)
            EXPECT_EQ(image.pixelColor(x, y), QColor(color));
    }
}

// Cross an ordinary worker and the GUI queue without a sleep. Its separate
// pool lane can progress while the animation mailbox remains occupied.
class GuiCheckpointJob final : public PoolJob {
  public:
    explicit GuiCheckpointJob(std::shared_ptr<std::atomic_bool> delivered) : m_delivered(std::move(delivered)) {
    }

    void run() override {
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [delivered = m_delivered] {
                delivered->store(true);
            },
            Qt::QueuedConnection);
    }

  private:
    std::shared_ptr<std::atomic_bool> m_delivered;
};

} // namespace

TEST(AnimationSessionRegression, takingQueuedFrameWakesPreviouslyRequestedSuccessor) {
    WorkerPool pool(1);
    const auto source = twoFrameSource();

    // No public API acknowledges entry into the mailbox condition wait.
    // Repeat the event-driven handoff to cover both request/take races.
    for(int round = 0; round < 8; ++round) {
        SCOPED_TRACE(round);
        // The first output stays live while its successor reserves the GIF
        // decoder's conservative 64-byte bound: 16 + 64 must fit together.
        AnimationSession session(pool, source, 80);
        QSignalSpy available(&session, &AnimationSession::framesAvailable);

        // seek(0) fills the mailbox with a nonterminal frame. requestNext()
        // must remain live even if its wake is consumed while that slot is full.
        ASSERT_TRUE(session.seek(0));
        ASSERT_TRY_EQ(session.bufferStats().queuedFrames, 1);
        ASSERT_TRY_EQ(available.count(), 1);
        ASSERT_FALSE(session.atEnd());
        session.requestNext();

        auto checkpoint = std::make_shared<std::atomic_bool>(false);
        pool.submit(PoolOwner::Maintenance, 0, std::make_unique<GuiCheckpointJob>(checkpoint));
        ASSERT_TRY_TRUE(checkpoint->load());
        ASSERT_EQ(session.bufferStats().queuedFrames, 1);
        EXPECT_EQ(available.count(), 1);

        auto first = session.takeFrame();
        ASSERT_TRUE(first.has_value());
        ASSERT_TRUE(first->image);
        EXPECT_EQ(first->index, 0);
        EXPECT_EQ(first->image->pixelColor(0, 0), QColor(Qt::red));

        // Deliberately make no second requestNext(): taking frame zero must
        // wake the request already outstanding for frame one.
        ASSERT_TRY_EQ(session.bufferStats().queuedFrames, 1);
        ASSERT_TRY_EQ(available.count(), 2);
        auto second = session.takeFrame();
        ASSERT_TRUE(second.has_value());
        ASSERT_TRUE(second->image);
        EXPECT_EQ(second->index, 1);
        EXPECT_EQ(second->image->pixelColor(0, 0), QColor(Qt::blue));
        EXPECT_EQ(second->generation, session.generation());
        EXPECT_EQ(second->revision, session.revision());
        EXPECT_TRUE(second->terminal);
        EXPECT_TRUE(session.error().isEmpty());
        expectBudgetBound(session.bufferStats());

        // Retain both outputs only for this handoff, not across rounds.
        first.reset();
        second.reset();
        EXPECT_EQ(session.bufferStats().liveBytes, 0);
        session.stop();
        ASSERT_TRY_TRUE(!pool.hasOutstandingWork(PoolOwner::Animation));
    }
}

TEST(AnimationSessionRegression, deliveryGuardAdmitsDisplayBeforePendingSuccessorReservation) {
    WorkerPool pool(1);
    const auto source = twoFrameSource();
    const qsizetype frameBytes = source->firstFrame->sizeInBytes();
    constexpr qsizetype byteLimit = 96;
    AnimationSession session(pool, source, byteLimit);
    QSignalSpy available(&session, &AnimationSession::framesAvailable);
    ASSERT_EQ(frameBytes, 16);

    auto previousDisplay = session.reserveDisplay(frameBytes);
    ASSERT_TRUE(previousDisplay);
    ASSERT_TRUE(session.seek(0));
    ASSERT_TRY_EQ(session.bufferStats().queuedFrames, 1);
    ASSERT_TRY_EQ(available.count(), 1);
    session.requestNext();

    auto checkpoint = std::make_shared<std::atomic_bool>(false);
    pool.submit(PoolOwner::Maintenance, 0, std::make_unique<GuiCheckpointJob>(checkpoint));
    ASSERT_TRY_TRUE(checkpoint->load());
    ASSERT_EQ(session.bufferStats().queuedFrames, 1);

    std::shared_ptr<void> deliveryGuard;
    auto first = session.takeFrame(&deliveryGuard);
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(first->image);
    ASSERT_TRUE(deliveryGuard);
    EXPECT_EQ(first->index, 0);
    EXPECT_FALSE(first->terminal);
    expectSolidImage(*first->image, Qt::red);

    // The old display and taken image cost 16 bytes each. A successor's
    // 64-byte reservation would fill this 96-byte budget and reject the new
    // display. The delivery hold must leave those bytes available to it.
    auto nextDisplay = session.reserveDisplay(frameBytes);
    ASSERT_TRUE(nextDisplay);
    auto stats = session.bufferStats();
    EXPECT_EQ(stats.liveBytes, 3 * frameBytes);
    EXPECT_EQ(stats.displayBytes, 2 * frameBytes);
    EXPECT_EQ(stats.reservedBytes, 0);
    EXPECT_EQ(stats.queuedFrames, 0);
    EXPECT_FALSE(stats.decoding);
    EXPECT_FALSE(stats.waitingForCapacity);
    expectBudgetBound(stats);

    // Even when the 64-byte decode would fit, copies of the delivery guard
    // keep the pending request paused until display conversion has finished.
    first.reset();
    auto lastDeliveryGuard = deliveryGuard;
    deliveryGuard.reset();
    checkpoint = std::make_shared<std::atomic_bool>(false);
    pool.submit(PoolOwner::Maintenance, 0, std::make_unique<GuiCheckpointJob>(checkpoint));
    ASSERT_TRY_TRUE(checkpoint->load());
    stats = session.bufferStats();
    EXPECT_EQ(stats.liveBytes, 2 * frameBytes);
    EXPECT_EQ(stats.reservedBytes, 0);
    EXPECT_EQ(stats.queuedFrames, 0);
    EXPECT_FALSE(stats.decoding);
    EXPECT_FALSE(stats.waitingForCapacity);
    EXPECT_EQ(available.count(), 1);
    expectBudgetBound(stats);

    // No new request is issued: releasing the final hold must wake the
    // successor already requested while the mailbox contained frame zero.
    lastDeliveryGuard.reset();
    ASSERT_TRY_EQ(session.bufferStats().queuedFrames, 1);
    ASSERT_TRY_EQ(available.count(), 2);
    auto second = session.takeFrame();
    ASSERT_TRUE(second.has_value());
    ASSERT_TRUE(second->image);
    EXPECT_EQ(second->index, 1);
    EXPECT_TRUE(second->terminal);
    expectSolidImage(*second->image, Qt::blue);
    EXPECT_TRUE(session.error().isEmpty());
    expectBudgetBound(session.bufferStats());
    second.reset();
    previousDisplay.reset();
    nextDisplay.reset();
    EXPECT_EQ(session.bufferStats().liveBytes, 0);
    session.stop();
    ASSERT_TRY_TRUE(!pool.hasOutstandingWork(PoolOwner::Animation));
}

TEST(AnimationSessionRegression, deliveryGuardCanOutliveStopAndSessionDestruction) {
    WorkerPool pool(1);
    const auto source = twoFrameSource();
    for(bool destroyBeforeRelease : {false, true}) {
        SCOPED_TRACE(destroyBeforeRelease);
        auto session = std::make_unique<AnimationSession>(pool, source, 96);
        ASSERT_TRUE(session->seek(0));
        ASSERT_TRY_EQ(session->bufferStats().queuedFrames, 1);
        session->requestNext();
        std::shared_ptr<void> deliveryGuard;
        auto frame = session->takeFrame(&deliveryGuard);
        ASSERT_TRUE(frame.has_value());
        ASSERT_TRUE(frame->image);
        ASSERT_TRUE(deliveryGuard);

        // Stop must finish the worker without waiting for a GUI delivery
        // hold, and its later release must only touch shared session state.
        session->stop();
        ASSERT_TRY_TRUE(!pool.hasOutstandingWork(PoolOwner::Animation));
        if(destroyBeforeRelease)
            session.reset();
        deliveryGuard.reset();
        expectSolidImage(*frame->image, Qt::red);
        frame.reset();
        if(session) {
            EXPECT_EQ(session->bufferStats().liveBytes, 0);
        }
        session.reset();
    }
}

TEST(AnimationSessionRegression, retainedImageCopiesHoldCapacityUntilFinalRelease) {
    WorkerPool pool(1);
    const auto source = twoFrameSource();
    const qsizetype frameBytes = source->firstFrame->sizeInBytes();
    constexpr qsizetype byteLimit = 64; // Pre-read GIF bound; actual output is 16 bytes.
    AnimationSession session(pool, source, byteLimit);
    QSignalSpy available(&session, &AnimationSession::framesAvailable);

    auto stats = session.bufferStats();
    EXPECT_EQ(frameBytes, 16);
    EXPECT_EQ(stats.inputBytes, source->bytes.size());
    EXPECT_EQ(stats.firstFrameBytes, frameBytes);
    EXPECT_EQ(stats.byteLimit, byteLimit);
    EXPECT_EQ(stats.liveBytes, 0);
    EXPECT_EQ(stats.displayBytes, 0);
    EXPECT_EQ(stats.queuedBytes, 0);
    EXPECT_EQ(stats.reservedBytes, 0);
    EXPECT_FALSE(stats.waitingForCapacity);
    EXPECT_GT(stats.inputBytes + stats.firstFrameBytes, stats.byteLimit);
    expectBudgetBound(stats);

    ASSERT_TRUE(session.seek(0));
    ASSERT_TRY_EQ(session.bufferStats().queuedFrames, 1);
    ASSERT_TRY_EQ(available.count(), 1);
    stats = session.bufferStats();
    EXPECT_EQ(stats.liveBytes, frameBytes);
    EXPECT_EQ(stats.queuedBytes, frameBytes);
    expectBudgetBound(stats);

    auto held = session.takeFrame();
    ASSERT_TRUE(held.has_value());
    ASSERT_TRUE(held->image);
    EXPECT_EQ(held->index, 0);
    expectSolidImage(*held->image, Qt::red);
    auto sharedCopy = held->image;
    std::weak_ptr<const QImage> heldImage = held->image;

    // The next allocation needs the conservative 64 bytes, not merely the
    // decoded frame's 16. Taking the mailbox did not release its live pixels.
    ASSERT_TRUE(session.seek(1));
    ASSERT_TRY_TRUE(session.bufferStats().waitingForCapacity);
    stats = session.bufferStats();
    EXPECT_EQ(stats.queuedFrames, 0);
    EXPECT_EQ(stats.queuedBytes, 0);
    EXPECT_EQ(stats.liveBytes, frameBytes);
    EXPECT_EQ(stats.reservedBytes, 0);
    EXPECT_EQ(available.count(), 1);
    EXPECT_TRUE(session.error().isEmpty());
    expectBudgetBound(stats);

    held.reset();
    EXPECT_FALSE(heldImage.expired());
    EXPECT_EQ(session.bufferStats().liveBytes, frameBytes);
    EXPECT_TRUE(session.bufferStats().waitingForCapacity);
    expectSolidImage(*sharedCopy, Qt::red);

    // A shallow QImage must carry the same lifetime credit even after every
    // shared_ptr to the session's image wrapper has gone away.
    QImage shallowCopy = *sharedCopy;
    EXPECT_EQ(shallowCopy.constBits(), sharedCopy->constBits());
    sharedCopy.reset();
    EXPECT_TRUE(heldImage.expired());
    stats = session.bufferStats();
    EXPECT_EQ(stats.liveBytes, frameBytes);
    EXPECT_EQ(stats.reservedBytes, 0);
    EXPECT_EQ(stats.queuedFrames, 0);
    EXPECT_TRUE(stats.waitingForCapacity);
    EXPECT_EQ(available.count(), 1);
    expectSolidImage(shallowCopy, Qt::red);
    expectBudgetBound(stats);

    // Releasing the final implicit-share is the capacity wake: no new seek or
    // requestNext is allowed to rescue a lost notification here.
    shallowCopy = QImage();
    ASSERT_TRY_EQ(session.bufferStats().queuedFrames, 1);
    ASSERT_TRY_EQ(available.count(), 2);
    stats = session.bufferStats();
    EXPECT_EQ(stats.liveBytes, frameBytes);
    EXPECT_EQ(stats.queuedBytes, frameBytes);
    EXPECT_EQ(stats.reservedBytes, 0);
    EXPECT_FALSE(stats.waitingForCapacity);
    expectBudgetBound(stats);

    auto next = session.takeFrame();
    ASSERT_TRUE(next.has_value());
    ASSERT_TRUE(next->image);
    EXPECT_EQ(next->index, 1);
    EXPECT_EQ(next->generation, session.generation());
    EXPECT_EQ(next->revision, session.revision());
    EXPECT_TRUE(next->terminal);
    expectSolidImage(*next->image, Qt::blue);
    EXPECT_TRUE(session.error().isEmpty());
    next.reset();
    EXPECT_EQ(session.bufferStats().liveBytes, 0);

    session.stop();
    ASSERT_TRY_TRUE(!pool.hasOutstandingWork(PoolOwner::Animation));
}

TEST(AnimationSessionRegression, seekWhileWaitingForCapacityPublishesOnlyLatestRequest) {
    WorkerPool pool(1);
    const auto source = twoFrameSource();
    const qsizetype frameBytes = source->firstFrame->sizeInBytes();
    AnimationSession session(pool, source, 64);
    QSignalSpy available(&session, &AnimationSession::framesAvailable);

    ASSERT_TRUE(session.seek(0));
    ASSERT_TRY_EQ(session.bufferStats().queuedFrames, 1);
    ASSERT_TRY_EQ(available.count(), 1);
    auto held = session.takeFrame();
    ASSERT_TRUE(held.has_value());
    ASSERT_TRUE(held->image);

    ASSERT_TRUE(session.seek(1));
    ASSERT_TRY_TRUE(session.bufferStats().waitingForCapacity);
    const quint64 supersededRevision = session.revision();
    ASSERT_TRUE(session.seek(0));
    const quint64 latestRevision = session.revision();
    ASSERT_GT(latestRevision, supersededRevision);

    auto checkpoint = std::make_shared<std::atomic_bool>(false);
    pool.submit(PoolOwner::Maintenance, 0, std::make_unique<GuiCheckpointJob>(checkpoint));
    ASSERT_TRY_TRUE(checkpoint->load());
    auto stats = session.bufferStats();
    EXPECT_EQ(stats.liveBytes, frameBytes);
    EXPECT_EQ(stats.queuedFrames, 0);
    EXPECT_EQ(stats.reservedBytes, 0);
    // Cancellation may briefly leave the old wait before the latest seek
    // enters its own wait; neither command may allocate or publish yet.
    EXPECT_EQ(available.count(), 1);
    expectBudgetBound(stats);

    held.reset();
    ASSERT_TRY_EQ(session.bufferStats().queuedFrames, 1);
    ASSERT_TRY_EQ(available.count(), 2);
    auto latest = session.takeFrame();
    ASSERT_TRUE(latest.has_value());
    ASSERT_TRUE(latest->image);
    EXPECT_EQ(latest->index, 0);
    EXPECT_EQ(latest->generation, session.generation());
    EXPECT_EQ(latest->revision, latestRevision);
    EXPECT_FALSE(latest->terminal);
    expectSolidImage(*latest->image, Qt::red);
    EXPECT_TRUE(session.error().isEmpty());
    stats = session.bufferStats();
    EXPECT_EQ(stats.liveBytes, frameBytes);
    EXPECT_EQ(stats.queuedFrames, 0);
    EXPECT_EQ(stats.reservedBytes, 0);
    EXPECT_FALSE(stats.waitingForCapacity);
    expectBudgetBound(stats);

    latest.reset();
    EXPECT_EQ(session.bufferStats().liveBytes, 0);
    session.stop();
    ASSERT_TRY_TRUE(!pool.hasOutstandingWork(PoolOwner::Animation));
    EXPECT_EQ(available.count(), 2);
}

TEST(AnimationSessionRegression, stopWhileWaitingForCapacityRetainsImagesBeyondSessionDestruction) {
    WorkerPool pool(1);
    auto source = twoFrameSource();
    const qsizetype frameBytes = source->firstFrame->sizeInBytes();
    auto session = std::make_unique<AnimationSession>(pool, source, 64);
    QSignalSpy available(session.get(), &AnimationSession::framesAvailable);

    ASSERT_TRUE(session->seek(0));
    ASSERT_TRY_EQ(session->bufferStats().queuedFrames, 1);
    ASSERT_TRY_EQ(available.count(), 1);
    auto held = session->takeFrame();
    ASSERT_TRUE(held.has_value());
    ASSERT_TRUE(held->image);
    auto sharedCopy = held->image;
    std::weak_ptr<const QImage> heldImage = sharedCopy;
    QImage shallowCopy = *sharedCopy;
    held.reset();

    ASSERT_TRUE(session->seek(1));
    ASSERT_TRY_TRUE(session->bufferStats().waitingForCapacity);
    auto stats = session->bufferStats();
    EXPECT_EQ(stats.liveBytes, frameBytes);
    EXPECT_EQ(stats.queuedFrames, 0);
    EXPECT_EQ(stats.reservedBytes, 0);
    expectBudgetBound(stats);

    session->stop();
    // First use the event-pumping bounded wait. The pool barrier is then safe
    // to call on the GUI thread and must not need the retained images released.
    ASSERT_TRY_TRUE(!pool.hasOutstandingWork(PoolOwner::Animation));
    pool.waitForOwner(PoolOwner::Animation);
    stats = session->bufferStats();
    EXPECT_EQ(stats.liveBytes, frameBytes);
    EXPECT_EQ(stats.queuedFrames, 0);
    EXPECT_EQ(stats.queuedBytes, 0);
    EXPECT_EQ(stats.reservedBytes, 0);
    EXPECT_FALSE(stats.waitingForCapacity);
    EXPECT_FALSE(stats.decoding);
    EXPECT_FALSE(session->takeFrame().has_value());
    EXPECT_FALSE(session->seek(0));
    EXPECT_EQ(available.count(), 1);
    expectBudgetBound(stats);
    expectSolidImage(*sharedCopy, Qt::red);
    expectSolidImage(shallowCopy, Qt::red);

    session.reset();
    source.reset();
    auto checkpoint = std::make_shared<std::atomic_bool>(false);
    pool.submit(PoolOwner::Maintenance, 0, std::make_unique<GuiCheckpointJob>(checkpoint));
    ASSERT_TRY_TRUE(checkpoint->load());
    EXPECT_EQ(available.count(), 1);
    EXPECT_FALSE(heldImage.expired());
    expectSolidImage(*sharedCopy, Qt::red);
    sharedCopy.reset();
    EXPECT_TRUE(heldImage.expired());
    expectSolidImage(shallowCopy, Qt::red);
    shallowCopy = QImage();
}
