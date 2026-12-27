#include "gtest_qt.h"
#include <utility>
#include <QSignalSpy>
#include <QApplication>
#include <QGraphicsPixmapItem>

#include "core_test_helpers.h"
#include "manual_scheduler.h"
#include "testhelpers.h"
#include "core.h"
#include "settings.h"
#include "components/actionmanager/actionmanager.h"
#include "components/animationsession.h"
#include "components/scriptmanager/scriptmanager.h"
#include "components/workerpool/workerpool.h"
#include "animation/animationtypes.h"
#include "gui/dialogs/settingsdialog.h"
#include "gui/viewers/imageviewerv2.h"

import impulse.images;

namespace {
QByteArray twoFrameGif() {
    return QByteArray::fromBase64("R0lGODlhAgACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACw"
                                  "AAAAAAgACAAAIBgABCAQQEAAh+QQBCgABACwAAAAAAgACAIEAAP8AAAAAAAAAAAAIBgABCAQ"
                                  "QEAA7");
}

QByteArray singleFrameGif() {
    return QByteArray::fromBase64("R0lGODlhAgACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACw"
                                  "AAAAAAgACAAAIBgABCAQQEAA7");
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
} // namespace

class TestSlideshow : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;
    QString m_base;

    void writeImage(const QString &path) {
        EXPECT_TRUE(makeImageFile(path, QSize(8, 8)));
    }
    QString uniqueDir(const QString &tag) {
        const QString dir = QDir(m_base).filePath(tag + QStringLiteral("-%1").arg(QCoreApplication::applicationPid()));
        QDir().mkpath(dir);
        return dir;
    }

    // A headless Core over the three fakes, built on first use.
    Core &core() {
        if(!m_core)
            m_core = std::make_unique<Core>(headlessDeps());
        return *m_core;
    }

    Core::Deps headlessDeps() {
        Core::Deps deps;
        deps.headless = true;
        deps.ui = &m_ui;
        deps.overlays = &m_overlays;
        deps.view = &m_view;
        return deps;
    }

    coretest::FakeInteractions m_ui;
    coretest::FakeOverlayHost m_overlays;
    coretest::RecordingView m_view;
    std::unique_ptr<Core> m_core;

    void SetUp() override {
        EXPECT_TRUE(m_home.path() != nullptr);
        m_base = QDir(m_home.path()).filePath("slideshow");
        EXPECT_TRUE(QDir().mkpath(m_base));
    }

    QStringList slideshowFiles(const QString &tag) {
        const QString dir = QDir(m_base).filePath(tag);
        // not an immediate return: this helper has a value to hand back — the
        // same reason dropPosOverThumbnail reports through a non-fatal failure
        if(!QDir().mkpath(dir))
            ADD_FAILURE_AT(__FILE__, __LINE__) << "cannot create the slideshow fixture directory";
        QStringList files;
        for(int i = 1; i <= 4; ++i) {
            const QString f = dir + QStringLiteral("/s%1.png").arg(i);
            QImage img(8, 8, QImage::Format_RGB32);
            img.fill(Qt::red);
            if(!img.save(f, "PNG"))
                ADD_FAILURE_AT(__FILE__, __LINE__) << qPrintable(QStringLiteral("cannot write ") + f);
            files << f;
        }
        return files;
    }

    // the QTRY_* vocabulary's gtest form: pump events until the condition
    // holds or the deadline expires. QTRY_VERIFY_WITH_TIMEOUT wraps QVERIFY,
    // whose failure path is a bare return that reports nothing outside a
    // QTest::qExec run — measured in this very conversion.
    static bool waitSettled(Core &c) {
        return QTest::qWaitFor(
            [&c] {
                return c.isSettled();
            },
            10000);
    }
};

TEST_F(TestSlideshow, spacePausesAnimationButTogglesFitOnStillImages) {
    const auto animation = QDir(m_base).filePath("a.gif");
    const auto still = QDir(m_base).filePath("b.png");
    writeTestFile(animation, twoFrameGif());
    writeImage(still);
    Core c;
    ASSERT_TRUE(c.loadPath(animation));
    ASSERT_TRUE(waitSettled(c));
    auto *window = c.mainWindow();
    window->show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(window));
    window->activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(window));
    auto *viewer = window->viewer();
    viewer->setFocus();
    auto *canvas = viewer->findChild<ImageViewerV2 *>();
    ASSERT_TRUE(canvas && canvas->hasAnimation());
    const auto fit = viewer->fitMode();
    QSignalSpy paused(canvas, &ImageViewerV2::animationPaused);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Space));
    ASSERT_EQ(paused.size(), 1);
    EXPECT_TRUE(paused.last().at(0).toBool());
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Space));
    ASSERT_EQ(paused.size(), 2);
    EXPECT_FALSE(paused.last().at(0).toBool());
    EXPECT_EQ(viewer->fitMode(), fit);

    ASSERT_TRUE(c.loadPath(still));
    ASSERT_TRUE(waitSettled(c));
    ASSERT_FALSE(canvas->hasAnimation());
    window->fitWindow();
    viewer->setFocus();
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Space));
    EXPECT_EQ(viewer->fitMode(), FIT_ORIGINAL);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Space));
    EXPECT_EQ(viewer->fitMode(), FIT_WINDOW);
}

TEST_F(TestSlideshow, slideshowLifecycleRequestsLoopPlaybackOffThenOn) {
    const QStringList files = slideshowFiles("show1");
    EXPECT_TRUE(core().loadPath(files.at(0)));
    EXPECT_TRUE(waitSettled(core()));
    // the loop request lands on the view seam; RecordingView keeps every value

    core().toggleSlideshow();
    EXPECT_TRUE(core().viewState().slideshow);
    EXPECT_TRUE(core().slideshowTickArmed());
    EXPECT_EQ(m_view.loopPlaybackRequests, 1);
    EXPECT_EQ(m_view.loopPlaybackValues.at(0), false);

    // a second start with the flag already set is the no-op it must be:
    // re-arming would emit a second request and re-enter enableDocumentView
    core().startSlideshow();
    EXPECT_EQ(m_view.loopPlaybackRequests, 1);

    core().toggleSlideshow();
    EXPECT_TRUE(!core().viewState().slideshow);
    EXPECT_FALSE(core().slideshowTickArmed());
    EXPECT_EQ(m_view.loopPlaybackRequests, 2);
    EXPECT_EQ(m_view.loopPlaybackValues.at(1), true);

    core().stopSlideshow();
    EXPECT_EQ(m_view.loopPlaybackRequests, 2);
}

TEST_F(TestSlideshow, animatedSlideshowWaitsForPlaybackFinishedAndThenLoadsTheNextImage) {
    const QString dir = uniqueDir("animated_show");
    const QString animationPath = dir + "/01.gif";
    const QString nextPath = dir + "/02.png";
    QFile file(animationPath);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray bytes = twoFrameGif();
    ASSERT_EQ(file.write(bytes), bytes.size());
    file.close();
    ASSERT_TRUE(makeImageFile(nextPath, QSize(8, 8)));

    ManualScheduler scheduler;
    Core::Deps deps;
    deps.overlays = &m_overlays;
    deps.scheduler = &scheduler;
    Core c(deps);
    ASSERT_NE(c.mainWindow(), nullptr);
    auto *viewer = c.mainWindow()->viewer()->findChild<ImageViewerV2 *>();
    ASSERT_NE(viewer, nullptr);
    QSignalSpy frames(viewer, &ImageViewerV2::frameChanged);
    QSignalSpy finished(viewer, &ImageViewerV2::playbackFinished);
    QSignalSpy forwarded(c.mainWindow(), &MW::playbackFinished);
    // Hold the actual terminal frame so its pixels and navigation state can be
    // inspected before allowing the viewer's own timer to report completion.
    QObject::connect(viewer, &ImageViewerV2::frameChanged, viewer, [viewer](int index) {
        if(index == 1)
            viewer->stopAnimation();
    });
    ASSERT_TRUE(c.loadPath(animationPath));
    ASSERT_TRUE(waitSettled(c));
    ASSERT_TRUE(viewer->hasAnimation());
    const auto image = c.directoryModel()->cachedImage(animationPath);
    ASSERT_NE(image, nullptr);
    const auto animation = animationSourceOf(image.get());
    ASSERT_TRUE(animation);
    ASSERT_EQ(animation->frameCount, 2);
    ASSERT_NE(animation->firstFrame, nullptr);
    EXPECT_EQ(animation->firstFrame->pixelColor(0, 0), QColor(Qt::red));

    c.startSlideshow();
    ASSERT_TRUE(c.viewState().slideshow);
    EXPECT_FALSE(c.slideshowTickArmed());
    EXPECT_EQ(scheduler.fireAll(), 0);
    EXPECT_EQ(c.currentFilePath(), animationPath);
    ASSERT_TRUE(QTest::qWaitFor(
        [&] {
            return frames.count() == 2;
        },
        10000));
    EXPECT_EQ(frames.at(0).at(0).toInt(), 0);
    EXPECT_EQ(frames.at(1).at(0).toInt(), 1);
    EXPECT_EQ(displayedColor(*viewer), QColor(Qt::blue));
    EXPECT_EQ(image->getImage(), animation->firstFrame);
    EXPECT_EQ(image->getImage()->pixelColor(0, 0), QColor(Qt::red));
    EXPECT_EQ(finished.count(), 0);
    EXPECT_EQ(forwarded.count(), 0);
    EXPECT_EQ(c.currentFilePath(), animationPath);
    EXPECT_FALSE(c.slideshowTickArmed());

    // This signal originates in ImageViewerV2 and crosses ViewerWidget, MW and
    // Core's connection to NavigationController before the next file is loaded.
    viewer->startAnimation();
    ASSERT_TRUE(QTest::qWaitFor(
        [&] {
            return forwarded.count() == 1;
        },
        10000));
    EXPECT_EQ(finished.count(), 1);
    EXPECT_EQ(c.currentFilePath(), nextPath);
    ASSERT_TRUE(waitSettled(c));
    EXPECT_FALSE(viewer->hasAnimation());
    EXPECT_TRUE(c.slideshowTickArmed());

    c.stopSlideshow();
    EXPECT_FALSE(c.slideshowTickArmed());
    ASSERT_TRUE(QMetaObject::invokeMethod(viewer, "onAnimationTimer", Qt::DirectConnection));
    EXPECT_EQ(finished.count(), 1);
    EXPECT_EQ(forwarded.count(), 1);
    EXPECT_EQ(c.currentFilePath(), nextPath);
    EXPECT_FALSE(c.slideshowTickArmed());
}

TEST_F(TestSlideshow, singleFrameAnimationKeepsTheSlideshowIntervalAfterViewerCompletion) {
    const QString dir = uniqueDir("single_frame_show");
    const QString animationPath = dir + "/01.gif";
    const QString nextPath = dir + "/02.png";
    QFile file(animationPath);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray bytes = singleFrameGif();
    ASSERT_EQ(file.write(bytes), bytes.size());
    file.close();
    ASSERT_TRUE(makeImageFile(nextPath, QSize(8, 8)));
    constexpr int intervalMs = 1500;
    settings->setSlideshowInterval(intervalMs);

    ManualScheduler scheduler;
    Core::Deps deps;
    deps.overlays = &m_overlays;
    deps.scheduler = &scheduler;
    Core c(deps);
    ASSERT_NE(c.mainWindow(), nullptr);
    auto *viewer = c.mainWindow()->viewer()->findChild<ImageViewerV2 *>();
    ASSERT_NE(viewer, nullptr);
    QSignalSpy finished(viewer, &ImageViewerV2::playbackFinished);
    QSignalSpy forwarded(c.mainWindow(), &MW::playbackFinished);
    ASSERT_TRUE(c.loadPath(animationPath));
    ASSERT_TRUE(waitSettled(c));
    const auto image = c.directoryModel()->cachedImage(animationPath);
    ASSERT_NE(image, nullptr);
    const auto animation = animationSourceOf(image.get());
    ASSERT_TRUE(animation);
    ASSERT_EQ(animation->frameCount, 1);
    EXPECT_LT(animation->firstDelayMs, intervalMs);

    c.startSlideshow();
    ASSERT_TRUE(c.viewState().slideshow);
    ASSERT_TRUE(c.slideshowTickArmed());
    ASSERT_EQ(scheduler.pending().size(), 1u);
    EXPECT_EQ(scheduler.pending().front().ms, intervalMs);
    const quint64 tick = scheduler.pending().front().id;
    ASSERT_TRUE(QTest::qWaitFor(
        [&] {
            return forwarded.count() == 1;
        },
        10000));
    EXPECT_EQ(finished.count(), 1);
    EXPECT_EQ(c.currentFilePath(), animationPath);
    EXPECT_EQ(displayedColor(*viewer), QColor(Qt::red));
    EXPECT_TRUE(c.viewState().slideshow);
    ASSERT_TRUE(c.slideshowTickArmed());
    ASSERT_EQ(scheduler.pending().size(), 1u);
    EXPECT_EQ(scheduler.pending().front().id, tick);
    EXPECT_EQ(scheduler.pending().front().ms, intervalMs);

    ASSERT_TRUE(QMetaObject::invokeMethod(viewer, "onAnimationTimer", Qt::DirectConnection));
    EXPECT_EQ(finished.count(), 1);
    EXPECT_EQ(forwarded.count(), 1);
    EXPECT_EQ(c.currentFilePath(), animationPath);
    ASSERT_TRUE(scheduler.fireNext());
    EXPECT_EQ(c.currentFilePath(), nextPath);
    ASSERT_TRUE(waitSettled(c));
    EXPECT_FALSE(viewer->hasAnimation());
    EXPECT_TRUE(c.slideshowTickArmed());
    c.stopSlideshow();
    EXPECT_TRUE(scheduler.pending().empty());
}

// Each tick is single-shot. A pending panel must neither consume the last
// tick forever nor prevent the user from stopping the running show.
TEST_F(TestSlideshow, pendingInputDefersOneTickAndStillAllowsStop) {
    const auto images = slideshowFiles("pending-input");
    ManualScheduler scheduler;
    auto deps = headlessDeps();
    deps.scheduler = &scheduler;
    Core c(deps);
    ASSERT_TRUE(c.loadPath(images.first()));
    ASSERT_TRUE(waitSettled(c));
    c.startSlideshow();
    m_overlays.setPendingSurfaces(true);
    const int before = m_overlays.messageCalls;
    ASSERT_TRUE(scheduler.fireNext());
    EXPECT_EQ(c.currentFilePath(), images.first());
    EXPECT_EQ(m_overlays.messageCalls, before);
    ASSERT_EQ(scheduler.pending().size(), 1u);
    m_overlays.setPendingSurfaces(false);
    ASSERT_TRUE(scheduler.fireNext());
    ASSERT_TRUE(waitSettled(c));
    EXPECT_EQ(c.currentFilePath(), images.at(1));
    m_overlays.setPendingSurfaces(true);
    ASSERT_TRUE(actionManager->invokeAction("toggleSlideshow"));
    EXPECT_FALSE(c.viewState().slideshow);
    EXPECT_TRUE(scheduler.pending().empty());
    EXPECT_FALSE(actionManager->invokeAction("toggleSlideshow"));
}

TEST_F(TestSlideshow, animationDecodeFailureAdvancesTheSlideshowExactlyOnce) {
    const QString dir = uniqueDir("failed_animation_show");
    const QString animationPath = dir + "/01.gif";
    const QString nextPath = dir + "/02.png";
    const QString laterPath = dir + "/03.png";
    QFile file(animationPath);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    const QByteArray bytes = twoFrameGif();
    ASSERT_EQ(file.write(bytes), bytes.size());
    file.close();
    ASSERT_TRUE(makeImageFile(nextPath, QSize(8, 8)));
    ASSERT_TRUE(makeImageFile(laterPath, QSize(8, 8)));

    WorkerPool pool(1);
    ManualScheduler scheduler;
    Core::Deps deps;
    deps.pool = &pool;
    deps.overlays = &m_overlays;
    deps.scheduler = &scheduler;
    Core c(deps);
    ASSERT_NE(c.mainWindow(), nullptr);
    auto *viewer = c.mainWindow()->viewer()->findChild<ImageViewerV2 *>();
    ASSERT_NE(viewer, nullptr);
    ASSERT_TRUE(c.loadPath(animationPath));
    ASSERT_TRUE(waitSettled(c));
    const auto image = c.directoryModel()->cachedImage(animationPath);
    ASSERT_NE(image, nullptr);
    const auto animation = animationSourceOf(image.get());
    ASSERT_TRUE(animation);
    ASSERT_EQ(animation->frameCount, 2);
    c.startSlideshow();
    ASSERT_TRUE(c.viewState().slideshow);
    EXPECT_FALSE(c.slideshowTickArmed());

    // Preserve the valid first-frame value while forcing a deterministic error
    // in the worker's next decode. No codec-dependent corrupt-GIF tolerance is
    // involved, and completion still has to cross the entire real GUI chain.
    auto source = std::make_shared<AnimationSource>(*animation);
    source->bytes = QByteArray("invalid captured animation");
    auto session = std::make_shared<AnimationSession>(pool, source);
    QSignalSpy finished(viewer, &ImageViewerV2::playbackFinished);
    QSignalSpy forwarded(c.mainWindow(), &MW::playbackFinished);
    c.mainWindow()->showAnimation(session);
    EXPECT_EQ(displayedColor(*viewer), QColor(Qt::red));
    ASSERT_TRUE(QTest::qWaitFor(
        [&] {
            return !session->error().isEmpty();
        },
        10000));
    ASSERT_TRUE(QTest::qWaitFor(
        [&] {
            return forwarded.count() == 1;
        },
        10000));
    EXPECT_EQ(finished.count(), 1);
    EXPECT_EQ(c.currentFilePath(), nextPath);
    ASSERT_TRUE(waitSettled(c));
    EXPECT_FALSE(viewer->hasAnimation());
    EXPECT_TRUE(c.slideshowTickArmed());
    ASSERT_EQ(scheduler.pending().size(), 1u);
    const quint64 tick = scheduler.pending().front().id;

    ASSERT_TRUE(QMetaObject::invokeMethod(viewer, "onAnimationTimer", Qt::DirectConnection));
    coretest::drainEvents();
    EXPECT_EQ(finished.count(), 1);
    EXPECT_EQ(forwarded.count(), 1);
    EXPECT_EQ(c.currentFilePath(), nextPath);
    ASSERT_EQ(scheduler.pending().size(), 1u);
    EXPECT_EQ(scheduler.pending().front().id, tick);
    EXPECT_FALSE(session->seek(0));
    c.stopSlideshow();
    EXPECT_TRUE(scheduler.pending().empty());
}

TEST_F(TestSlideshow, slideshowAdvanceIsSequentialAndArmsTheTimer) {
    const QStringList files = slideshowFiles("show2");
    EXPECT_TRUE(core().loadPath(files.at(0)));
    EXPECT_TRUE(waitSettled(core()));

    core().startSlideshow();
    // startSlideshow arms the timer itself, through startSlideshowTimer,
    // for a static image — measured, this assertion's first draft claimed
    // the opposite and failed
    EXPECT_TRUE(core().slideshowTickArmed());

    core().nextImageSlideshow();
    EXPECT_EQ(core().currentFilePath(), files.at(1));
    EXPECT_TRUE(core().slideshowTickArmed()) << "a static image under slideshow must keep the timer armed";

    core().nextImageSlideshow();
    EXPECT_EQ(core().currentFilePath(), files.at(2));
}

TEST_F(TestSlideshow, nonLoopingSlideshowStopsAtTheEndOfTheListing) {
    const QStringList files = slideshowFiles("show3");
    EXPECT_TRUE(core().loadPath(files.at(0)));
    EXPECT_TRUE(waitSettled(core()));
    EXPECT_TRUE(!core().slideshowLoops());

    core().jumpToLast();
    EXPECT_EQ(core().currentFilePath(), files.at(3));
    // jumpToLast stops the show, so the state below is a fresh arm
    EXPECT_TRUE(!core().viewState().slideshow);

    core().jumpToFirst();
    EXPECT_EQ(core().currentFilePath(), files.at(0));

    core().startSlideshow();
    core().jumpToLast();
    core().startSlideshow();
    EXPECT_TRUE(core().viewState().slideshow);
    const QString atEnd = core().currentFilePath();

    core().nextImageSlideshow();
    EXPECT_EQ(core().currentFilePath(), atEnd);
    EXPECT_TRUE(!core().viewState().slideshow)
        << "a non-looping slideshow must stop itself at the end of the directory";
    EXPECT_TRUE(!core().slideshowTickArmed());
}

TEST_F(TestSlideshow, shuffleKeepsTheSlideshowCyclingPastTheEnd) {
    const QStringList files = slideshowFiles("show4");
    EXPECT_TRUE(core().loadPath(files.at(0)));
    EXPECT_TRUE(waitSettled(core()));
    EXPECT_TRUE(!core().viewState().shuffle);

    core().toggleShuffle();
    EXPECT_TRUE(core().viewState().shuffle); // this is what syncRandomizer sized for

    core().startSlideshow();
    core().jumpToLast();
    core().startSlideshow();
    EXPECT_TRUE(core().viewState().slideshow);

    // the sequential branch would have stopped here (pinned above with the
    // same setup); the randomizer branch starts a new cycle instead
    core().nextImageSlideshow();
    EXPECT_TRUE(core().viewState().slideshow) << "shuffle mode stopped at the end of the listing";
    EXPECT_TRUE(files.contains(core().currentFilePath()));
}

// The slideshow and editing are mutually exclusive states. startSlideshow
// already refuses to start over an uncommitted edit (allowNavigation's
// state leg); this is the closing half — a running clock refuses the edit,
// because the next tick's unloadExcept would discard it. The refusal
// speaks: the clock's owner is the party that would destroy the work.
TEST_F(TestSlideshow, editingIsRefusedWhileTheSlideshowRuns) {
    const QStringList files = slideshowFiles("show6");
    ASSERT_TRUE(core().loadPath(files.at(0)));
    ASSERT_TRUE(waitSettled(core()));
    auto img = core().directoryModel()->cachedImage(core().currentFilePath());
    ASSERT_TRUE(img); // every observation below dereferences the image
    EXPECT_TRUE(!img->isEdited());

    settings->setSlideshowInterval(60000);
    core().startSlideshow();
    ASSERT_TRUE(core().viewState().slideshow);
    const int messagesBefore = m_overlays.messageCalls;

    // Surface callbacks can reach the controller without an action.
    core().editing().flipH();
    EXPECT_TRUE(!img->isEdited()) << "the edit landed while the slideshow was running";
    EXPECT_FALSE(core().directoryModel()->documents().editPending(core().currentFilePath()))
        << "the refused edit was queued on the pool anyway";
    EXPECT_FALSE(core().directoryModel()->documents().hasEdit(core().currentFilePath()));
    EXPECT_EQ(m_overlays.messageCalls, messagesBefore + 1);
    EXPECT_EQ(m_overlays.lastMessage, QStringLiteral("Stop the slideshow before editing."));
    EXPECT_TRUE(core().viewState().slideshow);        // the clock is untouched
    EXPECT_EQ(core().currentFilePath(), files.at(0)); // and nothing moved

    // The registry pins all six edit requirements. One verb here checks
    // Core's guard and refusal delivery through both registered entries.
    QSignalSpy refused(actionManager, &ActionManager::documentEditRefused);
    EXPECT_FALSE(actionManager->invokeAction(QStringLiteral("flipH")));
    EXPECT_EQ(refused.count(), 1);
    EXPECT_EQ(m_overlays.messageCalls, messagesBefore + 2);
    EXPECT_EQ(m_overlays.lastMessage, QStringLiteral("Stop the slideshow before editing."));
    actionManager->action(QStringLiteral("flipH"))->trigger();
    EXPECT_EQ(refused.count(), 2);
    EXPECT_EQ(m_overlays.messageCalls, messagesBefore + 3);
    EXPECT_EQ(m_overlays.lastMessage, QStringLiteral("Stop the slideshow before editing."));
    EXPECT_FALSE(core().directoryModel()->documents().editPending(files.at(0)));
    EXPECT_FALSE(core().directoryModel()->documents().hasEdit(files.at(0)));
    EXPECT_TRUE(core().viewState().slideshow);
    EXPECT_EQ(core().currentFilePath(), files.at(0));

    // stopping the slideshow is the whole resolution — nothing else
    core().stopSlideshow();
    ASSERT_TRUE(actionManager->invokeAction(QStringLiteral("flipH")));
    ASSERT_TRY_TRUE_TIMEOUT(core().directoryModel()->documents().hasEdit(files.at(0)) && core().isSettled(), 10000);
    EXPECT_EQ(refused.count(), 2);
    // Re-read: an edit is a draft the model holds against the path, and
    // cachedImage() returns it. The pointer captured at the top is the
    // ORIGINAL, which an edit does not mutate in place.
    const auto afterEdit = core().directoryModel()->cachedImage(core().currentFilePath());
    ASSERT_TRUE(afterEdit);
    EXPECT_TRUE(afterEdit->isEdited()) << "the edit stayed refused after the clock stopped";
}

// A file that is listed but does not decode (right extension, junk bytes) is
// a slideshow stop like any other. The tick's load fails, and the timer arm
// used to inspect its type through a full-image lookup: that could synchronously
// decode the same broken file again, return no image, and dereference it. The
// show must survive the file and keep its clock, so the next tick moves past it.
TEST_F(TestSlideshow, anUndecodableFileDoesNotStopTheSlideshow) {
    const QStringList files = slideshowFiles("show7");
    {
        QFile broken(files.at(1));
        ASSERT_TRUE(broken.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(broken.write("this is not a png"), 0);
    }
    EXPECT_TRUE(core().loadPath(files.at(0)));
    EXPECT_TRUE(waitSettled(core()));
    core().startSlideshow();
    ASSERT_TRUE(core().slideshowTickArmed());

    const int decodesBefore = UiDecodePermit::unpermittedDecodes();
    core().nextImageSlideshow();
    EXPECT_EQ(core().currentFilePath(), files.at(1));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), decodesBefore) << "arming the clock decoded the broken file again";
    EXPECT_TRUE(core().viewState().slideshow);
    EXPECT_TRUE(core().slideshowTickArmed()) << "the broken file stopped the clock";

    core().nextImageSlideshow();
    EXPECT_EQ(core().currentFilePath(), files.at(2)) << "the show did not move past the broken file";
}
