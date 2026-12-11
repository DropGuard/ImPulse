// Real GUI coverage for the value/session animation boundary.  In particular,
// an accepted seek is not a displayed frame and a ready mailbox is not a clock.
// Keep the synthetic image plugin static in this test translation unit only.
#define QT_STATICPLUGIN
#include "gtest_qt.h"
#include "stack_test_helpers.h"
#include "testhelpers.h"
#include "components/animationsession.h"
#include "components/workerpool/workerpool.h"
#include "gui/overlays/videocontrols.h"
#include "gui/viewers/imageviewerv2.h"
#include "gui/viewers/viewerwidget.h"
#include <QApplication>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QGraphicsPixmapItem>
#include <QImageIOPlugin>
#include <QPointer>
#include <QSignalSpy>
#include <QSlider>
#include <QThread>
#include <QtPlugin>
#include <QtTest/QTest>
#include <condition_variable>
#include <mutex>

namespace {
QByteArray twoFrameGif() {
    return QByteArray::fromBase64("R0lGODlhAgACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACw"
                                  "AAAAAAgACAAAIBgABCAQQEAAh+QQBCgABACwAAAAAAgACAIEAAP8AAAAAAAAAAAAIBgABCAQ"
                                  "QEAA7");
}

std::shared_ptr<const AnimationSource> source(int count = 2, int firstDelay = 100) {
    auto value = std::make_shared<AnimationSource>();
    value->bytes = twoFrameGif();
    value->format = "gif";
    auto first = std::make_shared<QImage>(2, 2, QImage::Format_ARGB32);
    first->fill(Qt::red);
    value->firstFrame = std::move(first);
    value->firstDelayMs = firstDelay;
    value->frameCount = count;
    return value;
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

QColor displayedColor(ImageViewerV2 &viewer) {
    const auto items = viewer.scene()->items();
    for(auto *item : items) {
        if(auto *pixmap = qgraphicsitem_cast<QGraphicsPixmapItem *>(item)) {
            if(!pixmap->pixmap().isNull())
                return pixmap->pixmap().toImage().pixelColor(0, 0);
        }
    }
    return {};
}

struct Gate {
    std::mutex mutex;
    std::condition_variable changed;
    bool started = false;
    bool released = false;
    void release() {
        std::lock_guard lock(mutex);
        released = true;
        changed.notify_all();
    }
};

class GateJob final : public PoolJob {
  public:
    explicit GateJob(std::shared_ptr<Gate> gate) : m_gate(std::move(gate)) {
    }
    void run() override {
        std::unique_lock lock(m_gate->mutex);
        m_gate->started = true;
        m_gate->changed.notify_all();
        m_gate->changed.wait(lock, [this] {
            return m_gate->released;
        });
    }

  protected:
    void onCancelLocked() override {
        m_gate->release();
    }

  private:
    std::shared_ptr<Gate> m_gate;
};

// A test-local sequential codec is needed here: a GIF with source.frameCount=0
// still advertises its real count to QImageReader and publishes a terminal frame.
// This handler instead discovers EOF only on the following request.
class UnknownCountHandler final : public QImageIOHandler {
  public:
    bool canRead() const override {
        return m_next < 2;
    }
    bool read(QImage *image) override {
        if(!canRead())
            return false;
        *image = QImage(2, 2, QImage::Format_ARGB32);
        image->fill(m_next++ == 0 ? Qt::red : Qt::blue);
        return true;
    }
    int imageCount() const override {
        return 0;
    }
    int nextImageDelay() const override {
        return 200;
    }
    bool supportsOption(ImageOption option) const override {
        return option == Size || option == ImageFormat || option == Animation;
    }
    QVariant option(ImageOption option) const override {
        switch(option) {
        case Size: return QSize(2, 2);
        case ImageFormat: return QImage::Format_ARGB32;
        case Animation: return true;
        default: return {};
        }
    }

  private:
    int m_next = 0;
};

} // namespace

class UnknownCountPlugin final : public QImageIOPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QImageIOHandlerFactoryInterface_iid FILE "animation_unknown_count.json")
  public:
    Capabilities capabilities(QIODevice *, const QByteArray &format) const override {
        return format == "qimgv-test-unknown-count" ? CanRead : Capabilities{};
    }
    QImageIOHandler *create(QIODevice *device, const QByteArray &format) const override {
        auto *handler = new UnknownCountHandler;
        handler->setDevice(device);
        handler->setFormat(format);
        return handler;
    }
};

Q_IMPORT_PLUGIN(UnknownCountPlugin)

namespace {
class AnimationViewerTests : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;
};

TEST_F(AnimationViewerTests, CachedFirstFrameDisplayCreditFollowsTheFinalSharedPixmap) {
    WorkerPool pool(1);
    const auto value = source(1, 60000);
    const qsizetype frameBytes = value->firstFrame->sizeInBytes();
    auto session = std::make_shared<AnimationSession>(pool, value);
    ImageViewerV2 viewer;
    viewer.showAnimation(session);
    ASSERT_TRUE(viewer.isDisplaying());
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::red));
    auto stats = session->bufferStats();
    expectBudgetBound(stats);
    EXPECT_EQ(stats.displayBytes, frameBytes);
    EXPECT_EQ(stats.liveBytes, frameBytes);
    EXPECT_EQ(stats.queuedFrames, 0);
    EXPECT_EQ(stats.reservedBytes, 0);

    auto firstHandle = viewer.currentPixmap();
    auto lastHandle = viewer.currentPixmap();
    ASSERT_TRUE(firstHandle);
    ASSERT_EQ(firstHandle.get(), lastHandle.get());
    EXPECT_EQ(firstHandle->devicePixelRatio(), viewer.devicePixelRatioF());
    firstHandle.reset();
    EXPECT_EQ(session->bufferStats().displayBytes, frameBytes);
    viewer.closeImage();
    EXPECT_FALSE(viewer.isDisplaying());
    EXPECT_FALSE(viewer.currentPixmap());
    EXPECT_EQ(lastHandle->toImage().pixelColor(0, 0), QColor(Qt::red));
    stats = session->bufferStats();
    expectBudgetBound(stats);
    EXPECT_EQ(stats.displayBytes, frameBytes);
    EXPECT_EQ(stats.liveBytes, frameBytes);

    lastHandle.reset();
    ASSERT_TRUE(QTest::qWaitFor([&] {
        const auto released = session->bufferStats();
        return released.displayBytes == 0 && released.liveBytes == 0 && released.reservedBytes == 0;
    }));
    expectBudgetBound(session->bufferStats());
}

TEST_F(AnimationViewerTests, FrameReplacementReleasesEachDisplayCreditAfterItsFinalSharedPixmap) {
    WorkerPool pool(1);
    const auto value = source(2, 60000);
    const qsizetype frameBytes = value->firstFrame->sizeInBytes();
    auto session = std::make_shared<AnimationSession>(pool, value);
    ImageViewerV2 viewer;
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    viewer.showAnimation(session);
    viewer.stopAnimation();
    auto previous = viewer.currentPixmap();
    auto previousAlias = previous;
    ASSERT_TRUE(previous);
    ASSERT_TRUE(viewer.showAnimationFrame(1));
    ASSERT_TRUE(QTest::qWaitFor([&] {
        const auto stats = session->bufferStats();
        return frames.size() == 2 && !stats.decoding && stats.reservedBytes == 0;
    }));
    ASSERT_TRUE(session->error().isEmpty()) << session->error().toStdString();
    EXPECT_EQ(frames.last().at(0).toInt(), 1);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::blue));
    EXPECT_EQ(previous->toImage().pixelColor(0, 0), QColor(Qt::red));
    auto current = viewer.currentPixmap();
    ASSERT_TRUE(current);
    EXPECT_NE(previous.get(), current.get());
    auto stats = session->bufferStats();
    expectBudgetBound(stats);
    EXPECT_EQ(stats.displayBytes, 2 * frameBytes);
    EXPECT_EQ(stats.queuedFrames, 0);

    previous.reset();
    EXPECT_EQ(session->bufferStats().displayBytes, 2 * frameBytes);
    previousAlias.reset();
    stats = session->bufferStats();
    expectBudgetBound(stats);
    EXPECT_EQ(stats.displayBytes, frameBytes);
    // The scene and viewer still display the new pixels after API handles drop.
    current.reset();
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::blue));
    EXPECT_EQ(session->bufferStats().displayBytes, frameBytes);
    current = viewer.currentPixmap();
    viewer.closeImage();
    stats = session->bufferStats();
    expectBudgetBound(stats);
    EXPECT_EQ(stats.displayBytes, frameBytes);
    EXPECT_EQ(current->toImage().pixelColor(0, 0), QColor(Qt::blue));
    current.reset();
    ASSERT_TRUE(QTest::qWaitFor([&] {
        const auto released = session->bufferStats();
        return released.displayBytes == 0 && released.liveBytes == 0 && released.reservedBytes == 0;
    }));
    expectBudgetBound(session->bufferStats());
}

TEST_F(AnimationViewerTests, ReentrantFrameChangedResetKeepsOnlyAnExplicitPixmapHandleAlive) {
    WorkerPool pool(1);
    const auto value = source(2, 60000);
    const qsizetype frameBytes = value->firstFrame->sizeInBytes();
    auto session = std::make_shared<AnimationSession>(pool, value);
    ImageViewerV2 viewer;
    viewer.showAnimation(session);
    viewer.stopAnimation();
    std::shared_ptr<const QPixmap> retained;
    QObject::connect(&viewer, &ImageViewerV2::frameChanged, &viewer, [&](int index) {
        if(index == 0) {
            retained = viewer.currentPixmap();
            viewer.closeImage();
        }
    });

    ASSERT_TRUE(viewer.showAnimationFrame(0));
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return retained || !session->error().isEmpty();
    }));

    ASSERT_TRUE(session->error().isEmpty()) << session->error().toStdString();
    ASSERT_TRUE(retained);
    EXPECT_EQ(retained->toImage().pixelColor(0, 0), QColor(Qt::red));
    EXPECT_FALSE(viewer.isDisplaying());
    EXPECT_FALSE(viewer.hasAnimation());
    EXPECT_FALSE(viewer.currentPixmap());
    auto stats = session->bufferStats();
    expectBudgetBound(stats);
    EXPECT_EQ(stats.displayBytes, frameBytes);

    retained.reset();
    ASSERT_TRUE(QTest::qWaitFor([&] {
        const auto released = session->bufferStats();
        return released.displayBytes == 0 && released.liveBytes == 0;
    }));
    expectBudgetBound(session->bufferStats());
}

TEST_F(AnimationViewerTests, ReentrantFrameChangedReplacementRemainsTheDisplayedAnimation) {
    WorkerPool pool(1);
    auto original = std::make_shared<AnimationSession>(pool, source(2, 60000));
    auto replacementSource = std::make_shared<AnimationSource>(*source(1, 60000));
    auto green = std::make_shared<QImage>(2, 2, QImage::Format_ARGB32);
    green->fill(Qt::green);
    replacementSource->firstFrame = std::move(green);
    std::shared_ptr<AnimationSession> replacement;
    ImageViewerV2 viewer;
    std::shared_ptr<const QPixmap> retainedOriginal;
    bool replaced = false;
    QObject::connect(&viewer, &ImageViewerV2::frameChanged, &viewer, [&](int index) {
        if(index == 0 && !replaced) {
            replaced = true;
            retainedOriginal = viewer.currentPixmap();
            replacement = std::make_shared<AnimationSession>(pool, replacementSource);
            viewer.showAnimation(replacement);
        }
    });

    viewer.showAnimation(original);

    ASSERT_TRUE(replaced);
    ASSERT_TRUE(retainedOriginal);
    EXPECT_EQ(retainedOriginal->toImage().pixelColor(0, 0), QColor(Qt::red));
    EXPECT_TRUE(viewer.hasAnimation());
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::green));
    auto current = viewer.currentPixmap();
    ASSERT_TRUE(current);
    EXPECT_EQ(current->toImage().pixelColor(0, 0), QColor(Qt::green));
    EXPECT_EQ(current->devicePixelRatio(), viewer.devicePixelRatioF());
    auto originalStats = original->bufferStats();
    expectBudgetBound(originalStats);
    EXPECT_EQ(originalStats.displayBytes, 16);
    EXPECT_EQ(originalStats.liveBytes, 16);
    auto replacementStats = replacement->bufferStats();
    expectBudgetBound(replacementStats);
    EXPECT_EQ(replacementStats.displayBytes, 16);
    EXPECT_EQ(replacementStats.liveBytes, 16);

    retainedOriginal.reset();
    ASSERT_TRUE(QTest::qWaitFor([&] {
        const auto released = original->bufferStats();
        return released.displayBytes == 0 && released.liveBytes == 0;
    }));
    expectBudgetBound(original->bufferStats());
    viewer.closeImage();
    current.reset();
    ASSERT_TRUE(QTest::qWaitFor([&] {
        const auto released = replacement->bufferStats();
        return released.displayBytes == 0 && released.liveBytes == 0;
    }));
    expectBudgetBound(replacement->bufferStats());
}

TEST_F(AnimationViewerTests, ReentrantFitNotificationsCannotResumeTheReplacementAnimation) {
    for(bool fromFitMode : {false, true}) {
        SCOPED_TRACE(fromFitMode ? "fit-mode notification" : "scaleChanged");
        WorkerPool pool(1);
        QWidget parent;
        parent.resize(160, 120);
        ImageViewerV2 viewer(&parent);
        viewer.resize(parent.size());
        parent.show();
        coretest::drainEvents();
        ASSERT_TRUE(viewer.isVisible());
        ASSERT_GT(viewer.viewport()->width(), 0);
        ASSERT_GT(viewer.viewport()->height(), 0);
        viewer.setExpandImage(false);
        viewer.setFitMode(fromFitMode ? FIT_FREE : FIT_WINDOW);
        ASSERT_EQ(viewer.fitMode(), fromFitMode ? FIT_FREE : FIT_WINDOW);
        ASSERT_FLOAT_EQ(viewer.currentScale(), 1.0f);
        // Oversized cached frames make fitting this viewport change the scale.
        const QSize frameSize = viewer.viewport()->size() * (4.0 * viewer.devicePixelRatioF());
        ASSERT_GT(frameSize.width(), viewer.viewport()->width() * viewer.devicePixelRatioF());
        ASSERT_GT(frameSize.height(), viewer.viewport()->height() * viewer.devicePixelRatioF());
        auto originalSource = std::make_shared<AnimationSource>(*source(2, 60000));
        auto red = std::make_shared<QImage>(frameSize, QImage::Format_ARGB32);
        red->fill(Qt::red);
        originalSource->firstFrame = std::move(red);
        auto original = std::make_shared<AnimationSession>(pool, originalSource);
        auto replacementSource = std::make_shared<AnimationSource>(*source(1, 60000));
        auto green = std::make_shared<QImage>(frameSize, QImage::Format_ARGB32);
        green->fill(Qt::green);
        replacementSource->firstFrame = std::move(green);
        std::shared_ptr<AnimationSession> replacement;
        QSignalSpy paused(&viewer, &ImageViewerV2::animationPaused);
        bool replaced = false;
        const auto replace = [&] {
            if(replaced)
                return;
            replaced = true;
            // Constructing a session retires the pool's previous animation lane.
            replacement = std::make_shared<AnimationSession>(pool, replacementSource);
            viewer.showAnimation(replacement);
            viewer.stopAnimation();
        };
        auto fitNotifier = viewer.observeFitMode([&] {
            if(fromFitMode) {
                EXPECT_NE(viewer.fitMode(), FIT_FREE);
                replace();
            }
        });
        QObject::connect(&viewer, &ImageViewerV2::scaleChanged, &viewer, [&](qreal scale) {
            if(!fromFitMode) {
                EXPECT_LT(scale, 1.0);
                replace();
            }
        });

        viewer.showAnimation(original);

        ASSERT_TRUE(replaced);
        EXPECT_TRUE(viewer.hasAnimation());
        EXPECT_EQ(displayedColor(viewer), QColor(Qt::green));
        ASSERT_EQ(paused.size(), 2);
        EXPECT_FALSE(paused.first().at(0).toBool());
        EXPECT_TRUE(paused.last().at(0).toBool());
        EXPECT_EQ(original->bufferStats().displayBytes, 0);
        // The replacement's explicit pause belongs to its own presentation.
        // Only this later public request may start it again.
        viewer.startAnimation();
        ASSERT_EQ(paused.size(), 3);
        EXPECT_FALSE(paused.last().at(0).toBool());
        viewer.stopAnimation();
    }
}

TEST_F(AnimationViewerTests, ScaleChangedCanDestroyTheViewerDuringInitialPresentation) {
    for(bool animated : {false, true}) {
        SCOPED_TRACE(animated ? "animation" : "static image");
        WorkerPool pool(1);
        QWidget parent;
        auto *viewer = new ImageViewerV2(&parent);
        viewer->setExpandImage(true);
        viewer->setFitMode(FIT_WINDOW);
        QPointer<ImageViewerV2> alive(viewer);
        bool notified = false;
        QObject receiver;
        QObject::connect(viewer, &ImageViewerV2::scaleChanged, &receiver, [viewer, &notified](qreal) {
            notified = true;
            delete viewer;
        });
        auto session = std::make_shared<AnimationSession>(pool, source(1, 60000));

        if(animated) {
            viewer->showAnimation(session);
        } else {
            auto pixmap = std::make_unique<QPixmap>(2, 2);
            pixmap->fill(Qt::red);
            viewer->showImage(std::move(pixmap));
        }

        EXPECT_TRUE(notified);
        EXPECT_TRUE(alive.isNull());
        EXPECT_EQ(session->bufferStats().displayBytes, 0);
    }
}

TEST_F(AnimationViewerTests, SingleFrameLoopDoesNotSeekDecodeOrRepublishTheCachedFrame) {
    WorkerPool pool(1);
    auto value = std::make_shared<AnimationSource>(*source(1, 1));
    // Cached single-frame playback must never need to open the encoded stream.
    value->bytes = QByteArray("single cached frame has no decodable stream");
    auto session = std::make_shared<AnimationSession>(pool, value);
    ImageViewerV2 viewer;
    viewer.setLoopPlayback(true);
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    QSignalSpy finished(&viewer, &ImageViewerV2::playbackFinished);
    const auto revision = session->revision();
    viewer.showAnimation(session);
    ASSERT_EQ(frames.size(), 1);
    EXPECT_EQ(frames.first().at(0).toInt(), 0);
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return finished.size() == 1;
    }));
    for(int i = 0; i < 3; ++i) {
        ASSERT_TRUE(QMetaObject::invokeMethod(&viewer, "onAnimationTimer", Qt::DirectConnection));
        QTest::qWait(5);
    }
    EXPECT_EQ(session->revision(), revision);
    EXPECT_TRUE(session->error().isEmpty());
    EXPECT_EQ(frames.size(), 1);
    EXPECT_EQ(finished.size(), 1);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::red));
    const auto stats = session->bufferStats();
    expectBudgetBound(stats);
    EXPECT_EQ(stats.notifications, 0);
    EXPECT_EQ(stats.queuedFrames, 0);
    EXPECT_EQ(stats.reservedBytes, 0);
    EXPECT_FALSE(stats.decoding);
}

TEST_F(AnimationViewerTests, UnknownEofAfterPausePreservesTheLateFramesFullActiveDuration) {
    WorkerPool pool(1);
    auto gate = std::make_shared<Gate>();
    pool.submitSerial(PoolOwner::Maintenance, std::make_unique<GateJob>(gate));
    auto value = std::make_shared<AnimationSource>(*source(0, 1));
    value->format = "qimgv-test-unknown-count";
    auto session = std::make_shared<AnimationSession>(pool, value);
    ImageViewerV2 viewer;
    viewer.setLoopPlayback(false);
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    QSignalSpy finished(&viewer, &ImageViewerV2::playbackFinished);
    bool pausedOnBlue = false;
    QObject::connect(&viewer, &ImageViewerV2::frameChanged, &viewer, [&](int index) {
        if(index == 1) {
            pausedOnBlue = true;
            viewer.stopAnimation();
        }
    });
    viewer.showAnimation(session);
    QTest::qWait(30); // The first deadline expires while the lane is gated.
    EXPECT_EQ(frames.size(), 1);
    gate->release();
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return pausedOnBlue || !session->error().isEmpty();
    }));
    ASSERT_TRUE(session->error().isEmpty()) << session->error().toStdString();
    ASSERT_TRUE(pausedOnBlue);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::blue));
    EXPECT_EQ(session->frameCount(), 0);
    QTest::qWait(60);
    EXPECT_TRUE(finished.isEmpty());

    QElapsedTimer resumed;
    resumed.start();
    viewer.startAnimation();
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return finished.size() == 1;
    }));
    // A raw wall-clock shownAt would consume the 60 ms pause and finish early.
    EXPECT_GE(resumed.elapsed(), 190);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::blue));
    EXPECT_EQ(frames.size(), 2);
    coretest::drainEvents();
    EXPECT_EQ(finished.size(), 1);
}

TEST_F(AnimationViewerTests, SourceFirstFrameAndReadyNextFrameObeyTheDeadline) {
    WorkerPool pool(1);
    auto session = std::make_shared<AnimationSession>(pool, source(2, 60000));
    ImageViewerV2 viewer;
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    viewer.showAnimation(session);
    ASSERT_EQ(frames.size(), 1);
    EXPECT_EQ(frames.at(0).at(0).toInt(), 0);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::red));
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return session->bufferStats().queuedFrames == 1;
    }));
    coretest::drainEvents();
    EXPECT_EQ(frames.size(), 1); // Notification/prefetch cannot display early.
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::red));
    viewer.stopAnimation();
    ASSERT_TRUE(viewer.showAnimationFrame(1));
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return frames.size() == 2;
    }));
    EXPECT_EQ(frames.at(1).at(0).toInt(), 1);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::blue));
}

TEST_F(AnimationViewerTests, LoopToggleAndManualSeekPreserveUserPause) {
    WorkerPool pool(1);
    auto session = std::make_shared<AnimationSession>(pool, source(2, 60000));
    ImageViewerV2 viewer;
    QSignalSpy paused(&viewer, &ImageViewerV2::animationPaused);
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    viewer.showAnimation(session);
    viewer.stopAnimation();
    paused.clear();
    viewer.setLoopPlayback(false);
    viewer.setLoopPlayback(true);
    viewer.nextFrame();
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return frames.size() == 2;
    }));
    EXPECT_TRUE(paused.isEmpty());
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::blue));
    ASSERT_TRUE(QMetaObject::invokeMethod(&viewer, "onAnimationTimer", Qt::DirectConnection));
    EXPECT_EQ(frames.size(), 2);
    viewer.pauseResume();
    ASSERT_FALSE(paused.isEmpty());
    EXPECT_FALSE(paused.last().at(0).toBool());
}

TEST_F(AnimationViewerTests, AutomaticLoopDisplaysTerminalThenFirstWithoutFinishing) {
    WorkerPool pool(1);
    auto session = std::make_shared<AnimationSession>(pool, source(2, 1));
    ImageViewerV2 viewer;
    viewer.setLoopPlayback(true);
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    QSignalSpy finished(&viewer, &ImageViewerV2::playbackFinished);
    QObject::connect(&viewer, &ImageViewerV2::frameChanged, &viewer, [&](int) {
        if(frames.size() == 3)
            viewer.stopAnimation();
    });
    viewer.showAnimation(session);
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return frames.size() == 3;
    }));
    ASSERT_EQ(frames.size(), 3);
    EXPECT_EQ(frames.at(0).at(0).toInt(), 0);
    EXPECT_EQ(frames.at(1).at(0).toInt(), 1);
    EXPECT_EQ(frames.at(2).at(0).toInt(), 0);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::red));
    EXPECT_TRUE(finished.isEmpty());
}

TEST_F(AnimationViewerTests, ReplacedSessionCannotDeliverItsQueuedSeekResult) {
    WorkerPool pool(1);
    auto previous = std::make_shared<AnimationSession>(pool, source(2, 60000));
    ImageViewerV2 viewer;
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    viewer.showAnimation(previous);
    viewer.stopAnimation();
    ASSERT_TRUE(viewer.showAnimationFrame(1));
    // Do not pump the GUI: leave the old session's ready notification queued.
    QDeadlineTimer readyDeadline(2000);
    while(previous->bufferStats().queuedFrames != 1 && !readyDeadline.hasExpired())
        QThread::yieldCurrentThread();
    ASSERT_EQ(previous->bufferStats().queuedFrames, 1u);
    auto replacementSource = std::make_shared<AnimationSource>(*source(2, 60000));
    auto green = std::make_shared<QImage>(2, 2, QImage::Format_ARGB32);
    green->fill(Qt::green);
    replacementSource->firstFrame = std::move(green);
    auto replacement = std::make_shared<AnimationSession>(pool, std::move(replacementSource));
    ASSERT_NE(previous->generation(), replacement->generation());
    frames.clear();
    viewer.showAnimation(replacement);
    viewer.stopAnimation();
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return replacement->bufferStats().queuedFrames == 1;
    }));
    coretest::drainEvents();
    ASSERT_EQ(frames.size(), 1);
    EXPECT_EQ(frames.first().at(0).toInt(), 0);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::green));
}

TEST_F(AnimationViewerTests, ResumePreservesAnExpiredDeadlineInsteadOfRestartingTheFrame) {
    WorkerPool pool(1);
    const auto value = source(2, 1000);
    auto session = std::make_shared<AnimationSession>(pool, value);
    ImageViewerV2 viewer;
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    QSignalSpy finished(&viewer, &ImageViewerV2::playbackFinished);
    viewer.showAnimation(session);
    // Prepare the decoded frame without dispatching the viewer's timer. The
    // source's first-frame duration then expires while that frame stays visible.
    QDeadlineTimer readyDeadline(2000);
    while(session->bufferStats().queuedFrames != 1 && !readyDeadline.hasExpired())
        QThread::yieldCurrentThread();
    ASSERT_EQ(session->bufferStats().queuedFrames, 1u);
    QTest::qSleep(value->firstDelayMs + 1);
    ASSERT_EQ(frames.size(), 1);
    viewer.stopAnimation();
    viewer.startAnimation();
    ASSERT_TRUE(QMetaObject::invokeMethod(&viewer, "onAnimationTimer", Qt::DirectConnection));
    ASSERT_EQ(frames.size(), 2);
    EXPECT_EQ(frames.last().at(0).toInt(), 1);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::blue));
    EXPECT_TRUE(finished.isEmpty());
}

TEST_F(AnimationViewerTests, ResumeWithTimeRemainingDoesNotDisplayThePrefetchedFrameImmediately) {
    WorkerPool pool(1);
    auto session = std::make_shared<AnimationSession>(pool, source(2, 60000));
    ImageViewerV2 viewer;
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    QSignalSpy paused(&viewer, &ImageViewerV2::animationPaused);
    viewer.showAnimation(session);
    viewer.stopAnimation();
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return session->bufferStats().queuedFrames == 1;
    }));
    coretest::drainEvents();
    ASSERT_EQ(frames.size(), 1);
    ASSERT_FALSE(paused.isEmpty());
    EXPECT_TRUE(paused.last().at(0).toBool());
    viewer.startAnimation();
    ASSERT_TRUE(QMetaObject::invokeMethod(&viewer, "onAnimationTimer", Qt::DirectConnection));
    EXPECT_EQ(frames.size(), 1);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::red));
    ASSERT_FALSE(paused.isEmpty());
    EXPECT_FALSE(paused.last().at(0).toBool());
    viewer.stopAnimation();
}

TEST_F(AnimationViewerTests, ResumeRestoresTheDeadlineBeforeNotifyingPlayback) {
    WorkerPool pool(1);
    const auto value = source(2, 250);
    auto session = std::make_shared<AnimationSession>(pool, value);
    ImageViewerV2 viewer;
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    viewer.showAnimation(session);
    viewer.stopAnimation();
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return session->bufferStats().queuedFrames == 1;
    }));
    // Expire the old wall-clock deadline while playback is paused. The ready
    // frame must still wait for the first frame's remaining active duration.
    QTest::qSleep(value->firstDelayMs + 1);
    ASSERT_EQ(frames.size(), 1);
    bool notified = false;
    QObject::connect(&viewer, &ImageViewerV2::animationPaused, &viewer, [&](bool paused) {
        if(!paused) {
            notified = true;
            EXPECT_TRUE(QMetaObject::invokeMethod(&viewer, "onAnimationTimer", Qt::DirectConnection));
        }
    });

    viewer.startAnimation();

    EXPECT_TRUE(notified);
    EXPECT_EQ(frames.size(), 1);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::red));
    viewer.stopAnimation();
}

TEST_F(AnimationViewerTests, PauseWhileWaitingForDecodeDoesNotAccidentallyResume) {
    WorkerPool pool(1);
    auto gate = std::make_shared<Gate>();
    pool.submitSerial(PoolOwner::Maintenance, std::make_unique<GateJob>(gate));
    auto session = std::make_shared<AnimationSession>(pool, source(2, 1));
    ImageViewerV2 viewer;
    QSignalSpy paused(&viewer, &ImageViewerV2::animationPaused);
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    viewer.showAnimation(session);
    QTest::qWait(5); // Let the expired deadline enter the decoder-wait state.
    paused.clear();
    viewer.pauseResume();
    ASSERT_EQ(paused.size(), 1);
    EXPECT_TRUE(paused.first().at(0).toBool());
    gate->release();
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return session->bufferStats().queuedFrames == 1;
    }));
    coretest::drainEvents();
    EXPECT_EQ(frames.size(), 1);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::red));
}

TEST_F(AnimationViewerTests, SlowLatestSeekDoesNotReportUndisplayedIndexOrCount) {
    WorkerPool pool(1);
    auto gate = std::make_shared<Gate>();
    pool.submitSerial(PoolOwner::Maintenance, std::make_unique<GateJob>(gate));
    auto session = std::make_shared<AnimationSession>(pool, source(0, 60000));
    ImageViewerV2 viewer;
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    QSignalSpy durations(&viewer, &ImageViewerV2::durationChanged);
    viewer.showAnimation(session);
    viewer.stopAnimation();
    ASSERT_TRUE(viewer.showAnimationFrame(0));
    ASSERT_TRUE(viewer.showAnimationFrame(1));
    coretest::drainEvents();
    EXPECT_EQ(frames.size(), 1);
    EXPECT_EQ(durations.size(), 1);
    EXPECT_EQ(durations.first().at(0).toInt(), 0);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::red));
    gate->release();
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return frames.size() == 2;
    }));
    EXPECT_EQ(frames.last().at(0).toInt(), 1);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::blue));
}

TEST_F(AnimationViewerTests, FailedAcceptedSeekKeepsPixelsAndFrameNotification) {
    WorkerPool pool(1);
    auto session = std::make_shared<AnimationSession>(pool, source(0, 60000));
    ImageViewerV2 viewer;
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    viewer.showAnimation(session);
    viewer.stopAnimation();
    ASSERT_TRUE(viewer.showAnimationFrame(50)); // Unknown count: accepted, not done.
    EXPECT_EQ(frames.size(), 1);
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return !session->error().isEmpty();
    }));
    coretest::drainEvents();
    EXPECT_EQ(frames.size(), 1);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::red));
    ASSERT_TRUE(viewer.showAnimationFrame(1));
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return frames.size() == 2;
    }));
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::blue));
}

TEST_F(AnimationViewerTests, ActiveDecodeFailureCompletesPlaybackExactlyOnce) {
    WorkerPool pool(1);
    auto invalid = std::make_shared<AnimationSource>(*source());
    invalid->bytes = QByteArray("not an animation");
    auto session = std::make_shared<AnimationSession>(pool, invalid);
    ImageViewerV2 viewer;
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    QSignalSpy finished(&viewer, &ImageViewerV2::playbackFinished);
    viewer.showAnimation(session);
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return finished.size() == 1;
    }));
    EXPECT_EQ(frames.size(), 1);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::red));
    for(int i = 0; i < 3; ++i)
        ASSERT_TRUE(QMetaObject::invokeMethod(&viewer, "onAnimationTimer", Qt::DirectConnection));
    EXPECT_EQ(finished.size(), 1);
}

TEST_F(AnimationViewerTests, TimerObservesDecodeFailureBeforeTheQueuedNotification) {
    WorkerPool pool(1);
    auto invalid = std::make_shared<AnimationSource>(*source(2, 1));
    invalid->bytes = QByteArray("not an animation");
    auto session = std::make_shared<AnimationSession>(pool, invalid);
    ImageViewerV2 viewer;
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    QSignalSpy finished(&viewer, &ImageViewerV2::playbackFinished);
    QElapsedTimer elapsed;
    elapsed.start();
    viewer.showAnimation(session);
    // Leave the worker's notification queued while the first frame expires.
    QDeadlineTimer deadline(2000);
    while((session->error().isEmpty() || elapsed.elapsed() < 2) && !deadline.hasExpired())
        QThread::yieldCurrentThread();
    ASSERT_FALSE(session->error().isEmpty());
    EXPECT_TRUE(finished.isEmpty());
    ASSERT_TRUE(QMetaObject::invokeMethod(&viewer, "onAnimationTimer", Qt::DirectConnection));
    ASSERT_EQ(finished.size(), 1);
    coretest::drainEvents();
    EXPECT_EQ(finished.size(), 1);
    EXPECT_EQ(frames.size(), 1);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::red));
}

TEST_F(AnimationViewerTests, PausedSeekDecodeFailureDoesNotCompletePlayback) {
    WorkerPool pool(1);
    auto invalid = std::make_shared<AnimationSource>(*source());
    invalid->bytes = QByteArray("not an animation");
    auto session = std::make_shared<AnimationSession>(pool, invalid);
    ImageViewerV2 viewer;
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    QSignalSpy finished(&viewer, &ImageViewerV2::playbackFinished);
    viewer.showAnimation(session);
    viewer.stopAnimation();
    ASSERT_TRUE(viewer.showAnimationFrame(1));
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return !session->error().isEmpty();
    }));
    coretest::drainEvents();
    EXPECT_TRUE(finished.isEmpty());
    EXPECT_EQ(frames.size(), 1);
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::red));
}

TEST_F(AnimationViewerTests, TerminalFrameGetsItsFullDelayAndFinishesExactlyOnce) {
    WorkerPool pool(1);
    auto session = std::make_shared<AnimationSession>(pool, source(2, 1));
    ImageViewerV2 viewer;
    viewer.setLoopPlayback(false);
    QSignalSpy frames(&viewer, &ImageViewerV2::frameChanged);
    QSignalSpy finished(&viewer, &ImageViewerV2::playbackFinished);
    viewer.showAnimation(session);
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return frames.size() == 2;
    }));
    EXPECT_EQ(displayedColor(viewer), QColor(Qt::blue));
    QElapsedTimer terminalShown;
    terminalShown.start();
    EXPECT_TRUE(finished.isEmpty());
    ASSERT_TRUE(QMetaObject::invokeMethod(&viewer, "onAnimationTimer", Qt::DirectConnection));
    EXPECT_TRUE(finished.isEmpty());
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return finished.size() == 1;
    }));
    // qWaitFor may observe rendering up to one event-loop polling interval late.
    EXPECT_GE(terminalShown.elapsed(), 50);
    for(int i = 0; i < 3; ++i)
        ASSERT_TRUE(QMetaObject::invokeMethod(&viewer, "onAnimationTimer", Qt::DirectConnection));
    EXPECT_EQ(finished.size(), 1);
    EXPECT_EQ(frames.size(), 2);
}

TEST_F(AnimationViewerTests, UnknownDurationDisablesOnlyTheSeekSlider) {
    VideoControls controls;
    controls.setMode(PLAYBACK_ANIMATION);
    controls.setPlaybackDuration(0);
    const auto sliders = controls.findChildren<QSlider *>();
    ASSERT_EQ(sliders.size(), 1);
    EXPECT_FALSE(sliders.first()->isEnabled());
    controls.setPlaybackDuration(2);
    EXPECT_TRUE(sliders.first()->isEnabled());
}

TEST_F(AnimationViewerTests, OffscreenViewerForwardsOnePlaybackFinishedForSlideshow) {
    WorkerPool pool(1);
    ViewerWidget viewer;
    viewer.setLoopPlayback(false);
    QSignalSpy finished(&viewer, &ViewerWidget::playbackFinished);
    ASSERT_TRUE(viewer.showAnimation(std::make_shared<AnimationSession>(pool, source(2, 1))));
    ASSERT_TRUE(QTest::qWaitFor([&] {
        return finished.size() == 1;
    }));
    coretest::drainEvents();
    EXPECT_EQ(finished.size(), 1);
}
} // namespace

#include "animation_viewer_tests.moc"
