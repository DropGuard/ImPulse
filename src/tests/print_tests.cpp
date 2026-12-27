#include "gtest_qt.h"
#include <functional>
#include <memory>
#include <utility>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QPointer>
#include <QScreen>
#include <QThread>
#include <QTimer>

#include "core.h"
#include "core_test_helpers.h"
#include "pool_hold.h"
#include "testhelpers.h"

import impulse.images;
import impulse.selection;

class TestPrint : public ::testing::Test {
  protected:
    struct ShownPrint {
        std::shared_ptr<const QImage> pixels;
        QString outputPath;
        QThread *thread = nullptr;
    };

    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;
    FreshSettings m_freshSettings;
    EngineBridge m_bridge;
    coretest::FakeInteractions m_ui;
    coretest::FakeOverlayHost m_overlays;
    coretest::RecordingView m_view;
    QString m_dir;
    QList<ShownPrint> m_shown;
    std::function<void()> m_onShow;

    void SetUp() override {
        m_dir = QDir(m_home.path()).filePath("print");
        ASSERT_TRUE(QDir().mkpath(m_dir));
        settings->setUsePreloader(false);
    }

    Core::Deps headlessDeps(WorkerPool &pool) {
        Core::Deps deps;
        deps.headless = true;
        deps.pool = &pool;
        deps.bridge = &m_bridge;
        deps.ui = &m_ui;
        deps.overlays = &m_overlays;
        deps.view = &m_view;
        deps.showPrint = [this](std::shared_ptr<const QImage> pixels, const QString &outputPath) {
            m_shown.append({std::move(pixels), outputPath, QThread::currentThread()});
            if(m_onShow)
                m_onShow();
        };
        return deps;
    }

    static bool requestPrint(Core &core) {
        return QMetaObject::invokeMethod(&core, "print", Qt::DirectConnection);
    }

    static bool openImage(Core &core, const QString &path) {
        return core.loadPath(path) && QTest::qWaitFor(
                                          [&] {
                                              return core.currentFilePath() == path && core.isSettled();
                                          },
                                          10000);
    }

    static bool openFullImage(Core &core, const QString &path) {
        const auto model = core.directoryModel();
        const QString directory = QFileInfo(path).absolutePath();
        if(model->listing().directoryPath() != directory && !model->setDirectory(directory))
            return false;
        if(!QTest::qWaitFor(
               [&] {
                   return model->listing().containsFile(path) && model->listing().isSettled();
               },
               10000))
            return false;
        // asyncHint=false is the explicit full-quality async reload, not a
        // synchronous Loader entry. The cache must land before navigation.
        model->load(path, false);
        return QTest::qWaitFor(
                   [&] {
                       return model->cachedImage(path) && !model->loaderBusy();
                   },
                   10000) &&
               openImage(core, path);
    }
};

TEST_F(TestPrint, originalTargetAndPdfPathSurviveNavigationAndReentrantPrintsCollapse) {
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString a = QDir(m_dir).filePath("a.original.png");
    const QString b = QDir(m_dir).filePath("b.png");
    ASSERT_TRUE(makeImageFile(a, QSize(64, 32), "PNG", Qt::red));
    ASSERT_TRUE(makeImageFile(b, QSize(16, 8), "PNG", Qt::blue));
    ASSERT_TRUE(openFullImage(core, b));
    ASSERT_TRUE(openFullImage(core, a));
    const auto model = core.directoryModel();

    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    model->unload(a);
    ASSERT_TRUE(core.isSettled());
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    bool zeroTimerRan = false;
    QTimer::singleShot(0, &core, [&] {
        zeroTimerRan = true;
    });
    ASSERT_TRUE(requestPrint(core));
    ASSERT_TRUE(requestPrint(core));
    QCoreApplication::processEvents();
    EXPECT_TRUE(zeroTimerRan) << "print blocked the UI while its worker was held";
    EXPECT_TRUE(m_shown.isEmpty());
    EXPECT_TRUE(model->documents().pixelsBusy());
    EXPECT_FALSE(model->loaderBusy());
    EXPECT_FALSE(core.isSettled()) << "pixel requests were omitted from Core's settled predicate";
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);

    // Same-directory navigation must not redirect the pending print to B.
    ASSERT_TRUE(core.loadPath(b));
    ASSERT_EQ(core.currentFilePath(), b);
    ASSERT_TRUE(requestPrint(core));
    bool reentered = false;
    m_onShow = [&] {
        if(m_shown.size() == 1) {
            EXPECT_EQ(core.currentFilePath(), b);
            reentered = requestPrint(core);
        }
    };
    hold.release();
    pool.waitForAll();
    EXPECT_TRUE(m_shown.isEmpty());
    EXPECT_TRUE(model->documents().pixelsBusy());
    EXPECT_FALSE(core.isSettled()) << "an idle worker is not a delivered UI result";
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_shown.size() == 1, 10000);
    EXPECT_TRUE(reentered);
    ASSERT_TRUE(m_shown.constFirst().pixels);
    EXPECT_EQ(m_shown.constFirst().pixels->size(), QSize(64, 32));
    EXPECT_EQ(m_shown.constFirst().pixels->pixelColor(0, 0), QColor(Qt::red));
    EXPECT_EQ(m_shown.constFirst().outputPath, QDir(m_dir).filePath("a.pdf"));
    EXPECT_EQ(m_shown.constFirst().thread, QCoreApplication::instance()->thread());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
    EXPECT_EQ(m_overlays.errorCalls, 0);

    // Completing the modal/display call releases busy; a subsequent command
    // is a new print, this time of B rather than the captured A.
    m_onShow = {};
    ASSERT_TRUE(requestPrint(core));
    EXPECT_EQ(m_shown.size(), 1);
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_shown.size() == 2, 10000);
    EXPECT_EQ(m_shown.constLast().pixels->pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(m_shown.constLast().outputPath, QDir(m_dir).filePath("b.pdf"));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestPrint, printingAFolderDoesNotBlockPrintingTheNextImage) {
    const QString folder = QDir(m_dir).filePath("subfolder");
    const QString file = QDir(m_dir).filePath("image.png");
    ASSERT_TRUE(QDir().mkpath(folder));
    ASSERT_TRUE(makeImageFile(file, QSize(16, 8), "PNG", Qt::green));
    WorkerPool pool(1);
    FolderGridView grid;
    Core core(headlessDeps(pool));
    core.folderPresenter().setView(&grid);
    ASSERT_TRUE(openImage(core, file));
    core.enableFolderView();
    core.folderPresenter().setShowDirs(true);
    core.folderPresenter().selectAndFocus(folder);
    ASSERT_EQ(Selection::path(core.selection()), folder);
    ASSERT_TRUE(requestPrint(core));
    EXPECT_TRUE(m_shown.isEmpty());

    core.folderPresenter().selectAndFocus(file);
    ASSERT_EQ(Selection::path(core.selection()), file);
    ASSERT_TRUE(requestPrint(core));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_EQ(m_shown.size(), 1);
    EXPECT_EQ(m_shown.constFirst().pixels->pixelColor(0, 0), QColor(Qt::green));
    EXPECT_EQ(m_shown.constFirst().outputPath, QDir(m_dir).filePath("image.pdf"));
    EXPECT_EQ(m_overlays.errorCalls, 0);
}

TEST_F(TestPrint, tierOneJpegCacheIsNeverPrintedAsFullQuality) {
    const auto *screen = QGuiApplication::primaryScreen();
    ASSERT_NE(screen, nullptr);
    const QSize screenPixels = screen->size() * screen->devicePixelRatio();
    const QSize fullSize = screenPixels * 2;
    const QString file = QDir(m_dir).filePath("large.jpg");
    ASSERT_TRUE(makeImageFile(file, fullSize, "JPG", Qt::red));
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const auto model = core.directoryModel();
    ASSERT_TRUE(model->setDirectory(m_dir));
    ASSERT_TRY_TRUE_TIMEOUT(model->listing().containsFile(file) && model->listing().isSettled(), 10000);
    model->load(file, true);              // tier-1, without an on-screen selection yet
    pool.waitForOwner(PoolOwner::Loader); // leave its UI delivery queued
    ASSERT_FALSE(model->cachedImage(file));

    // Occupy the worker before delivering tier-1. Navigation may subsequently
    // queue a full upgrade, but neither that nor print can run behind the hold.
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    ASSERT_TRY_TRUE_TIMEOUT(model->cachedImage(file), 10000);
    ASSERT_TRUE(model->cachedImage(file)->isScaledResult());
    ASSERT_NE(model->cachedImage(file)->size(), fullSize);
    ASSERT_EQ(model->cachedImage(file)->size(), screenPixels);
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_EQ(core.currentFilePath(), file);
    ASSERT_TRUE(model->cachedImage(file)->isScaledResult());
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    bool zeroTimerRan = false;
    QTimer::singleShot(0, &core, [&] {
        zeroTimerRan = true;
    });
    ASSERT_TRUE(requestPrint(core));
    QCoreApplication::processEvents();
    EXPECT_TRUE(zeroTimerRan);
    EXPECT_TRUE(m_shown.isEmpty()) << "print used the cached screen-sized preview as full pixels";
    EXPECT_TRUE(model->documents().pixelsBusy());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
    hold.release();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_shown.size() == 1, 10000);
    ASSERT_TRUE(m_shown.constFirst().pixels);
    EXPECT_EQ(m_shown.constFirst().pixels->size(), fullSize);
    EXPECT_EQ(m_shown.constFirst().thread, QCoreApplication::instance()->thread());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
    EXPECT_EQ(m_overlays.errorCalls, 0) << qPrintable(m_overlays.lastError);
}

TEST_F(TestPrint, printWaitsForEarlierEditAndSaveAndUsesTheirFullPixels) {
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString file = coretest::writeRectImage(QDir(m_dir).filePath("split.png"));
    ASSERT_TRUE(openFullImage(core, file));
    const auto model = core.directoryModel();
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    {
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        core.editing().flipH();
        ASSERT_TRUE(model->documents().editPending(file));
        ASSERT_TRUE(requestPrint(core));
        QCoreApplication::processEvents();
        EXPECT_TRUE(m_shown.isEmpty());
        EXPECT_FALSE(core.isSettled());
        hold.release();
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_shown.size() == 1 && model->documents().hasEdit(file), 10000);
    }
    ASSERT_TRUE(m_shown.constFirst().pixels);
    EXPECT_EQ(m_shown.constFirst().pixels->size(), QSize(16, 8));
    EXPECT_EQ(m_shown.constFirst().pixels->pixelColor(0, 0), QColor(Qt::blue));
    {
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        core.editing().saveCurrentFile();
        ASSERT_TRUE(model->documents().savePending(file));
        ASSERT_TRUE(requestPrint(core));
        QCoreApplication::processEvents();
        EXPECT_EQ(m_shown.size(), 1);
        hold.release();
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_shown.size() == 2 && !model->documents().hasEdit(file), 10000);
    }
    ASSERT_TRUE(m_shown.constLast().pixels);
    EXPECT_EQ(m_shown.constLast().pixels->size(), QSize(16, 8));
    EXPECT_EQ(m_shown.constLast().pixels->pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(QImage(file).pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(m_shown.constLast().thread, QCoreApplication::instance()->thread());
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
    EXPECT_EQ(m_overlays.errorCalls, 0) << qPrintable(m_overlays.lastError);
}

TEST_F(TestPrint, failedPrintReportsOnceAndReleasesBusyForRetry) {
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString file = writeTestFile(QDir(m_dir).filePath("broken.png"), "not an image");
    ASSERT_TRUE(openImage(core, file));
    const int errorBaseline = m_overlays.errorCalls;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();
    {
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        core.directoryModel()->unload(file);
        ASSERT_TRUE(requestPrint(core));
        ASSERT_TRUE(requestPrint(core));
        hold.release();
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_overlays.errorCalls == errorBaseline + 1, 10000);
    }
    EXPECT_TRUE(m_shown.isEmpty());
    EXPECT_EQ(m_overlays.lastError, QStringLiteral("Could not open image"));
    ASSERT_TRUE(makeImageFile(file, QSize(16, 8)));
    // The retry captures the repaired disk even if its mirror notice lands later.
    core.directoryModel()->unload(file);
    ASSERT_TRUE(requestPrint(core));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_shown.size() == 1, 10000);
    EXPECT_EQ(m_overlays.errorCalls, errorBaseline + 1);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}

TEST_F(TestPrint, animationsAndVideosAreRejectedWithoutShowingPrint) {
    settings->setVideoPlayback(true);
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString animation =
        writeTestFile(QDir(m_dir).filePath("anim.gif"),
                      QByteArray::fromBase64("R0lGODlhAgACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACw"
                                             "AAAAAAgACAAAIBgABCAQQEAAh+QQBCgABACwAAAAAAgACAIEAAP8AAAAAAAAAAAAIBgABCAQ"
                                             "QEAA7"));
    const QString video = writeTestFile(QDir(m_dir).filePath("clip.mp4"), "video classified by suffix");
    for(const auto &file : {animation, video}) {
        SCOPED_TRACE(file.toStdString());
        ASSERT_TRUE(openImage(core, file));
        const int errors = m_overlays.errorCalls;
        const int uiDecodes = UiDecodePermit::unpermittedDecodes();
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        ASSERT_TRUE(requestPrint(core));
        QCoreApplication::processEvents();
        EXPECT_TRUE(m_shown.isEmpty());
        hold.release();
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_overlays.errorCalls == errors + 1, 10000);
        EXPECT_TRUE(m_shown.isEmpty());
        EXPECT_EQ(m_overlays.lastError, QStringLiteral("Can only print static images"));
        EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
    }
}

TEST_F(TestPrint, directoryChangeCancelsSilentlyAndReleasesBusyForAnotherPrint) {
    WorkerPool pool(1);
    Core core(headlessDeps(pool));
    const QString original = QDir(m_dir).filePath("original.png");
    const QString otherDir = QDir(m_dir).filePath("other");
    ASSERT_TRUE(QDir().mkpath(otherDir));
    const QString other = QDir(otherDir).filePath("other.png");
    ASSERT_TRUE(makeImageFile(original, QSize(16, 8), "PNG", Qt::red));
    ASSERT_TRUE(makeImageFile(other, QSize(16, 8), "PNG", Qt::blue));
    ASSERT_TRUE(openFullImage(core, original));
    const int errorBaseline = m_overlays.errorCalls;
    {
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        core.directoryModel()->unload(original);
        ASSERT_TRUE(requestPrint(core));
        ASSERT_TRUE(core.loadPath(other));
        hold.release();
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && core.currentFilePath() == other, 10000);
    }
    EXPECT_TRUE(m_shown.isEmpty());
    EXPECT_EQ(m_overlays.errorCalls, errorBaseline);
    ASSERT_TRUE(requestPrint(core));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_shown.size() == 1, 10000);
    EXPECT_EQ(m_shown.constFirst().pixels->pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(m_shown.constFirst().outputPath, QDir(otherDir).filePath("other.pdf"));
}

TEST_F(TestPrint, closingOrDestroyingCoreSuppressesPendingPrintDelivery) {
    const QString file = QDir(m_dir).filePath("image.png");
    ASSERT_TRUE(makeImageFile(file, QSize(16, 8)));
    for(const bool destroy : {false, true}) {
        SCOPED_TRACE(destroy ? "destroy Core" : "close headless Core");
        WorkerPool pool(1);
        auto core = std::make_unique<Core>(headlessDeps(pool));
        ASSERT_TRUE(openFullImage(*core, file));
        // Retain the model so its posted result can arrive after Core dies;
        // cancelling only from DirectoryModel's destructor cannot pass this.
        const auto model = core->directoryModel();
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        model->unload(file);
        const int errorBaseline = m_overlays.errorCalls;
        ASSERT_TRUE(requestPrint(*core));
        ASSERT_TRUE(model->documents().pixelsBusy());
        // Finish the worker without pumping UI. A hold across Core teardown
        // would deadlock Thumbnailer's destructor on the pool's only worker.
        hold.release();
        pool.waitForOwner(PoolOwner::FullPixels);
        ASSERT_TRUE(model->documents().pixelsBusy()) << "the queued UI result must still be pending";
        ASSERT_TRUE(m_shown.isEmpty());
        if(destroy) {
            core.reset();
        } else {
            ASSERT_TRUE(QMetaObject::invokeMethod(core.get(), "close", Qt::DirectConnection));
            ASSERT_TRUE(requestPrint(*core)); // closing is terminal even headless
        }
        EXPECT_TRUE(model->documents().pixelsBusy());
        ASSERT_TRY_TRUE_TIMEOUT(!model->documents().pixelsBusy(), 10000);
        EXPECT_TRUE(m_shown.isEmpty());
        EXPECT_EQ(m_overlays.errorCalls, errorBaseline);
    }
}

TEST_F(TestPrint, showPrintCanSynchronouslyDestroyCoreAndRetirePixelRequest) {
    WorkerPool pool(1);
    std::unique_ptr<Core> core;
    bool callbackReturned = false;
    auto callableState = std::make_shared<int>(0);
    const std::weak_ptr<int> callableLifetime(callableState);
    auto deps = headlessDeps(pool);
    deps.showPrint = [this, &core, &callbackReturned, keepAlive = std::move(callableState)](
                         std::shared_ptr<const QImage> pixels, const QString &outputPath) {
        // Preserve everything used after reset on this stack or in the fixture:
        // destroying Core must not invalidate the callable currently executing.
        auto *const fixture = this;
        auto *const returned = &callbackReturned;
        const std::weak_ptr<int> activeCallable(keepAlive);
        const auto activeModel = core->directoryModel();
        fixture->m_shown.append({std::move(pixels), outputPath, QThread::currentThread()});
        EXPECT_TRUE(activeModel->documents().pixelsBusy());
        core.reset();
        EXPECT_FALSE(activeCallable.expired()) << "Core destroyed the display callable still executing";
        EXPECT_TRUE(activeModel->documents().pixelsBusy())
            << "the pixel flight retired before its display callback returned";
        *returned = true;
    };
    core = std::make_unique<Core>(deps);
    // Only Core owns the callable now; an extra Deps copy must not keep the
    // capture alive and hide a missing copy at the production invocation site.
    deps.showPrint = {};
    const QString file = QDir(m_dir).filePath("destroy-in-display.png");
    ASSERT_TRUE(makeImageFile(file, QSize(16, 8), "PNG", Qt::blue));
    ASSERT_TRUE(openFullImage(*core, file));
    const auto model = core->directoryModel();
    const QPointer<Core> coreGuard(core.get());
    const int errorBaseline = m_overlays.errorCalls;
    const int uiDecodes = UiDecodePermit::unpermittedDecodes();

    // The cached full image still delivers through the UI queue. No pool hold
    // spans Core's destructor; this test targets destruction inside display.
    ASSERT_TRUE(requestPrint(*core));
    EXPECT_TRUE(core);
    EXPECT_FALSE(callbackReturned);
    EXPECT_TRUE(model->documents().pixelsBusy());
    ASSERT_TRY_TRUE_TIMEOUT(callbackReturned && !model->documents().pixelsBusy(), 10000);
    EXPECT_FALSE(core);
    EXPECT_TRUE(coreGuard.isNull());
    EXPECT_TRUE(callableLifetime.expired()) << "the active callable outlived its completed invocation";
    ASSERT_EQ(m_shown.size(), 1);
    ASSERT_TRUE(m_shown.constFirst().pixels);
    EXPECT_EQ(m_shown.constFirst().pixels->size(), QSize(16, 8));
    EXPECT_EQ(m_shown.constFirst().pixels->pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(m_shown.constFirst().outputPath, QDir(m_dir).filePath("destroy-in-display.pdf"));
    EXPECT_EQ(m_shown.constFirst().thread, QCoreApplication::instance()->thread());
    EXPECT_EQ(m_overlays.errorCalls, errorBaseline);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uiDecodes);
}
