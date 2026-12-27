// What Core delivers, when, and what it retires: the display pipeline (the
// palette image that must reach the view ready to paint), the commands that
// only ask about the image on screen and must decode nothing on the UI
// thread, the listing's convergence with the disk (the rename follow, the
// external rename and modification), the reload/redelivery and settled
// barrier, and the scaling hand-off.
//
// Split out of core_fileops_tests.cpp, where these had drifted back in: that
// file's header began by claiming none of its tests reads an engine listing
// while nine of them waited on mirror convergence, and the reload/settle
// cluster is not a file operation at all. The file operations with their
// scripted dialogs stayed there; everything here watches a delivery arrive
// (or be withdrawn) through Core.
//
// The fixture is the same headless Core over the three fakes as the
// file-operations suite, under its own engine domain tag.

#include "sourcecontainers/imagestatic.h"
#include <QtTest/QSignalSpy>
#include <QtTest/qtestcase.h>
#include "gtest_qt.h"
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QSignalBlocker>
#include <QTimer>

#include <cstdio> // std::rename: the external rename below is what a file
                  // manager does, and QFile::rename is RENAME_NOREPLACE

#include "components/directorymanager/enginebridge.h"
#include "core.h"
#include "core_test_helpers.h"
#include "headless_core_fixture.h"
#include "manual_scheduler.h"
#include "pool_hold.h"
#include "settings.h"
#include "engine_stack_fixture.h"
#include "testhelpers.h"

import impulse.images;

namespace {
class PixelRecordingView : public coretest::RecordingView {
  public:
    QList<QColor> displayedColors;

    void showImage(std::shared_ptr<const QImage> image) override {
        if(image && !image->isNull())
            displayedColors << image->pixelColor(0, 0);
        coretest::RecordingView::showImage(std::move(image));
    }
};

bool writeSolidImage(const QString &path, const QColor &color, const QSize &size = QSize(16, 8)) {
    QImage image(size, QImage::Format_RGB32);
    image.fill(color);
    return image.save(path, "png");
}

bool writeSplitImage(const QString &path) {
    QImage image(8, 4, QImage::Format_RGB32);
    image.fill(Qt::red);
    for(int y = 0; y < image.height(); ++y)
        for(int x = image.width() / 2; x < image.width(); ++x)
            image.setPixelColor(x, y, Qt::blue);
    return image.save(path, "png");
}
} // namespace

class TestCoreDelivery : public ::testing::Test, protected EngineStackFixture, protected HeadlessCore {
  protected:
    TestCoreDelivery() : EngineStackFixture("core-delivery") {
    }

    // The tree the operations run against: one folder of images, addressed the
    // way these tests read it.
    QString m_base, m_alpha;

    static void writeImage(const QString &path) {
        EXPECT_TRUE(makeImageFile(path, QSize(8, 8)));
    }

    QString uniqueDir(const QString &tag) {
        const QString dir =
            QDir(m_home.path()).filePath(tag + QStringLiteral("-%1").arg(QCoreApplication::applicationPid()));
        QDir().mkpath(dir);
        return dir;
    }

    void SetUp() override {
        EXPECT_TRUE(m_home.path() != nullptr);
        m_base = QDir(m_home.path()).filePath("delivery");
        m_alpha = QDir(m_base).filePath("alpha");
        EXPECT_TRUE(QDir().mkpath(m_alpha));
        writeImage(QDir(m_alpha).filePath("a.png"));
    }
};

// QPixmap::fromImage is free only for RGB32 and ARGB32_Premultiplied; every
// other format is converted on the UI thread at show time (measured on a
// 48 MP image: Indexed8 ~56 ms, RGB888 ~51 ms, RGBA64 ~67 ms). The worker
// now prepares a display copy in a free format, and the original pixels stay
// what the file decoded to: Save As of an unedited image re-encodes from
// them, and a palette PNG must not come back out as 32-bit color.
namespace coretest {

// A recording ICoreView whose calls are EXPECTATIONS rather than a tally: a
// test states what the view should be asked to do, and an unmentioned call
// fails the test instead of being silently counted. That is the difference
// between "the repaint did not happen" checked against a number the test had
// to remember to read, and EXPECT_CALL(...).Times(0). RecordingView, the
// tally, is the shared header's answer for the tests that only need the side
// effects; this one is right when the calls are the subject.
class MockCoreView : public ICoreView {
  public:
    MOCK_METHOD(void, showImage, (std::shared_ptr<const QImage>), (override));
    MOCK_METHOD(void, showAnimation, (const std::shared_ptr<AnimationSession> &), (override));
    MOCK_METHOD(void, showVideo, (const QString &), (override));
    MOCK_METHOD(void, closeImage, (), (override));
    MOCK_METHOD(void, repaintView, (), (override));
    MOCK_METHOD(void, setUpdatesEnabled, (bool), (override));
    MOCK_METHOD(void, showWindowDefault, (), (override));
    MOCK_METHOD(void, toggleFullscreenInfoBar, (), (override));
    MOCK_METHOD(void, setLoopPlayback, (bool), (override));
    MOCK_METHOD(void, onSortingChanged, (SortingMode), (override));
    MOCK_METHOD(void, onScalingFinished, (std::unique_ptr<const QImage>), (override));
};

} // namespace coretest

TEST_F(TestCoreDelivery, thePaletteImageReachesTheViewReadyToPaintAndStaysPaletteInTheCache) {
    const QString dir = uniqueDir("palette");
    const QString file = QDir(dir).filePath("pal.png");
    {
        QImage rgb(16, 8, QImage::Format_RGB32);
        rgb.fill(Qt::red);
        const QImage pal = rgb.convertToFormat(QImage::Format_Indexed8);
        ASSERT_EQ(pal.format(), QImage::Format_Indexed8);
        ASSERT_TRUE(pal.save(file, "png"));
    }
    ASSERT_TRUE(core().loadPath(file));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled() && core().currentFilePath() == file, 10000);
    ASSERT_GE(m_view.showImageCalls, 1);
    EXPECT_TRUE(m_view.lastImageFormat == QImage::Format_RGB32 ||
                m_view.lastImageFormat == QImage::Format_ARGB32_Premultiplied)
        << "the view received format " << int(m_view.lastImageFormat) << "; fromImage converts it on the UI thread";
    EXPECT_EQ(m_view.lastImageSize, QSize(16, 8));
    const auto held = core().directoryModel()->cachedImage(file);
    ASSERT_TRUE(held);
    EXPECT_EQ(held->getImage()->format(), QImage::Format_Indexed8) << "the cached original lost its palette";
}

// The commands that only ask about the image on screen decode nothing on the UI
// thread. Each used to request the full image, which could synchronously decode
// an uncached file at full resolution: the info string, a scaling request, a drag
// start (it carries a URL), a script launch (it substitutes the path), and the
// redisplay after a discarded edit (the original arrives from the pool). The
// file is evicted before each so an accidental UI-thread decode is observable.
TEST_F(TestCoreDelivery, commandsAboutTheImageOnScreenDecodeNothingOnTheUiThread) {
    const QString dir = uniqueDir("nosyncops");
    const QString file = QDir(dir).filePath("r.png");
    {
        QImage img(16, 8, QImage::Format_RGB32);
        img.fill(Qt::red);
        ASSERT_TRUE(img.save(file, "png"));
    }
    ASSERT_TRUE(core().loadPath(file));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled() && core().currentFilePath() == file, 10000);
    auto *model = core().directoryModel().get();
    const auto evictAndCount = [&] {
        model->unload(file);
        return UiDecodePermit::unpermittedDecodes();
    };

    int before = evictAndCount();
    core().updateInfoString();
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), before) << "updateInfoString decoded";

    before = evictAndCount();
    // private slots, reached the way their signals reach them (MW::scalingRequested
    // and ActionManager::runScript); the headless fixture has no MW to emit the first
    ASSERT_TRUE(QMetaObject::invokeMethod(&core(), "scalingRequest", Qt::DirectConnection, Q_ARG(QSize, QSize(8, 4)),
                                          Q_ARG(ScalingFilter, QI_FILTER_BILINEAR)));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), before) << "a scaling request decoded";

    before = evictAndCount();
    std::unique_ptr<QMimeData> mime(core().transfer().mimeDataForPaths({file}));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), before) << "a drag start decoded";
    ASSERT_TRUE(mime && mime->hasUrls());
    EXPECT_EQ(mime->urls().value(0).toLocalFile(), file);

    before = evictAndCount();
    ASSERT_TRUE(QMetaObject::invokeMethod(&core(), "runScript", Qt::DirectConnection,
                                          Q_ARG(QString, QStringLiteral("no-such-script-for-this-test"))));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), before) << "a script launch decoded";

    // discard: the edit computes on the pool and lands first; the redisplay
    // after the discard must decode nothing either
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    core().editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(model->documents().hasEdit(file) && core().isSettled(), 10000);
    const int shownBefore = m_view.showImageCalls;
    before = UiDecodePermit::unpermittedDecodes();
    core().editing().discardEdits();
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), before) << "the redisplay after a discard decoded";
    ASSERT_TRY_TRUE_TIMEOUT(m_view.showImageCalls > shownBefore && core().isSettled(), 10000);
    EXPECT_EQ(m_view.lastImageSize, QSize(16, 8)) << "the original never came back to the view";
    EXPECT_FALSE(model->documents().hasEdit(file));
}

TEST_F(TestCoreDelivery, renameCurrentSelectionOverwritesThroughTheFileOperationConflict) {
    const QString source = QDir(m_alpha).filePath("a.png");
    const QString colliding = QDir(m_alpha).filePath("renamed.png");
    ASSERT_TRUE(writeSplitImage(source));
    ASSERT_TRUE(writeSolidImage(colliding, Qt::green, QSize(20, 10)));
    const QByteArray original = readTestFile(source);
    const QByteArray displaced = readTestFile(colliding);
    ASSERT_FALSE(original.isEmpty());
    ASSERT_FALSE(displaced.isEmpty());
    ASSERT_NE(original, displaced);
    const QImage expected(source);
    ASSERT_FALSE(expected.isNull());
    ASSERT_TRUE(core().loadPath(source));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    const auto model = core().directoryModel();
    ASSERT_NE(model, nullptr);
    m_ui.replaceAnswers << DialogResult{true, false, false};

    core().fileOps().renameCurrentSelection("renamed.png");

    ASSERT_TRY_TRUE_TIMEOUT(!core().fileOps().fileOperationBusy() && !QFileInfo::exists(source) &&
                                model->listing().containsFile(colliding) && !model->listing().containsFile(source) &&
                                model->listing().fileCount() == 1 && core().currentFilePath() == colliding &&
                                core().isSettled(),
                            10000);
    ASSERT_TRUE(QFileInfo::exists(colliding));
    EXPECT_EQ(readTestFile(colliding), original);
    EXPECT_NE(readTestFile(colliding), displaced);
    const QImage renamed(colliding);
    ASSERT_FALSE(renamed.isNull());
    EXPECT_EQ(renamed, expected) << "the whole split image must replace the differently sized green target";
    EXPECT_EQ(m_view.lastImageSize, expected.size());
    EXPECT_TRUE(core().directoryModel()->listing().containsFile(colliding));
    EXPECT_FALSE(core().directoryModel()->listing().containsFile(source));
    EXPECT_EQ(core().directoryModel()->listing().fileCount(), 1);
    EXPECT_EQ(m_ui.replaceCalls, 1);
    EXPECT_EQ(m_ui.confirmCalls, 0);
}

TEST_F(TestCoreDelivery, renamingTheCurrentFileConvergesTheListingAndLandsOnTheNewName) {
    const QString dir = uniqueDir("renamelanding");
    const QString from = QDir(dir).filePath("aardvark.png");
    const QString to = QDir(dir).filePath("renamed.png");
    writeImage(from);
    writeImage(QDir(dir).filePath("zzz.png"));
    EXPECT_TRUE(core().loadPath(from));
    EXPECT_TRY_TRUE_TIMEOUT(core().directoryModel()->listing().containsFile(from), 10000);
    EXPECT_EQ(core().directoryModel()->listing().fileCount(), 2);

    core().fileOps().renameCurrentSelection("renamed.png");

    // The operation finishing does not promise that watch events have arrived.
    // Wait for the listing and landing before checking that loading has settled.
    EXPECT_TRY_TRUE_TIMEOUT(core().directoryModel()->listing().containsFile(to), 10000);
    EXPECT_TRUE(!core().directoryModel()->listing().containsFile(from));
    EXPECT_EQ(core().directoryModel()->listing().fileCount(), 2); // lossless: nothing dropped
    EXPECT_TRY_TRUE_TIMEOUT(core().currentFilePath() == to, 10000);
    // the path moving is not the frame landing: navigation is asynchronous,
    // and isSettled() includes the frame for the file on screen
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    EXPECT_TRUE(core().directoryModel()->isLoaded(to));    // landed on it, not merely listed
    EXPECT_TRUE(!core().directoryModel()->isLoaded(from)); // and the old name is gone from memory
}

// The other half of the view following its file: a rename this process never
// issued, done by another program while the view sits on the file. No call
// site knows the destination, so only the event can carry the view across —
// which is what Core::onFileRenamed is for, and the reason the old
// pendingRenameTarget arm in onFileAdded is gone: an arm that had to be armed
// by the code performing the rename could never fire for a rename it did not
// perform. The name change also crosses a sort boundary (aardvark -> zebra
// under name sort), so the row moves and the view still has to land on it.
TEST_F(TestCoreDelivery, externallyRenamingTheCurrentFileKeepsItTheCurrentFile) {
    const QString dir = uniqueDir("extrenamelanding");
    const QString from = QDir(dir).filePath("aardvark.png");
    const QString to = QDir(dir).filePath("zebra.png");
    writeImage(from);
    writeImage(QDir(dir).filePath("zzz.png"));
    EXPECT_TRUE(core().loadPath(from));
    EXPECT_TRY_TRUE_TIMEOUT(core().directoryModel()->listing().containsFile(from), 10000);
    EXPECT_EQ(core().currentFilePath(), from);

    EXPECT_TRUE(std::rename(from.toLocal8Bit().constData(), to.toLocal8Bit().constData()) == 0);

    EXPECT_TRY_TRUE_TIMEOUT(core().currentFilePath() == to, 10000);
    // the path moving is not the frame landing: navigation is asynchronous,
    // and isSettled() includes the frame for the file on screen
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    EXPECT_TRUE(core().directoryModel()->isLoaded(to)); // on it, not merely pointing at it
    EXPECT_TRUE(!core().directoryModel()->isLoaded(from));
    EXPECT_EQ(core().directoryModel()->listing().fileCount(), 2); // lossless, as under an issued rename
}

// User navigation stays blocked on an edited file. A watcher removal still
// has to land on a neighbour and release that file's navigation controls.
TEST_F(TestCoreDelivery, removingAnEditedOriginalRestoresNavigationOnTheNeighbour) {
    const QString original = QDir(m_alpha).filePath("a.png");
    const QString neighbour = QDir(m_alpha).filePath("b.png");
    writeImage(neighbour);
    ASSERT_TRUE(core().loadPath(original));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    auto &documents = core().directoryModel()->documents();
    core().editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(documents.hasEdit(original) && core().isSettled(), 10000);
    ASSERT_FALSE(actionManager->invokeAction("nextImage"));
    ASSERT_TRUE(QFile::remove(original));
    ASSERT_TRY_TRUE_TIMEOUT(core().currentFilePath() == neighbour && core().isSettled(), 10000);
    EXPECT_TRUE(actionManager->action("nextImage")->isEnabled());
    const auto detached = documents.detachedEdits();
    ASSERT_EQ(detached.size(), 1);
    EXPECT_EQ(detached.first().sourcePath, original);
}

// A removal can detach the edit after Save As has captured it. The normal
// save completion must then consume the detached pixels as well, or closing
// the window would offer to save an already exported edit again.
TEST_F(TestCoreDelivery, successfulSaveAsConsumesAnEditDetachedWhileWriting) {
    const QString source = QDir(m_alpha).filePath("a.png");
    const QString destination = QDir(m_base).filePath("kept.png");
    ASSERT_TRUE(writeSplitImage(source));
    const QImage expected = QImage(source).flipped(Qt::Horizontal);
    WorkerPool pool(1);
    EngineBridge bridge;
    DirectoryModel model(pool, bridge);
    ASSERT_TRUE(model.setDirectory(m_alpha));
    ASSERT_TRY_TRUE_TIMEOUT(model.listing().containsFile(source) && model.listing().isSettled(), 10000);
    auto &documents = model.documents();
    ASSERT_TRUE(documents.editImage(source, [](const auto &input) {
        return std::make_unique<const QImage>(input->flipped(Qt::Horizontal));
    }));
    ASSERT_TRY_TRUE_TIMEOUT(documents.hasEdit(source) && !documents.editBusy(), 10000);

    QSignalBlocker notifications(&bridge);
    EngineBridge::Snapshot snapshot;
    ASSERT_TRUE(bridge.readSnapshot(snapshot));
    ASSERT_EQ(snapshot.files.size(), 1u);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    QList<DocumentOperations::SaveResult> results;
    documents.saveFile(source, destination, [&](auto result) {
        results.append(result);
    });
    ASSERT_TRUE(documents.savePending(source));
    ASSERT_TRUE(QFile::remove(source));
    snapshot.files.clear();
    ++snapshot.revision;
    DirectoryManagerTestPeer::publish(model.listing(), std::move(snapshot));
    ASSERT_EQ(documents.detachedEdits().size(), 1);
    hold.release();
    ASSERT_TRY_TRUE_TIMEOUT(!documents.editBusy(), 10000);
    EXPECT_EQ(results, QList<DocumentOperations::SaveResult>{DocumentOperations::SaveResult::Saved});
    EXPECT_TRUE(documents.detachedEdits().isEmpty());
    EXPECT_FALSE(QFileInfo::exists(source));
    EXPECT_EQ(QImage(destination), expected);
}

// The watcher's contract for the image on screen: an external rewrite is
// followed (the entry re-decodes, the screen repaints through itemUpdated),
// while an image holding uncommitted edits is never clobbered — the disk
// does not write over memory, exactly as bare keys do not write over disk.
// The clobber used to BE the model's reload (cache.remove over an edited
// entry), and Core's onFileModified was the empty slot under a `!! fixme`.
TEST_F(TestCoreDelivery, externalModificationFollowsTheDiskButNeverClobbersEdits) {
    const QString dir = uniqueDir("watchmod");
    const QString file = QDir(dir).filePath("watched.png");
    writeImage(file);
    ASSERT_TRUE(core().loadPath(file));
    ASSERT_TRY_EQ_TIMEOUT(core().currentFilePath(), file, 10000);
    // the first frame must be on screen before the disk changes: navigation is
    // asynchronous, and a rewrite that lands before the first decode reads the
    // file is simply the first frame, not an external modification
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    ASSERT_EQ(m_view.showImageCalls, 1);
    // the ctor's first-run message and anything loadPath says are the baseline
    // noise; what the test asserts is that the watcher path below adds nothing
    const int messageBaseline = m_overlays.messageCalls;
    auto *model = core().directoryModel().get();
    ASSERT_NE(model, nullptr);
    const int syncBeforeExternalReload = UiDecodePermit::unpermittedDecodes();

    // (a) unedited, through the real watcher: an external rewrite is
    // followed down to a repaint. The watcher leg gets a wide window —
    // under the check target's -j4 the rescan→re-list chain stretches
    // past the suite's usual 10 s, while a quiet machine lands it in
    // milliseconds (QTRY exits early).
    QImage bigger(20, 10, QImage::Format_RGB32);
    bigger.fill(Qt::blue);
    ASSERT_TRUE(bigger.save(file, "png"));
    // Cache publication and repaint are the same event chain. Share one bound
    // and stop on failure, so independent waits cannot accumulate a minute.
    ASSERT_TRY_TRUE_TIMEOUT(model->cachedImage(file) && model->cachedImage(file)->size() == QSize(20, 10) &&
                                m_view.showImageCalls >= 2,
                            20000);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), syncBeforeExternalReload)
        << "the watcher reload decoded on the UI thread";
    EXPECT_EQ(m_overlays.messageCalls, messageBaseline); // silent: nothing held

    // (b) edited, driven at the model slot itself (invoked by name): flip
    // first, rewrite the disk, then hand the mirror event straight to the
    // edge detector. This pins the whole contract — announce the
    // divergence once, keep the edit, land no repaint — without betting
    // on watcher latency.
    core().editing().flipH();
    // the flip's own landing repaints: the baseline is taken after it
    ASSERT_TRY_TRUE_TIMEOUT(core().directoryModel()->documents().hasEdit(file) && core().isSettled(), 10000);
    const auto edited = core().directoryModel()->cachedImage(file);
    ASSERT_TRUE(edited);
    EXPECT_TRUE(edited->isEdited());
    const int showCallsBefore = m_view.showImageCalls;
    QImage other(4, 4, QImage::Format_RGB32);
    other.fill(Qt::green);
    // Set and read back a distinct whole-second stamp: waiting on the wall
    // clock cannot establish the edge on a filesystem with coarse mtimes.
    const QDateTime previousModified = QFileInfo(file).lastModified();
    ASSERT_TRUE(previousModified.isValid());
    const QDateTime modified = QDateTime::fromSecsSinceEpoch(previousModified.toSecsSinceEpoch() + 10);
    ASSERT_TRUE(other.save(file, "png"));
    {
        QFile changed(file);
        ASSERT_TRUE(changed.open(QIODevice::ReadWrite));
        ASSERT_TRUE(changed.setFileTime(modified, QFileDevice::FileModificationTime));
    }
    ASSERT_EQ(QFileInfo(file).lastModified(), modified);
    ASSERT_NE(QFileInfo(file).lastModified(), edited->lastModified());
    ASSERT_TRUE(QMetaObject::invokeMethod(core().directoryModel().get(), "onFileModified", Q_ARG(QString, file)));

    EXPECT_EQ(m_overlays.messageCalls, messageBaseline + 1);
    const auto stillEdited = core().directoryModel()->cachedImage(file);
    ASSERT_TRUE(stillEdited);
    EXPECT_TRUE(stillEdited->isEdited());
    EXPECT_EQ(stillEdited->size(), QSize(20, 10));     // the edited geometry, not the disk's 4x4
    EXPECT_EQ(m_view.showImageCalls, showCallsBefore); // no clobber repaint

    // one external save surfaces as several wire/mirror cycles: the same
    // divergence must not re-announce (the model dedups per path+mtime)
    EXPECT_TRUE(QMetaObject::invokeMethod(core().directoryModel().get(), "onFileModified", Q_ARG(QString, file)));
    EXPECT_EQ(m_overlays.messageCalls, messageBaseline + 1);
}

// F5 is an asynchronous full-quality reload. The pool hold makes the cache gap
// observable without timing a decode: repeated requests collapse, the old frame
// stays open, and settling does not get ahead of the queued UI delivery.
TEST_F(TestCoreDelivery, f5ReloadIsAsyncDeduplicatedAndSettlesAfterUiDelivery) {
    WorkerPool pool(1);
    EngineBridge bridge;
    PixelRecordingView view;
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    deps.bridge = &bridge;
    deps.view = &view;
    Core core(deps);

    const QString dir = uniqueDir("f5async");
    const QString file = QDir(dir).filePath("image.png");
    ASSERT_TRUE(writeSolidImage(file, Qt::red));
    auto model = core.directoryModel();
    ASSERT_TRUE(model->setDirectory(dir));
    ASSERT_TRY_TRUE_TIMEOUT(model->listing().containsFile(file) && model->listing().isSettled(), 10000);
    model->load(file, false); // prewarm one full-quality cache entry
    ASSERT_TRY_TRUE_TIMEOUT(model->cachedImage(file) && !model->loaderBusy(), 10000);
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);

    const auto original = std::dynamic_pointer_cast<ImageStatic>(model->cachedImage(file));
    ASSERT_TRUE(original);
    EXPECT_FALSE(original->isScaledResult());
    EXPECT_EQ(original->getImage()->pixelColor(0, 0), QColor(Qt::red));
    ASSERT_FALSE(view.displayedColors.isEmpty());

    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    // A cache-hit navigation may still have an ordinary decode's delivery
    // posted after isSettled(). With the worker held, drain those deliveries
    // before measuring F5: no earlier frame can enter the baseline afterwards.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    const int shownBeforeReload = view.showImageCalls;
    const int closedBeforeReload = view.closeImageCalls;
    const int syncBeforeReload = UiDecodePermit::unpermittedDecodes();
    bool zeroTimerRan = false;
    QTimer::singleShot(0, &core, [&zeroTimerRan] {
        zeroTimerRan = true;
    });
    ASSERT_TRUE(actionManager->invokeAction(QStringLiteral("reloadImage")));
    ASSERT_TRUE(actionManager->invokeAction(QStringLiteral("reloadImage")));
    QCoreApplication::processEvents(QEventLoop::AllEvents);

    EXPECT_TRUE(zeroTimerRan) << "the event loop did not run while reload work was held";
    EXPECT_FALSE(core.isSettled()) << "F5 reported settled before its asynchronous full reload landed";
    EXPECT_TRUE(model->loaderBusy());
    EXPECT_FALSE(model->cachedImage(file)) << "F5 left the stale cached image available";
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), syncBeforeReload) << "F5 decoded on the UI thread";
    EXPECT_EQ(view.closeImageCalls, closedBeforeReload) << "F5 closed the existing frame";
    EXPECT_TRUE(pool.hasQueuedOrRunning<LoaderRunnable>(PoolOwner::SaveReload, [&file](const LoaderRunnable &job) {
        return job.loadPath() == file;
    })) << "F5 did not queue its request-bound full reload";

    hold.release();
    pool.waitForOwner(PoolOwner::SaveReload);
    EXPECT_FALSE(core.isSettled()) << "settled became true before the queued UI callback was delivered";
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);

    const auto reloaded = std::dynamic_pointer_cast<ImageStatic>(model->cachedImage(file));
    ASSERT_TRUE(reloaded);
    EXPECT_FALSE(reloaded->isScaledResult()) << "F5 did not land a full-quality frame";
    EXPECT_EQ(reloaded->getImage()->pixelColor(0, 0), QColor(Qt::red));
    EXPECT_EQ(view.showImageCalls, shownBeforeReload + 1) << "repeated F5 requests produced more than one frame";
    EXPECT_EQ(view.displayedColors.constLast(), QColor(Qt::red));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), syncBeforeReload);

    // After eviction only F5 can bring the new pixels to the view here.
    QSignalBlocker notifications(&bridge);
    model->unload(file);
    ASSERT_FALSE(model->cachedImage(file));
    ASSERT_TRUE(writeSolidImage(file, Qt::blue));
    ASSERT_TRUE(actionManager->invokeAction(QStringLiteral("reloadImage")));
    EXPECT_FALSE(core.isSettled());
    EXPECT_EQ(view.displayedColors.constLast(), QColor(Qt::red));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(view.displayedColors.constLast(), QColor(Qt::blue));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), syncBeforeReload);
}

// A reload for A may finish after navigation has moved to B. Neither a successful
// A frame nor an A decode failure belongs on B's view or error surface.
TEST_F(TestCoreDelivery, aReloadForACompletingOrFailingAfterSwitchToBDoesNotTouchB) {
    WorkerPool pool(1);
    PixelRecordingView view;
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    deps.view = &view;
    Core core(deps);

    const QString dir = uniqueDir("reloadswitch");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    ASSERT_TRUE(writeSolidImage(a, Qt::red));
    ASSERT_TRUE(writeSolidImage(b, Qt::blue));
    auto model = core.directoryModel();
    ASSERT_TRUE(model->setDirectory(dir));
    ASSERT_TRY_TRUE_TIMEOUT(
        model->listing().containsFile(a) && model->listing().containsFile(b) && model->listing().isSettled(), 10000);
    model->load(a, false);
    model->load(b, false);
    ASSERT_TRY_TRUE_TIMEOUT(model->cachedImage(a) && model->cachedImage(b) && !model->loaderBusy(), 10000);
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_EQ(view.displayedColors.constLast(), QColor(Qt::red));

    const int messageBaseline = m_overlays.messageCalls;
    const int errorBaseline = m_overlays.errorCalls;
    const int closedBaseline = view.closeImageCalls;
    {
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        ASSERT_TRUE(actionManager->invokeAction(QStringLiteral("reloadImage")));
        EXPECT_FALSE(model->cachedImage(a));
        ASSERT_TRUE(core.loadPath(b));
        ASSERT_EQ(core.currentFilePath(), b);
        const int framesOnB = view.displayedColors.size();
        ASSERT_GE(framesOnB, 2);
        ASSERT_EQ(view.displayedColors.constLast(), QColor(Qt::blue));

        hold.release();
        pool.waitForOwner(PoolOwner::SaveReload);
        EXPECT_FALSE(core.isSettled()) << "A's completion was not tracked through its UI delivery";
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
        // B's ordinary navigation decode may also land after its cache hit.
        // Every later display must still contain B, never A's red pixels.
        for(qsizetype i = framesOnB; i < view.displayedColors.size(); ++i) {
            EXPECT_EQ(view.displayedColors.at(i), QColor(Qt::blue)) << "A's successful frame was shown over B";
        }
        EXPECT_EQ(view.closeImageCalls, closedBaseline);
        EXPECT_EQ(m_overlays.messageCalls, messageBaseline);
        EXPECT_EQ(m_overlays.errorCalls, errorBaseline);
    }

    ASSERT_TRUE(model->cachedImage(a)) << "A's successful background reload did not populate its cache";
    const int framesBeforeFailure = view.displayedColors.size();
    {
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        core.fileOps().reloadImage(a);
        EXPECT_FALSE(model->cachedImage(a));
        QFile broken(a);
        ASSERT_TRUE(broken.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(broken.write("not a decodable image"), 0);
        broken.close();

        hold.release();
        pool.waitForOwner(PoolOwner::SaveReload);
        EXPECT_FALSE(core.isSettled()) << "A's failed completion was not tracked through its UI delivery";
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    }
    EXPECT_EQ(core.currentFilePath(), b);
    EXPECT_EQ(view.displayedColors.size(), framesBeforeFailure) << "A's failed reload disturbed B's frame";
    EXPECT_EQ(view.displayedColors.constLast(), QColor(Qt::blue));
    EXPECT_EQ(view.closeImageCalls, closedBaseline) << "A's failure closed B's frame";
    EXPECT_EQ(m_overlays.messageCalls, messageBaseline) << "A's failure reported over B";
    EXPECT_EQ(m_overlays.errorCalls, errorBaseline);
}

// Ordinary navigation also leaves completed decodes queued for UI delivery.
// Keep that delivery posted while B becomes current: a valid A result belongs
// in the cache, whereas neither its pixels nor its failure belongs on B.
TEST_F(TestCoreDelivery, postedOrdinaryResultsForADoNotDisturbBAndValidPixelsRemainCached) {
    for(bool succeeds : {true, false}) {
        SCOPED_TRACE(succeeds);
        WorkerPool pool(1);
        PixelRecordingView view;
        ManualScheduler scheduler;
        Core::Deps deps = headlessDeps();
        deps.pool = &pool;
        deps.view = &view;
        deps.scheduler = &scheduler;
        Core core(deps);
        const QString dir = uniqueDir(succeeds ? "ordinary-success" : "ordinary-failure");
        const QString a = QDir(dir).filePath("a.png");
        const QString b = QDir(dir).filePath("b.png");
        ASSERT_TRUE(writeSolidImage(a, Qt::red));
        ASSERT_TRUE(writeSolidImage(b, Qt::blue));
        auto model = core.directoryModel();
        ASSERT_TRUE(model->setDirectory(dir));
        ASSERT_TRY_TRUE_TIMEOUT(model->listing().containsFile(a) && model->listing().containsFile(b) &&
                                    model->listing().isSettled(),
                                10000);
        model->load(b, false);
        ASSERT_TRY_TRUE_TIMEOUT(model->cachedImage(b) && !model->loaderBusy(), 10000);
        if(!succeeds) {
            QFile broken(a);
            ASSERT_TRUE(broken.open(QIODevice::WriteOnly | QIODevice::Truncate));
            ASSERT_GT(broken.write("not an image"), 0);
        }
        ASSERT_TRUE(core.loadPath(a));
        pool.waitForOwner(PoolOwner::Loader);
        ASSERT_TRUE(view.displayedColors.isEmpty()) << "A's delivery must still be posted";
        ASSERT_TRUE(core.loadPath(b));
        ASSERT_EQ(core.currentFilePath(), b);
        ASSERT_EQ(view.displayedColors.size(), 1);
        ASSERT_EQ(view.displayedColors.constLast(), QColor(Qt::blue));
        const int closed = view.closeImageCalls;
        const int messages = m_overlays.messageCalls;
        const int errors = m_overlays.errorCalls;
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
        EXPECT_EQ(view.displayedColors.size(), 1);
        EXPECT_EQ(view.closeImageCalls, closed);
        EXPECT_EQ(m_overlays.messageCalls, messages);
        EXPECT_EQ(m_overlays.errorCalls, errors);
        EXPECT_EQ(bool(model->cachedImage(a)), succeeds);
        if(succeeds) {
            EXPECT_EQ(model->cachedImage(a)->getImage()->pixelColor(0, 0), QColor(Qt::red));
        }
    }
}

TEST_F(TestCoreDelivery, switchingDirectoriesRejectsPostedOrdinaryPixelsBeforeCacheAndViewDelivery) {
    WorkerPool pool(1);
    PixelRecordingView view;
    ManualScheduler scheduler;
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    deps.view = &view;
    deps.scheduler = &scheduler;
    Core core(deps);
    const QString first = uniqueDir("posted-first");
    const QString second = uniqueDir("posted-second");
    const QString a = QDir(first).filePath("a.png");
    const QString b = QDir(second).filePath("b.png");
    ASSERT_TRUE(writeSolidImage(a, Qt::red));
    ASSERT_TRUE(writeSolidImage(b, Qt::blue));
    auto model = core.directoryModel();
    ASSERT_TRUE(model->setDirectory(first));
    ASSERT_TRY_TRUE_TIMEOUT(model->listing().containsFile(a) && model->listing().isSettled(), 10000);
    ASSERT_TRUE(core.loadPath(a));
    pool.waitForOwner(PoolOwner::Loader);
    ASSERT_TRUE(view.displayedColors.isEmpty());
    QSignalSpy ready(model.get(), &DirectoryModel::imageReady);
    ASSERT_TRUE(core.loadPath(b));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && core.currentFilePath() == b, 10000);
    ASSERT_EQ(view.displayedColors.size(), 1);
    EXPECT_EQ(view.displayedColors.constLast(), QColor(Qt::blue));
    EXPECT_FALSE(model->cachedImage(a)) << "the retired directory repopulated the cache";
    ASSERT_EQ(ready.count(), 1);
    EXPECT_EQ(ready.at(0).at(1).toString(), b);
}

TEST_F(TestCoreDelivery, anObservedSameTimestampRevisionReplacesPostedPixelsBeforeTheViewSeesThem) {
    WorkerPool pool(1);
    EngineBridge bridge;
    PixelRecordingView view;
    ManualScheduler scheduler;
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    deps.bridge = &bridge;
    deps.view = &view;
    deps.scheduler = &scheduler;
    Core core(deps);
    const QString dir = uniqueDir("posted-revision");
    const QString path = QDir(dir).filePath("a.png");
    ASSERT_TRUE(writeSolidImage(path, Qt::red));
    const QDateTime modified = QFileInfo(path).lastModified();
    auto model = core.directoryModel();
    ASSERT_TRUE(model->setDirectory(dir));
    ASSERT_TRY_TRUE_TIMEOUT(model->listing().containsFile(path) && model->listing().isSettled(), 10000);
    QSignalBlocker notifications(&bridge);
    EngineBridge::Snapshot snapshot;
    ASSERT_TRUE(bridge.readSnapshot(snapshot));
    ASSERT_TRUE(core.loadPath(path));
    pool.waitForOwner(PoolOwner::Loader);
    ASSERT_TRUE(view.displayedColors.isEmpty());
    ASSERT_TRUE(writeSolidImage(path, Qt::blue, QSize(20, 10)));
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::ReadWrite));
    ASSERT_TRUE(file.setFileTime(modified, QFileDevice::FileModificationTime));
    file.close();
    ASSERT_EQ(QFileInfo(path).lastModified(), modified);
    ASSERT_EQ(snapshot.files.size(), 1u);
    ++snapshot.files.front().contentRevision;
    snapshot.files.front().size = static_cast<quint64>(QFileInfo(path).size());
    ++snapshot.revision;
    DirectoryManagerTestPeer::publish(model->listing(), std::move(snapshot));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_EQ(view.displayedColors.size(), 1);
    EXPECT_EQ(view.displayedColors.constLast(), QColor(Qt::blue));
    EXPECT_EQ(view.lastImageSize, QSize(20, 10));
    ASSERT_TRUE(model->cachedImage(path));
    EXPECT_EQ(model->cachedImage(path)->size(), QSize(20, 10));
}

enum class Replacement {
    NewImage,
    BrokenImage,
    ReopenedDirectory,
    SameRowNewRevision
};

class SaveRefreshReplacement : public TestCoreDelivery, public ::testing::WithParamInterface<Replacement> {};

TEST_P(SaveRefreshReplacement, onlyTheCurrentImageIsDeliveredAndTheSaveSettlesOnce) {
    const bool decodable = GetParam() != Replacement::BrokenImage;
    const bool reopen = GetParam() == Replacement::ReopenedDirectory;
    const bool sameRow = GetParam() == Replacement::SameRowNewRevision;
    WorkerPool pool(1);
    EngineBridge bridge;
    PixelRecordingView view;
    auto deps = headlessDeps();
    deps.pool = &pool;
    deps.bridge = &bridge;
    deps.view = &view;
    Core core(deps);
    const QString path = QDir(uniqueDir("save-replacement")).filePath("a.png");
    ASSERT_TRUE(writeSplitImage(path));
    ASSERT_TRUE(core.loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto model = core.directoryModel();
    auto &documents = model->documents();
    core.editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && documents.hasEdit(path), 10000);
    ASSERT_EQ(view.displayedColors.constLast(), QColor(Qt::blue));
    view.displayedColors.clear();

    QSignalBlocker notifications(&bridge);
    EngineBridge::Snapshot snapshot;
    ASSERT_TRUE(bridge.readSnapshot(snapshot));
    ASSERT_EQ(snapshot.files.size(), 1u);
    QSignalSpy ready(model.get(), &DirectoryModel::imageReady);
    QSignalSpy failed(model.get(), &DirectoryModel::loadFailed);
    QSignalSpy editFailed(&documents, &DocumentOperations::editFailed);
    QList<DocumentOperations::SaveResult> queuedSaves;
    QByteArray replacementBytes;
    int completions = 0;
    bool replaced = false;
    QObject::connect(&documents, &DocumentOperations::imageUpdated, &core, [&](const QString &updated) {
        if(updated != path || replaced || !documents.savePending(path))
            return;
        // Leave the saved blue frame queued on the GUI thread.
        pool.waitForOwner(PoolOwner::SaveReload);
        ASSERT_EQ(completions, 0);
        if(sameRow) {
            const auto stamp = QFileInfo(path).lastModified();
            ASSERT_TRUE(writeSolidImage(path, Qt::green, QSize(20, 10)));
            QFile file(path);
            ASSERT_TRUE(file.open(QIODevice::ReadWrite));
            ASSERT_TRUE(file.setFileTime(stamp, QFileDevice::FileModificationTime));
            file.close();
            ASSERT_EQ(QFileInfo(path).lastModified(), stamp);
            replacementBytes = readTestFile(path);
        } else if(decodable) {
            ASSERT_TRUE(writeSolidImage(path, Qt::green));
        } else {
            ASSERT_EQ(writeTestFile(path, "broken png"), path);
        }
        const QFileInfo disk(path);
        auto &row = snapshot.files.front();
        ++snapshot.revision;
        if(reopen) {
            // Reuse even the row ID in another directory epoch.
            ASSERT_TRUE(model->setDirectory(snapshot.directory, path));
            snapshot.session = bridge.session();
        } else if(!sameRow) {
            // A synthetic replacement, unlike the save's atomic overwrite.
            ++row.id;
        }
        row.contentRevision = sameRow ? row.contentRevision + 1 : 1;
        row.metadataKnown = true;
        row.mtimeMs = disk.lastModified().toMSecsSinceEpoch();
        row.size = static_cast<quint64>(disk.size());
        replaced = true;
        DirectoryManagerTestPeer::publish(model->listing(), std::move(snapshot));
        if(reopen)
            model->load(path, false); // the new epoch requests its own full refresh
    });
    documents.saveFile(path, path, [&](DocumentOperations::SaveResult result) {
        ++completions;
        EXPECT_EQ(result, DocumentOperations::SaveResult::Saved);
        EXPECT_TRUE(failed.isEmpty());
        EXPECT_EQ(ready.size(), sameRow ? 1 : 0) << "only the same row should retain the save's waiter";
    });
    if(sameRow) {
        // The refresh may show the new green frame, but commands queued
        // against the blue one must not save or edit that replacement.
        documents.saveFile(path, path, [&](DocumentOperations::SaveResult result) {
            queuedSaves.append(result);
        });
        core.editing().flipH();
    }
    ASSERT_TRY_TRUE_TIMEOUT(!documents.editBusy() && !model->loaderBusy(), 10000);
    ASSERT_TRUE(replaced);
    EXPECT_EQ(completions, 1);
    if(sameRow) {
        EXPECT_EQ(queuedSaves, QList<DocumentOperations::SaveResult>{DocumentOperations::SaveResult::SourceChanged});
        EXPECT_EQ(editFailed.size(), 1);
        EXPECT_FALSE(documents.hasEdit(path));
        EXPECT_EQ(readTestFile(path), replacementBytes);
    }
    EXPECT_TRUE(core.isSettled());
    EXPECT_EQ(ready.size(), decodable ? 1 : 0);
    EXPECT_EQ(failed.size(), decodable ? 0 : 1);
    if(decodable) {
        EXPECT_EQ(view.displayedColors, QList<QColor>{Qt::green});
        ASSERT_TRUE(model->cachedImage(path));
        EXPECT_EQ(model->cachedImage(path)->getImage()->pixelColor(0, 0), QColor(Qt::green));
    } else {
        EXPECT_TRUE(view.displayedColors.isEmpty());
        EXPECT_FALSE(model->cachedImage(path));
    }
}

INSTANTIATE_TEST_SUITE_P(Delivery, SaveRefreshReplacement,
                         ::testing::Values(Replacement::NewImage, Replacement::BrokenImage,
                                           Replacement::ReopenedDirectory, Replacement::SameRowNewRevision));

// The engine has already observed a new content version here. Its publication
// must refresh both displayed and preloaded pixels even when the writer kept
// the timestamp; repeated snapshots of that version must not reload again.
TEST_F(TestCoreDelivery, anObservedSameTimestampRevisionRefreshesDisplayedAndPreloadedCache) {
    WorkerPool pool(1);
    EngineBridge bridge;
    PixelRecordingView view;
    ManualScheduler scheduler;
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    deps.bridge = &bridge;
    deps.view = &view;
    deps.scheduler = &scheduler;
    Core core(deps);
    const QString dir = uniqueDir("cached-revision");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    ASSERT_TRUE(writeSolidImage(a, Qt::red));
    ASSERT_TRUE(writeSolidImage(b, Qt::yellow));
    auto model = core.directoryModel();
    ASSERT_TRUE(model->setDirectory(dir));
    ASSERT_TRY_TRUE_TIMEOUT(
        model->listing().containsFile(a) && model->listing().containsFile(b) && model->listing().isSettled(), 10000);
    QSignalBlocker notifications(&bridge);
    EngineBridge::Snapshot snapshot;
    ASSERT_TRUE(bridge.readSnapshot(snapshot));
    ASSERT_TRUE(core.loadPath(a));
    model->preload(b);
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->cachedImage(b) && !model->loaderBusy(), 10000);
    ASSERT_EQ(view.displayedColors.size(), 1);
    ASSERT_EQ(view.displayedColors.constLast(), QColor(Qt::red));
    ASSERT_EQ(model->cachedImage(b)->getImage()->pixelColor(0, 0), QColor(Qt::yellow));
    QSignalSpy ready(model.get(), &DirectoryModel::imageReady);
    QSignalSpy modified(model.get(), &DirectoryModel::fileModified);
    for(auto &entry : snapshot.files) {
        const QString path = entry.path;
        const QDateTime stamp = QFileInfo(path).lastModified();
        ASSERT_TRUE(writeSolidImage(path, path == a ? Qt::blue : Qt::green));
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::ReadWrite));
        ASSERT_TRUE(file.setFileTime(stamp, QFileDevice::FileModificationTime));
        file.close();
        ASSERT_EQ(QFileInfo(path).lastModified(), stamp);
        ++entry.contentRevision;
        entry.size = static_cast<quint64>(QFileInfo(path).size());
    }
    {
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        ++snapshot.revision;
        DirectoryManagerTestPeer::publish(model->listing(), snapshot);
        ++snapshot.revision;
        DirectoryManagerTestPeer::publish(model->listing(), snapshot);
        EXPECT_EQ(ready.count(), 0) << "reload must remain asynchronous";
        hold.release();
    }
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && !model->loaderBusy(), 10000);
    EXPECT_EQ(modified.count(), 2);
    EXPECT_EQ(ready.count(), 2) << "each changed cache entry needs one refresh";
    ASSERT_TRUE(model->cachedImage(a));
    ASSERT_TRUE(model->cachedImage(b));
    EXPECT_EQ(model->cachedImage(a)->getImage()->pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(model->cachedImage(b)->getImage()->pixelColor(0, 0), QColor(Qt::green));
    ASSERT_EQ(view.displayedColors.size(), 2) << "noncurrent B must not repaint A";
    EXPECT_EQ(view.displayedColors.constLast(), QColor(Qt::blue));

    ++snapshot.revision;
    DirectoryManagerTestPeer::publish(model->listing(), snapshot);
    EXPECT_FALSE(model->loaderBusy());
    EXPECT_EQ(modified.count(), 2);
    EXPECT_EQ(ready.count(), 2);
    // A cached revisit is synchronous: it must never flash the old preload
    // while waiting for another decode to repair it.
    ASSERT_TRUE(core.loadPath(b));
    ASSERT_EQ(core.currentFilePath(), b);
    ASSERT_EQ(view.displayedColors.size(), 3);
    EXPECT_EQ(view.displayedColors.constLast(), QColor(Qt::green));
}

// The reload-switch case above pins the tracked reload; this pins the leg that
// flaked: an ordinary load for an already-displayed file. Navigating to a
// cached file clears framePending with the cache frame, and the upgrade decode
// it submitted is the only thing left — so a settled answer while that decode's
// queued delivery is still in flight is exactly the barrier acting on a frame
// that has not landed.
TEST_F(TestCoreDelivery, anOrdinaryLoadHoldsSettledThroughItsQueuedDelivery) {
    WorkerPool pool(1);
    PixelRecordingView view;
    ManualScheduler scheduler;
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    deps.view = &view;
    deps.scheduler = &scheduler;
    Core core(deps);

    const QString dir = uniqueDir("upgradehold");
    // big enough for the screen: the first pass decodes tier-1, so the cache
    // holds the scaled form, and the revisit's cached frame schedules the
    // dwell whose firing submits the full-quality upgrade
    const QString a = QDir(dir).filePath("a.jpg");
    ASSERT_TRUE(writeBigImage(a, "jpg", offscreenScreenPixels() * 2));
    auto model = core.directoryModel();
    ASSERT_TRUE(model->setDirectory(dir));
    ASSERT_TRY_TRUE_TIMEOUT(model->listing().isSettled(), 10000);
    model->load(a, true);
    ASSERT_TRY_TRUE_TIMEOUT(model->cachedImage(a) && !model->loaderBusy(), 10000);

    {
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        ASSERT_TRUE(core.loadPath(a));
        ASSERT_EQ(core.currentFilePath(), a);
        const int framesOnCache = view.displayedColors.size();
        ASSERT_GE(framesOnCache, 1) << "the cached frame was not shown at once";
        ASSERT_EQ(scheduler.pending().size(), 1u) << "the revisit scheduled no dwell";
        // the upgrade starts when the dwell fires, not before: the same gate a
        // mid-flight file answers to
        scheduler.fireAll();
        hold.release();
        pool.waitForOwner(PoolOwner::Loader);
        EXPECT_FALSE(core.isSettled()) << "worker idle is not UI completion";
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
        const int framesAfterSettle = view.displayedColors.size();
        ASSERT_GT(framesAfterSettle, framesOnCache) << "the upgrade's frame never landed";
        QCoreApplication::processEvents();
        EXPECT_EQ(view.displayedColors.size(), framesAfterSettle) << "a frame arrived after settle";
    }
}

// F5 can overlap an edit already queued on the pool, and then the save's own
// full-quality redisplay. The draft must reach disk and its frame must land.
TEST_F(TestCoreDelivery, reloadAndSaveRedisplayPreserveAnInFlightDraftAndFrame) {
    WorkerPool pool(1);
    PixelRecordingView view;
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    deps.view = &view;
    Core core(deps);

    const QString dir = uniqueDir("reloadsave");
    const QString file = QDir(dir).filePath("split.png");
    ASSERT_TRUE(writeSplitImage(file));
    auto model = core.directoryModel();
    ASSERT_TRUE(model->setDirectory(dir));
    ASSERT_TRY_TRUE_TIMEOUT(model->listing().containsFile(file) && model->listing().isSettled(), 10000);
    model->load(file, false); // a full original gives the edit its cached source
    ASSERT_TRY_TRUE_TIMEOUT(model->cachedImage(file) && !model->loaderBusy(), 10000);
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_EQ(view.displayedColors.constLast(), QColor(Qt::red));
    const int syncBaseline = UiDecodePermit::unpermittedDecodes();

    {
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        core.editing().flipH();
        ASSERT_TRUE(model->documents().editPending(file));
        ASSERT_TRUE(actionManager->invokeAction(QStringLiteral("reloadImage")));
        EXPECT_FALSE(model->cachedImage(file)) << "the queued edit was mistaken for an already-landed draft";
        hold.release();
    }
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->documents().hasEdit(file), 10000);
    const auto draft = model->cachedImage(file);
    ASSERT_TRUE(draft && draft->isEdited());
    EXPECT_EQ(draft->getImage()->pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(view.displayedColors.constLast(), QColor(Qt::blue));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), syncBaseline);

    {
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        core.editing().saveCurrentFile();
        ASSERT_TRUE(model->documents().savePending(file)) << "the save did not enter its pool-owned flight";
        core.fileOps().reloadImage(file); // while saving, the save owns redisplay
        EXPECT_TRUE(model->documents().savePending(file));
        hold.release();
    }
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && !model->documents().hasEdit(file), 10000);
    EXPECT_EQ(QImage(file).pixelColor(0, 0), QColor(Qt::blue)) << "the queued save lost the draft";
    const auto saved = model->cachedImage(file);
    ASSERT_TRUE(saved);
    EXPECT_FALSE(saved->isEdited());
    EXPECT_EQ(saved->getImage()->pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(view.displayedColors.constLast(), QColor(Qt::blue)) << "the save's redisplay left the frame owed";
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), syncBaseline);
    EXPECT_EQ(m_overlays.errorCalls, 0) << qPrintable(m_overlays.lastError);
}

// The pending-work lock: while any registered surface holds unfinished
// work, folder entry and navigation are denied with feedback; resolving
// unlocks. The fake's pendingSurfaces is the test-set stand-in for the
// OverlayHost registry.
TEST_F(TestCoreDelivery, pendingSurfacesLockFolderEntryAndNavigation) {
    const QString dir = uniqueDir("pendinglock");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    writeImage(a);
    writeImage(b);

    EXPECT_TRUE(core().loadPath(a));
    EXPECT_TRY_EQ_TIMEOUT(core().currentFilePath(), a, 10000);
    // the path moving is not the frame landing: navigation is asynchronous,
    // and isSettled() includes the frame for the file on screen
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    // after the Core exists and the load is done: the denials below are what
    // the count is about
    const int messageBaseline = m_overlays.messageCalls;

    m_overlays.setPendingSurfaces(true);

    EXPECT_TRUE(!core().loadPath(b)); // denied, target untouched
    EXPECT_EQ(core().currentFilePath(), a);
    core().enableFolderView(); // denied: folder stays out of reach
    EXPECT_EQ(core().viewState().viewMode.value(), MODE_DOCUMENT);
    core().nextImage(); // denied
    EXPECT_EQ(core().currentFilePath(), a);
    EXPECT_EQ(m_overlays.messageCalls, messageBaseline + 3); // one message per denial

    m_overlays.setPendingSurfaces(false);
    EXPECT_TRUE(core().loadPath(b)); // resolved: the walk is open again
    EXPECT_TRY_EQ_TIMEOUT(core().currentFilePath(), b, 10000);

    // the STATE-held leg: an uncommitted edit locks navigation even with
    // no visible surface (the save prompt may be settings-off — the work
    // exists regardless of its rendering). discard resolves it.
    EXPECT_TRUE(core().loadPath(b)); // settle on b
    EXPECT_TRY_EQ_TIMEOUT(core().currentFilePath(), b, 10000);
    // the path moving is not the frame landing: navigation is asynchronous,
    // and isSettled() includes the frame for the file on screen
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    core().editing().flipH();
    {
        EXPECT_TRY_TRUE_TIMEOUT(
            core().directoryModel()->cachedImage(b) && core().directoryModel()->cachedImage(b)->isEdited(), 10000);
        const auto edited = core().directoryModel()->cachedImage(b);
        ASSERT_TRUE(edited);
        EXPECT_TRUE(edited->isEdited());
    }
    EXPECT_TRUE(!core().loadPath(b)); // the walk away is denied: the edit is uncommitted
    EXPECT_EQ(core().currentFilePath(), b);
    core().editing().discardEdits();
    EXPECT_TRUE(core().loadPath(b)); // resolved by discard
}

// Only a scaling result for the frame still on screen is delivered. An edit
// can change the frame without changing its path or dimensions.
// Zoom supersession is the viewer's own guard
// (setScaledPixmap compares sizes), and the scaler serializes its flights
// — the layer ownership is documented at Core::onScalingFinished. Driven
// at the scaler's signal, the very one Core attaches to.
TEST_F(TestCoreDelivery, scalingResultsAreDeliveredForTheCurrentPathOnly) {
    const QString dir = uniqueDir("scaling");
    const QString img = QDir(dir).filePath("target.png");
    ASSERT_TRUE(writeSplitImage(img));
    // A mock view instead of the fixture's recording one: this test is about
    // the CALLS, so it builds its own Core around the mock.
    ::testing::StrictMock<coretest::MockCoreView> mockView;
    Core::Deps deps = headlessDeps();
    deps.view = &mockView;
    Core core(deps);
    // the calls Core makes while loading are not this test's subject; the
    // scaling hand-off is. Stated here so an unmentioned call still fails.
    EXPECT_CALL(mockView, showImage).Times(::testing::AnyNumber());
    EXPECT_CALL(mockView, repaintView).Times(::testing::AnyNumber());
    EXPECT_CALL(mockView, setUpdatesEnabled).Times(::testing::AnyNumber());
    EXPECT_CALL(mockView, closeImage).Times(::testing::AnyNumber());
    EXPECT_CALL(mockView, onSortingChanged).Times(::testing::AnyNumber());
    EXPECT_CALL(mockView, showWindowDefault).Times(::testing::AnyNumber());
    EXPECT_TRUE(core.loadPath(img));
    EXPECT_TRY_EQ_TIMEOUT(core.currentFilePath(), img, 10000);
    // the path moving is not the frame landing: navigation is asynchronous,
    // and isSettled() includes the frame for the file on screen
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);

    auto image = core.directoryModel()->cachedImage(img);
    ASSERT_TRUE(image);
    const ScalerRequest req(image, QSize(16, 16), img, settings->scalingFilter(), settings->smoothUpscaling());
    auto result = std::make_shared<const QImage>(16, 16, QImage::Format_RGB32);

    EXPECT_CALL(mockView, onScalingFinished).Times(1);
    emit core.directoryModel()->scaler->scalingFinished(result, req);
    EXPECT_CALL(mockView, onScalingFinished).Times(0);
    const ScalerRequest stale(req.image, req.size, dir + "/elsewhere.png", req.filter, req.smoothUpscaling);
    emit core.directoryModel()->scaler->scalingFinished(result, stale);

    core.editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && core.directoryModel()->documents().hasEdit(img), 10000);
    ASSERT_EQ(core.currentFilePath(), img);
    ASSERT_NE(core.directoryModel()->cachedImage(img), image);
    emit core.directoryModel()->scaler->scalingFinished(result, req);
}
