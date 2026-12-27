#include "sourcecontainers/imagestatic.h"
#include "components/loadpolicycapture.h"
#include "gtest_qt.h"
#include <utility>
#include <QSignalSpy>
#include <QSignalBlocker>
#include <QApplication>
#include <QFile>
#include <QTimer>
#include <atomic>
#include <QBuffer>

#ifdef USE_EXIV2
#include <exiv2/exiv2.hpp>
#endif

#include "core_test_helpers.h"
#include "headless_core_fixture.h"
#include "pool_hold.h"
#include "testhelpers.h"
#include "core.h"
#include "settings.h"
#include "components/actionmanager/actionmanager.h"
#include "components/directorymanager/enginebridge.h"
#include "components/scriptmanager/scriptmanager.h"
#include "gui/dialogs/settingsdialog.h"

import impulse.images;
import impulse.selection;

class TestEditSave : public ::testing::Test, protected HeadlessCore {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;
    QString m_base, m_alpha;

    void writeImage(const QString &path) {
        EXPECT_TRUE(makeImageFile(path, QSize(8, 8)));
    }
    QString uniqueDir(const QString &tag) {
        const QString dir = QDir(m_base).filePath(tag + QStringLiteral("-%1").arg(QCoreApplication::applicationPid()));
        QDir().mkpath(dir);
        return dir;
    }

    void SetUp() override {
        EXPECT_TRUE(m_home.path() != nullptr);
        m_base = QDir(m_home.path()).filePath("editsave");
        m_alpha = QDir(m_base).filePath("alpha");
        EXPECT_TRUE(QDir().mkpath(m_alpha));
        EXPECT_TRUE(QDir().mkpath(m_base));
    }
};

namespace coretest {

class FakeCropSurface : public ICropSurface {
  public:
    int toggleCalls = 0;
    bool active = false;
    void toggle() override {
        ++toggleCalls;
        active = !active;
    }
    bool isActive() const override {
        return active;
    }
};

} // namespace coretest

TEST_F(TestEditSave, flipsEditInMemoryOnly) {
    const QString dir = uniqueDir("flips");
    const QString img = dir + QStringLiteral("/half.png");
    coretest::writeRectImage(img);
    QImage original(img);
    original.setPixelColor(1, 1, Qt::green);
    ASSERT_TRUE(original.save(img, "PNG"));

    EXPECT_TRUE(core().loadPath(img));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().isSettled();
        },
        10000));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().directoryModel()->isLoaded(img);
        },
        10000));
    const QByteArray diskBefore = readTestFile(img);

    core().editing().flipH();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().isSettled();
        },
        10000));
    EXPECT_EQ(m_ui.confirmCalls, 0);
    EXPECT_EQ(readTestFile(img), diskBefore);

    auto edited = std::dynamic_pointer_cast<ImageStatic>(core().directoryModel()->cachedImage(img));
    ASSERT_TRUE(edited && edited->isEdited()) << "flipH left no edited image in memory";
    const QImage shown = *edited->getImage();
    EXPECT_EQ(shown.size(), QSize(16, 8));
    EXPECT_EQ(shown.pixelColor(0, 0), QColor(Qt::blue)); // mirrored: blue moved left
    EXPECT_EQ(shown.pixelColor(15, 0), QColor(Qt::red));

    core().editing().flipV();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().isSettled();
        },
        10000));
    EXPECT_EQ(m_ui.confirmCalls, 0);
    EXPECT_EQ(readTestFile(img), diskBefore); // never asked, never written
    const auto verticallyFlipped = core().directoryModel()->cachedImage(img);
    ASSERT_TRUE(verticallyFlipped && verticallyFlipped->getImage());
    EXPECT_EQ(*verticallyFlipped->getImage(), shown.flipped(Qt::Vertical));
    EXPECT_NE(*verticallyFlipped->getImage(), shown);
}
// resize commits to MEMORY only, so it needs a surface that can show the
// result and a later Ctrl+S. A thumbnail grid shows neither: its default
// keymap omits resize, and the direct command also refuses the folder view.
TEST_F(TestEditSave, resizeBelongsToTheDocumentViewOnly) {
    const QString img = QDir(m_alpha).filePath("rect.png");
    coretest::writeRectImage(img);
    EXPECT_TRUE(core().loadPath(img));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().isSettled();
        },
        10000));
    const auto beforeImage = core().directoryModel()->cachedImage(img);
    ASSERT_TRUE(beforeImage);
    const QSize before = beforeImage->size();
    const int messagesBefore = m_overlays.messageCalls;

    core().enableFolderView();
    EXPECT_EQ(core().viewState().viewMode.value(), MODE_FOLDERVIEW);

    // the key does not exist in the folder view's map: R names nothing,
    // so there is nothing to press and nothing to refuse — no message,
    // and the image is untouched
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_R)), QString());
    EXPECT_EQ(m_overlays.messageCalls, messagesBefore);
    const auto folderImage = core().directoryModel()->cachedImage(img);
    ASSERT_TRUE(folderImage);
    EXPECT_EQ(folderImage->size(), before);

    // and back in the document view the command's own entry point edits —
    // DialogHost::resizeRequested connects straight to it. From the folder
    // view the command itself refuses (folderViewSelectionIsNeverEdited).
    core().toggleFolderView();
    EXPECT_EQ(core().viewState().viewMode.value(), MODE_DOCUMENT);
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_R)), QStringLiteral("resize"));
    core().editing().resize(QSize(4, 4));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            const auto image = core().directoryModel()->cachedImage(img);
            return image && image->size() == QSize(4, 4);
        },
        10000));
    const auto image = core().directoryModel()->cachedImage(img);
    ASSERT_TRUE(image);
    EXPECT_EQ(image->size(), QSize(4, 4));
    EXPECT_EQ(m_ui.confirmCalls, 0); // resize never asks
}

// The crop surface is a seam now (ICropSurface, Deps.crop): a headless
// Core opens its crop surface only after a document is available and
// delegates each subsequent toggle to that surface.
TEST_F(TestEditSave, cropSurfaceTogglesOnlyWithADocument) {
    const QString img = QDir(m_alpha).filePath("rect.png");
    coretest::writeRectImage(img);

    // no image on screen yet: Core's policy refuses to open the surface
    // Its own Core because it needs a crop surface the fixture does not wire.
    coretest::FakeCropSurface crop;
    Core::Deps deps = headlessDeps();
    deps.crop = &crop;
    Core core(deps);
    core.editing().toggleCropPanel();
    EXPECT_EQ(crop.toggleCalls, 0); // the no-image guard, now testable headless

    EXPECT_TRUE(core.loadPath(img));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.isSettled();
        },
        10000));
    core.editing().toggleCropPanel();
    EXPECT_EQ(crop.toggleCalls, 1);
    EXPECT_TRUE(crop.isActive());
    core.editing().toggleCropPanel();
    EXPECT_EQ(crop.toggleCalls, 2);
    EXPECT_TRUE(!crop.isActive());
}

// The edited-image export used to hand every consumer one fixed path,
// tmpDir/image.png: a drag in flight and a clipboard entry from two
// exports shared one file and one of them read the other's pixels. The
// file is now a uniquely-named QTemporaryFile owned by the QMimeData it
// serves — it exists exactly as long as that mime data does, and the
// autoremove takes it away with it.
TEST_F(TestEditSave, theEditedImageExportGetsAUniqueTempFileOwnedByItsMime) {
    const QString img = QDir(m_alpha).filePath("rect.png");
    coretest::writeRectImage(img);
    EXPECT_TRUE(core().loadPath(img));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().isSettled();
        },
        10000));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().directoryModel()->isLoaded(img);
        },
        10000));
    core().editing().rotateLeft();
    ASSERT_TRY_TRUE_TIMEOUT(core().directoryModel()->documents().hasEdit(img) && core().isSettled(), 10000);
    auto image = core().directoryModel()->cachedImage(img);
    ASSERT_TRUE(image);
    EXPECT_TRUE(image->isEdited());

    QMimeData *first = core().transfer().mimeDataForDrag(image);
    QMimeData *second = core().transfer().mimeDataForDrag(image);
    const QString firstPath = QUrl(first->urls().value(0)).toLocalFile();
    const QString secondPath = QUrl(second->urls().value(0)).toLocalFile();
    EXPECT_TRUE(firstPath != secondPath) << "two exports were handed one fixed temp name";
    EXPECT_TRUE(QFile::exists(firstPath));
    EXPECT_TRUE(QFile::exists(secondPath));

    delete first; // the drag machinery does this when the gesture ends
    EXPECT_TRUE(!QFile::exists(firstPath)) << "the temp file outlived its mime data";
    EXPECT_TRUE(QFile::exists(secondPath));
    delete second;
    EXPECT_TRUE(!QFile::exists(secondPath)) << "the temp file outlived its mime data";
}

// Save As on an unedited animation writes a byte copy of its file: there are
// no pixels to encode, and re-encoding one frame would drop the rest. This
// used to live in ImageAnimated::save; when save() left the Image interface
// for ImageStatic alone, the model's cast turned the copy into "Could not
// save file" and no suite noticed, because nothing had pinned it.
TEST_F(TestEditSave, saveAsOnAnUneditedAnimationCopiesTheFileByteForByte) {
    // minimal two-frame GIF89a, the same fixture machinery_tests decodes
    const QByteArray gif =
        QByteArray::fromBase64("R0lGODlhAgACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACw"
                               "AAAAAAgACAAAIBgABCAQQEAAh+QQBCgABACwAAAAAAgACAIEAAP8AAAAAAAAAAAAIBgABCAQ"
                               "QEAA7");
    const QString src = QDir(m_alpha).filePath("anim.gif");
    {
        QFile f(src);
        EXPECT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(gif);
    }
    EXPECT_TRUE(core().loadPath(src));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().isSettled();
        },
        10000));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().directoryModel()->isLoaded(src);
        },
        10000));
    auto image = core().directoryModel()->cachedImage(src);
    ASSERT_NE(image, nullptr);
    EXPECT_EQ(image->type(), DocumentType::ANIMATED);
    EXPECT_TRUE(!image->isEdited());

    const QString dest = QDir(m_base).filePath("copy.gif");
    core().editing().saveCurrentFileAs(dest);
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);

    QFile out(dest);
    EXPECT_TRUE(out.open(QIODevice::ReadOnly)) << "Save As of an animation wrote nothing";
    EXPECT_EQ(out.readAll(), gif);
    QFile orig(src);
    EXPECT_TRUE(orig.open(QIODevice::ReadOnly));
    EXPECT_EQ(orig.readAll(), gif);
}

TEST_F(TestEditSave, aHeadlessCoreDoesNotOpenTheSaveDialog) {
    const QString img = QDir(m_alpha).filePath("a.png");
    writeImage(img);
    EXPECT_TRUE(core().loadPath(img));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().isSettled();
        },
        10000));
    const int errors = m_overlays.errorCalls;
    const int successes = m_overlays.successCalls;

    core().editing().requestSavePath();
    EXPECT_EQ(m_overlays.errorCalls, errors) << "a headless save-as went on to its dialog";
    EXPECT_EQ(m_overlays.successCalls, successes) << "a headless save-as went on to its dialog";
}

// The navigation gate asks one question — does the file on screen carry an
// uncommitted edit? — and an edit only exists as a draft the model holds.
// It used to ask by fetching the whole image: when the file on screen was not
// cached (a fast flight lands on a path whose tier-1 decode is still queued),
// every navigation key paid a synchronous full decode on the UI thread to
// read one flag. The answer must come from the drafts, and still refuse
// when one exists.
TEST_F(TestEditSave, theNavigationGateAsksTheDraftsNotTheDecoder) {
    const QString img = QDir(m_alpha).filePath("gate.png");
    coretest::writeRectImage(img);
    ASSERT_TRUE(core().loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    ASSERT_TRY_TRUE_TIMEOUT(core().directoryModel()->isLoaded(img), 10000);

    // no draft, nothing cached: passing the gate must decode nothing
    core().directoryModel()->unload(img);
    ASSERT_FALSE(core().directoryModel()->isLoaded(img));
    const int before = UiDecodePermit::unpermittedDecodes();
    core().enableFolderView();
    EXPECT_EQ(core().viewState().viewMode.value(), MODE_FOLDERVIEW);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), before)
        << "the navigation gate decoded the file on screen to read isEdited()";

    // a draft, nothing cached: the gate still refuses, and still decodes nothing
    core().toggleFolderView();
    ASSERT_EQ(core().viewState().viewMode.value(), MODE_DOCUMENT);
    ASSERT_EQ(core().currentFilePath(), img);
    core().editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core().directoryModel()->documents().hasEdit(img) && core().isSettled(), 10000);
    const auto draft = core().directoryModel()->cachedImage(img);
    ASSERT_TRUE(draft);
    EXPECT_TRUE(draft->isEdited());
    core().directoryModel()->unload(img);
    const int withDraft = UiDecodePermit::unpermittedDecodes();
    const int messages = m_overlays.messageCalls;
    core().enableFolderView();
    EXPECT_EQ(core().viewState().viewMode.value(), MODE_DOCUMENT) << "the gate let an uncommitted edit leave";
    EXPECT_EQ(m_overlays.messageCalls, messages + 1);
    EXPECT_TRUE(m_overlays.lastMessage.contains(QStringLiteral("Commit or discard")))
        << qPrintable(m_overlays.lastMessage);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), withDraft);
}

// The folder view edits nothing, however the command is reached. Its keymap
// carries no edit binding, and every registered entry checks the actual
// interaction state. The command used to loop over the whole multi-selection: every
// selected file paid a synchronous full decode and two whole-file digests on
// the UI thread, for a transform no thumbnail can show. The Core is windowed
// because only a real grid holds a selection: the headless fixture has none.
TEST_F(TestEditSave, folderViewSelectionIsNeverEdited) {
    const QString dir = uniqueDir("gridedit");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    coretest::writeRectImage(a);
    coretest::writeRectImage(b);

    Core core;
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    core.enableFolderView();
    ASSERT_EQ(core.viewState().viewMode.value(), MODE_FOLDERVIEW);
    core.folderPresenter().selectAndFocus(0);
    ASSERT_TRUE(actionManager->invokeAction(QStringLiteral("gridSelectAll")));
    ASSERT_TRY_EQ_TIMEOUT(Selection::paths(core.selection()).count(), 2, 10000);

    QSignalSpy refused(actionManager, &ActionManager::documentEditRefused);
    EXPECT_FALSE(actionManager->invokeAction(QStringLiteral("flipH")));
    actionManager->action(QStringLiteral("flipH"))->trigger();
    EXPECT_EQ(refused.count(), 2);
    core.editing().resize(QSize(4, 4));
    core.editing().crop(QRect(0, 0, 4, 4));

    for(const QString &path : {a, b}) {
        EXPECT_FALSE(core.directoryModel()->documents().hasEdit(path))
            << qPrintable(path + QStringLiteral(" carries a draft"));
    }
}

// An edit used to decode the file again on the UI thread, whether or not the
// cache already held its full-resolution pixels, and then ran the transform
// there too. Evicting the displayed frame from the cache must keep the UI
// thread free of decodes.
TEST_F(TestEditSave, anEditDecodesNothingOnTheUiThread) {
    const QString img = QDir(uniqueDir("asyncedit")).filePath("rect.png");
    coretest::writeRectImage(img);
    ASSERT_TRUE(core().loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    const auto &model = core().directoryModel();

    // cached: the full-resolution original is already held
    const int cached = UiDecodePermit::unpermittedDecodes();
    ASSERT_TRUE(actionManager->invokeAction(QStringLiteral("flipH")));
    ASSERT_TRY_TRUE_TIMEOUT(model->documents().hasEdit(img) && core().isSettled(), 10000);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), cached) << "an edit of a cached image decoded on the UI thread";
    const auto editedCached = model->cachedImage(img);
    ASSERT_TRUE(editedCached);
    EXPECT_EQ(editedCached->getImage()->pixelColor(0, 0), QColor(Qt::blue));

    // uncached: the displayed original is still available
    core().editing().discardEdits();
    ASSERT_TRY_TRUE_TIMEOUT(!model->documents().hasEdit(img) && core().isSettled(), 10000);
    const auto restored = model->cachedImage(img);
    ASSERT_TRUE(restored && restored->getImage());
    EXPECT_FALSE(restored->isEdited());
    EXPECT_EQ(restored->size(), QSize(16, 8));
    EXPECT_EQ(*restored->getImage(), QImage(img));
    model->unload(img);
    ASSERT_FALSE(model->isLoaded(img));
    const int uncached = UiDecodePermit::unpermittedDecodes();
    actionManager->action(QStringLiteral("flipH"))->trigger();
    ASSERT_TRY_TRUE_TIMEOUT(model->documents().hasEdit(img) && core().isSettled(), 10000);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), uncached)
        << "an edit of an uncached image decoded on the UI thread";
    const auto editedUncached = model->cachedImage(img);
    ASSERT_TRUE(editedUncached);
    EXPECT_EQ(editedUncached->getImage()->pixelColor(0, 0), QColor(Qt::blue));
}

// Keystrokes that arrive while an edit is still computing queue behind it and
// apply in order, each on the previous result: three right rotations are 270
// degrees, never one rotation with two keystrokes swallowed.
TEST_F(TestEditSave, keystrokesQueuedBehindAnEditApplyInOrder) {
    const QString img = QDir(uniqueDir("editorder")).filePath("rect.png");
    coretest::writeRectImage(img);
    const QByteArray diskBefore = readTestFile(img);
    ASSERT_TRUE(core().loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);

    ASSERT_TRUE(actionManager->invokeAction(QStringLiteral("rotateRight")));
    actionManager->action(QStringLiteral("rotateRight"))->trigger();
    ASSERT_TRUE(actionManager->invokeAction(QStringLiteral("rotateRight")));
    ASSERT_TRY_TRUE_TIMEOUT(core().directoryModel()->documents().hasEdit(img) && core().isSettled(), 10000);

    const auto held = core().directoryModel()->cachedImage(img);
    ASSERT_TRUE(held);
    const QImage pixels = *held->getImage();
    EXPECT_EQ(pixels.size(), QSize(8, 16));
    // 270 degrees clockwise is 90 counter-clockwise: the blue right half rises
    EXPECT_EQ(pixels.pixelColor(4, 3), QColor(Qt::blue));
    EXPECT_EQ(pixels.pixelColor(4, 12), QColor(Qt::red));
    EXPECT_EQ(m_ui.confirmCalls, 0);
    EXPECT_EQ(readTestFile(img), diskBefore);
}

// While an edit is in flight the core is not settled, navigation is refused
// with the uncommitted-edit message, and the commands that follow it (discard,
// save) act on the edit once it lands rather than racing it.
TEST_F(TestEditSave, anEditInFlightHoldsNavigationAndSettlesOnlyWhenItLands) {
    const QString dir = uniqueDir("inflight");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    coretest::writeRectImage(a);
    coretest::writeRectImage(b);

    WorkerPool pool(1);
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    Core core(deps);

    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();

    // (1) in flight: unsettled, and navigation refused
    testpool::PoolHold editHold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(editHold.started(), 5000);
    ASSERT_TRUE(core.isSettled()) << "the hold alone unsettled the core: the probe below would be vacuous";
    core.editing().flipH();
    EXPECT_FALSE(core.isSettled()) << "an edit still in flight reported settled";
    ASSERT_TRUE(model->documents().editPending(a));
    ASSERT_FALSE(model->documents().hasEdit(a));
    auto *next = actionManager->action("nextImage");
    QSignalSpy triggers(next, &QAction::triggered);
    EXPECT_FALSE(next->isEnabled());
    const int messages = m_overlays.messageCalls;
    EXPECT_FALSE(actionManager->invokeAction("nextImage"));
    EXPECT_FALSE(actionManager->invokeActionForShortcut("WheelDown"));
    EXPECT_TRUE(triggers.isEmpty());
    EXPECT_EQ(m_overlays.messageCalls, messages);
    core.enableFolderView();
    EXPECT_EQ(core.viewState().viewMode.value(), MODE_DOCUMENT) << "navigation left an edit in flight";
    EXPECT_EQ(m_overlays.messageCalls, messages + 1);
    EXPECT_TRUE(m_overlays.lastMessage.contains(QStringLiteral("Commit or discard")))
        << qPrintable(m_overlays.lastMessage);
    editHold.release();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->documents().hasEdit(a), 10000);
    const auto edited = model->cachedImage(a);
    ASSERT_TRUE(edited);
    EXPECT_EQ(edited->getImage()->pixelColor(0, 0), QColor(Qt::blue));

    EXPECT_FALSE(next->isEnabled()) << "the landed draft still holds navigation";

    // (2) a discard while an edit is in flight drops it too
    testpool::PoolHold discardHold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(discardHold.started(), 5000);
    core.editing().flipH();
    core.editing().discardEdits();
    discardHold.release();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_FALSE(model->documents().hasEdit(a)) << "the in-flight edit landed after the discard";
    EXPECT_TRUE(next->isEnabled());
    ASSERT_TRY_TRUE_TIMEOUT(model->cachedImage(a) != nullptr, 10000);
    const auto original = model->cachedImage(a);
    ASSERT_TRUE(original);
    EXPECT_EQ(original->getImage()->pixelColor(0, 0), QColor(Qt::red));

    // (3) a save while an edit is in flight writes the edit, not the original
    testpool::PoolHold saveHold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(saveHold.started(), 5000);
    core.editing().flipH();
    core.editing().saveCurrentFile();
    saveHold.release();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && !model->documents().hasEdit(a), 10000);
    EXPECT_EQ(QImage(a).pixelColor(0, 0), QColor(Qt::blue)) << "the save wrote the original, not the edit";
    EXPECT_EQ(m_overlays.errorCalls, 0) << qPrintable(m_overlays.lastError);
}

// The editor must retain the displayed pixels and the identity of their source
// together. A stamp check alone can silently authorize overwriting the new file.
enum class SourceRewrite {
    SameStamp,
    ChangedStamp,
    EvictedBeforeEdit
};

class DisplayedImageEdit : public TestEditSave, public ::testing::WithParamInterface<SourceRewrite> {};

TEST_P(DisplayedImageEdit, aRewriteCannotChangeTheEditOrAuthorizeOverwrite) {
    const QString path = QDir(m_alpha).filePath("source.bmp");
    QImage original(16, 8, QImage::Format_RGB32);
    original.fill(Qt::red);
    original.setPixelColor(0, 0, Qt::blue);
    ASSERT_TRUE(original.save(path, "BMP"));
    const QByteArray before = readTestFile(path);
    const auto stamp = QFileInfo(path).lastModified();
    WorkerPool pool(1);
    EngineBridge bridge;
    auto deps = headlessDeps();
    deps.pool = &pool;
    deps.bridge = &bridge;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();
    ASSERT_EQ(m_view.lastImageSize, original.size());
    ASSERT_TRUE(model->isLoaded(path));
    QSignalBlocker notifications(&bridge); // keep the external write ahead of its watcher notice
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    if(GetParam() == SourceRewrite::EvictedBeforeEdit) {
        model->unload(path);
        ASSERT_FALSE(model->isLoaded(path));
    }
    if(GetParam() != SourceRewrite::ChangedStamp)
        core.editing().flipH();

    ASSERT_TRUE(makeImageFile(path, original.size(), "BMP", Qt::green));
    const auto replacementStamp = GetParam() == SourceRewrite::ChangedStamp ? stamp.addSecs(120) : stamp;
    QFile replacement(path);
    ASSERT_TRUE(replacement.open(QIODevice::ReadWrite));
    ASSERT_TRUE(replacement.setFileTime(replacementStamp, QFileDevice::FileModificationTime));
    replacement.close();
    ASSERT_EQ(QFileInfo(path).lastModified(), replacementStamp);
    const QByteArray rewritten = readTestFile(path);
    ASSERT_EQ(rewritten.size(), before.size());
    ASSERT_NE(rewritten, before);

    // Also cover a write already visible to stat() at the keystroke.
    if(GetParam() == SourceRewrite::ChangedStamp)
        core.editing().flipH();
    ASSERT_TRUE(model->documents().editPending(path));
    hold.release();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    ASSERT_TRUE(model->documents().hasEdit(path)) << qPrintable(m_overlays.lastError);
    const auto draft = model->cachedImage(path);
    ASSERT_TRUE(draft && draft->getImage());
    const QImage expected = original.flipped(Qt::Horizontal);
    EXPECT_EQ(*draft->getImage(), expected);

    core.editing().saveCurrentFile();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_TRUE(m_overlays.lastError.contains(QStringLiteral("original changed"))) << qPrintable(m_overlays.lastError);
    EXPECT_EQ(readTestFile(path), rewritten);
    ASSERT_TRUE(model->documents().hasEdit(path));

    const QString recovered = QDir(m_base).filePath("kept.png");
    core.editing().saveCurrentFileAs(recovered);
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_FALSE(model->documents().hasEdit(path));
    EXPECT_EQ(QImage(recovered).convertToFormat(QImage::Format_RGB32), expected);
    EXPECT_EQ(readTestFile(path), rewritten);
}

INSTANTIATE_TEST_SUITE_P(ExternalWriter, DisplayedImageEdit,
                         ::testing::Values(SourceRewrite::SameStamp, SourceRewrite::ChangedStamp,
                                           SourceRewrite::EvictedBeforeEdit));

// The first tier is a screen-sized JPEG. A narrow strip keeps the fixture
// small while the single-pixel detail distinguishes a full decode from an
// enlarged preview. Printing has its own full-pixel path and cannot cover edits.
TEST_F(TestEditSave, croppingAPreviewUsesTheOriginalFullResolutionEvenAfterARewrite) {
    const QString path = QDir(m_alpha).filePath("strip.jpg");
    const QSize screen = captureLoadPolicy().scaledDecodeSize;
    ASSERT_TRUE(screen.isValid());
    QImage strip(screen.width() * 2, 16, QImage::Format_RGB32);
    strip.fill(Qt::white);
    strip.setPixelColor(4, 2, Qt::black);
    ASSERT_TRUE(strip.save(path, "JPEG", 100));
    const QImage expected = QImage(path).copy(4, 2, 30, 10);
    ASSERT_FALSE(expected.isNull());
    ASSERT_LT(expected.pixelColor(0, 0).red(), 10);
    WorkerPool pool(1);
    EngineBridge bridge;
    auto deps = headlessDeps();
    deps.pool = &pool;
    deps.bridge = &bridge;
    Core core(deps);
    const auto &model = core.directoryModel();
    ASSERT_TRUE(model->setDirectory(m_alpha));
    ASSERT_TRY_TRUE_TIMEOUT(model->listing().containsFile(path) && model->listing().isSettled(), 10000);
    model->load(path, true);
    pool.waitForOwner(PoolOwner::Loader);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    ASSERT_TRY_TRUE_TIMEOUT(model->cachedImage(path), 10000);
    ASSERT_TRUE(model->cachedImage(path)->isScaledResult());
    ASSERT_TRUE(core.loadPath(path));
    ASSERT_EQ(m_view.lastImageSize, QSize(screen.width(), 8));
    QSignalBlocker notifications(&bridge);
    const int decodes = UiDecodePermit::unpermittedDecodes();
    core.editing().crop(QRect(2, 1, 15, 5)); // both coordinates and extents are in preview pixels
    ASSERT_TRUE(model->documents().editPending(path));
    core.editing().saveCurrentFile();
    ASSERT_TRUE(makeImageFile(path, strip.size(), "JPEG", Qt::green));
    const QByteArray rewritten = readTestFile(path);
    hold.release();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), decodes);
    EXPECT_EQ(readTestFile(path), rewritten);
    EXPECT_TRUE(m_overlays.lastError.contains(QStringLiteral("original changed"))) << qPrintable(m_overlays.lastError);
    ASSERT_TRUE(model->documents().hasEdit(path));
    const auto draft = model->cachedImage(path);
    ASSERT_TRUE(draft && draft->getImage());
    EXPECT_EQ(*draft->getImage(), expected);
}

// Saving without an edit has no draft from which to obtain a source digest.
TEST_F(TestEditSave, anUneditedSaveCannotOverwriteAnExternalRewrite) {
    const QString path = coretest::writeRectImage(QDir(m_alpha).filePath("original.png"));
    ASSERT_TRUE(core().loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    ASSERT_TRUE(makeImageFile(path, QSize(16, 8), "PNG", Qt::green));
    const QByteArray rewritten = readTestFile(path);
    core().editing().saveCurrentFile();
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    EXPECT_TRUE(m_overlays.lastError.contains(QStringLiteral("original changed"))) << qPrintable(m_overlays.lastError);
    EXPECT_EQ(readTestFile(path), rewritten);
}

// A held pool makes this a scheduling contract, not a large-image timing test.
// An unedited save must hold navigation too, even without a prompt.
TEST_F(TestEditSave, aSaveInFlightKeepsTheUiResponsiveAndDeniesNavigation) {
    const QString dir = uniqueDir("saveflight");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    coretest::writeRectImage(a);
    coretest::writeRectImage(b);

    WorkerPool pool(1);
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();

    for(const bool edited : {false, true}) {
        if(edited) {
            core.editing().flipH();
            ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->documents().hasEdit(a), 10000);
        }
        testpool::PoolHold hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
        ASSERT_TRUE(core.isSettled());
        const QByteArray before = readTestFile(a);
        const int decodes = UiDecodePermit::unpermittedDecodes();
        const int successes = m_overlays.successCalls;
        bool uiTurn = false;
        QTimer::singleShot(0, &core, [&] {
            uiTurn = true;
        });

        core.editing().saveCurrentFile();
        EXPECT_FALSE(actionManager->action("open")->isEnabled());
        EXPECT_TRUE(model->documents().savePending(a));
        EXPECT_TRUE(m_overlays.saving);
        EXPECT_FALSE(core.isSettled());
        ASSERT_TRY_TRUE_TIMEOUT(uiTurn, 5000);
        EXPECT_EQ(readTestFile(a), before) << "saving bypassed the held worker";
        core.loadPath(b);
        EXPECT_EQ(core.currentFilePath(), a);
        core.enableFolderView();
        EXPECT_EQ(core.viewState().viewMode.value(), MODE_DOCUMENT);
        EXPECT_TRUE(m_overlays.lastMessage.contains(QStringLiteral("Saving")));
        EXPECT_EQ(m_overlays.successCalls, successes);

        hold.release();
        pool.waitForOwner(PoolOwner::Saver);
        // The worker's report is queued, not yet applied by this UI thread.
        EXPECT_TRUE(model->documents().savePending(a));
        EXPECT_TRUE(m_overlays.saving);
        EXPECT_FALSE(core.isSettled());
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && !m_overlays.saving, 10000);
        EXPECT_TRUE(actionManager->action("open")->isEnabled());
        EXPECT_EQ(m_overlays.successCalls, successes + 1);
        EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), decodes) << "save or redisplay decoded on the UI thread";
        EXPECT_FALSE(model->documents().hasEdit(a));
        const auto savedImage = model->cachedImage(a);
        ASSERT_TRUE(savedImage);
        EXPECT_FALSE(savedImage->isScaledResult());
        EXPECT_EQ(savedImage->getImage()->pixelColor(0, 0), edited ? QColor(Qt::blue) : QColor(Qt::red));
    }
    EXPECT_EQ(m_overlays.errorCalls, 0) << qPrintable(m_overlays.lastError);
}

TEST_F(TestEditSave, anEditQueuedDuringSaveSurvivesTheSaveCompletion) {
    const QString img = QDir(uniqueDir("saveedit")).filePath("rect.png");
    coretest::writeRectImage(img);
    WorkerPool pool(1);
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();
    core.editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->documents().hasEdit(img), 10000);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    const int decodes = UiDecodePermit::unpermittedDecodes();
    core.editing().saveCurrentFile();
    ASSERT_TRUE(model->documents().savePending(img));
    core.editing().flipH();
    hold.release();

    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->documents().hasEdit(img), 10000);
    EXPECT_EQ(QImage(img).pixelColor(0, 0), QColor(Qt::blue)) << "the later edit leaked into the first save";
    const auto edited = model->cachedImage(img);
    ASSERT_TRUE(edited);
    EXPECT_EQ(edited->getImage()->pixelColor(0, 0), QColor(Qt::red));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), decodes);
    EXPECT_EQ(m_overlays.errorCalls, 0) << qPrintable(m_overlays.lastError);
}

TEST_F(TestEditSave, saveAsDoesNotDiscardAnEditQueuedDuringItsSave) {
    const QString dir = uniqueDir("saveasedit");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    coretest::writeRectImage(a);
    coretest::writeRectImage(b);
    WorkerPool pool(1);
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();
    core.editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->documents().hasEdit(a), 10000);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    core.editing().saveCurrentFileAs(b);
    ASSERT_TRUE(model->documents().savePending(a));
    core.editing().rotateRight();
    hold.release();

    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->documents().hasEdit(a), 10000);
    EXPECT_EQ(core.currentFilePath(), a) << "Save As navigated away from a later queued edit";
    EXPECT_EQ(QImage(b).pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(QImage(a).pixelColor(0, 0), QColor(Qt::red));
    const auto edited = model->cachedImage(a);
    ASSERT_TRUE(edited);
    EXPECT_EQ(edited->size(), QSize(8, 16));
    EXPECT_EQ(m_overlays.errorCalls, 0) << qPrintable(m_overlays.lastError);
}

TEST_F(TestEditSave, savesEditsAndDiscardQueuedDuringSaveStayInOrder) {
    const QString img = QDir(uniqueDir("saveorder")).filePath("rect.png");
    coretest::writeRectImage(img);
    WorkerPool pool(1);
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();
    core.editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->documents().hasEdit(img), 10000);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    const int decodes = UiDecodePermit::unpermittedDecodes();
    core.editing().saveCurrentFile();
    core.editing().saveCurrentFile();
    core.editing().flipH();
    core.editing().saveCurrentFile();
    core.editing().discardEdits();
    hold.release();

    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_overlays.successCalls == 3, 10000);
    EXPECT_FALSE(model->documents().hasEdit(img));
    EXPECT_FALSE(m_overlays.saving);
    EXPECT_EQ(QImage(img).pixelColor(0, 0), QColor(Qt::red));
    const auto original = model->cachedImage(img);
    ASSERT_TRUE(original);
    EXPECT_EQ(original->getImage()->pixelColor(0, 0), QColor(Qt::red));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), decodes);
    EXPECT_EQ(m_overlays.errorCalls, 0) << qPrintable(m_overlays.lastError);
}

// A continuation may enqueue an undo before its first transform. The undo
// already makes the FIFO non-empty, so observing editImage alone misses
// the transition. A lone synchronous undo must also restore navigation.
TEST_F(TestEditSave, navigationTracksReentrantWorkUntilTheQueueDrains) {
    const QString path = QDir(m_alpha).filePath("nested.png");
    coretest::writeRectImage(path);
    ASSERT_TRUE(core().loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    auto &docs = core().directoryModel()->documents();
    auto *next = actionManager->action("nextImage");
    ASSERT_TRUE(next->isEnabled());
    docs.afterEdits(path, [&] {
        docs.undoEdit(path);
        EXPECT_TRUE(docs.editPending(path));
        EXPECT_FALSE(next->isEnabled());
    });
    ASSERT_FALSE(docs.editPending(path));
    ASSERT_TRUE(next->isEnabled());
    docs.afterEdits(path, [&] {
        docs.undoEdit(path);
        core().editing().flipH();
        EXPECT_FALSE(next->isEnabled());
    });
    ASSERT_TRUE(docs.editPending(path));
    EXPECT_FALSE(next->isEnabled());
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled() && docs.hasEdit(path), 10000);
    EXPECT_FALSE(next->isEnabled());
    core().editing().discardEdits();
    EXPECT_TRUE(next->isEnabled());
}

// A failed first edit emits no image update. An undo back to the original
// has no save completion. Both must release the same projected action.
TEST_F(TestEditSave, failedFirstEditAndUndoToOriginalRestoreNavigation) {
    const QString path = QDir(m_alpha).filePath("failure.png");
    coretest::writeRectImage(path);
    ASSERT_TRUE(core().loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    auto &docs = core().directoryModel()->documents();
    auto *next = actionManager->action("nextImage");
    ASSERT_TRUE(docs.editImage(path, [](const auto &) {
        return std::unique_ptr<const QImage>();
    }));
    EXPECT_FALSE(next->isEnabled());
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    EXPECT_TRUE(next->isEnabled());
    core().editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled() && docs.hasEdit(path), 10000);
    EXPECT_FALSE(next->isEnabled());
    core().editing().undoEdit();
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled() && !docs.hasEdit(path), 10000);
    EXPECT_TRUE(next->isEnabled());
}

TEST_F(TestEditSave, queuedUndoRespectsFailedEditsAndTheSaveBoundary) {
    const QString path = QDir(m_alpha).filePath("undo.png");
    coretest::writeRectImage(path);
    WorkerPool pool(1);
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto &docs = core.directoryModel()->documents();
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    core.editing().flipH();
    core.editing().rotateRight();
    core.editing().undoEdit();
    ASSERT_TRUE(docs.editImage(path, [](const auto &) {
        return std::unique_ptr<const QImage>();
    }));
    core.editing().undoEdit();
    hold.release();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(m_overlays.errorCalls, 1);
    ASSERT_TRUE(docs.hasEdit(path));
    const auto edited = core.directoryModel()->cachedImage(path)->getImage();
    EXPECT_EQ(edited->size(), QSize(16, 8));
    EXPECT_EQ(edited->pixelColor(0, 0), QColor(Qt::blue));
    core.editing().saveCurrentFile();
    core.editing().undoEdit();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_FALSE(docs.hasEdit(path));
    EXPECT_EQ(QImage(path).pixelColor(0, 0), QColor(Qt::blue));
}

TEST_F(TestEditSave, undoStopsAtTruncatedHistoryWithoutDiscardingTheDraft) {
    const QString path = QDir(m_alpha).filePath("history.png");
    coretest::writeRectImage(path);
    ASSERT_TRUE(core().loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    auto &docs = core().directoryModel()->documents();
    QSignalSpy limit(&docs, &DocumentOperations::undoLimitReached);
    for(int i = 0; i < 35; ++i)
        core().editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    for(int i = 0; i < 33; ++i)
        core().editing().undoEdit();
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    EXPECT_EQ(limit.count(), 1);
    EXPECT_TRUE(docs.hasEdit(path));
    EXPECT_EQ(core().directoryModel()->cachedImage(path)->getImage()->pixelColor(0, 0), QColor(Qt::blue));
    core().editing().discardEdits();
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    EXPECT_FALSE(docs.hasEdit(path));
    EXPECT_EQ(core().directoryModel()->cachedImage(path)->getImage()->pixelColor(0, 0), QColor(Qt::red));
}

// The continuation test below supplies a new edit after failure. Without one,
// the queued save would otherwise fall back to writing the unedited original.
TEST_F(TestEditSave, aFailedFirstEditCannotSaveTheUneditedImageInItsPlace) {
    const QString path = coretest::writeRectImage(QDir(m_alpha).filePath("source.png"));
    const QString output = QDir(m_base).filePath("edited.png");
    ASSERT_TRUE(core().loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    auto &documents = core().directoryModel()->documents();
    std::optional<DocumentOperations::SaveResult> result;
    ASSERT_TRUE(documents.editImage(path, [](const auto &) {
        return std::unique_ptr<const QImage>();
    }));
    ASSERT_TRUE(documents.editPending(path));
    documents.saveFile(path, output, [&](auto saved) {
        result = saved;
    });
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled() && result.has_value(), 10000);
    EXPECT_EQ(*result, DocumentOperations::SaveResult::Failed);
    EXPECT_FALSE(QFileInfo::exists(output));
}

TEST_F(TestEditSave, aFailedEditDropsOldKeystrokesButKeepsContinuationWorkBeforeSaveAndPixels) {
    const QString img = QDir(uniqueDir("failededitqueue")).filePath("rect.png");
    coretest::writeRectImage(img);
    const QImage expected = QImage(img).flipped(Qt::Horizontal).convertToFormat(QImage::Format_ARGB32);
    auto obsoleteRuns = std::make_shared<std::atomic_int>(0);
    auto validRuns = std::make_shared<std::atomic_int>(0);
    WorkerPool pool(1);
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();
    QObject receiver;
    QStringList order;
    std::optional<DocumentOperations::SaveResult> saved;
    std::optional<DocumentOperations::PixelResult> pixels;
    QSignalSpy failures(&model->documents(), &DocumentOperations::editFailed);
    QObject::connect(&model->documents(), &DocumentOperations::editFailed, &receiver, [&](const QString &path) {
        EXPECT_EQ(path, img);
        order.append("failed");
    });
    QObject::connect(&model->documents(), &DocumentOperations::imageUpdated, &receiver, [&](const QString &path) {
        if(path == img && model->documents().hasEdit(img))
            order.append("edit");
    });
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    const int decodes = UiDecodePermit::unpermittedDecodes();

    ASSERT_TRUE(model->documents().editImage(img, [](std::shared_ptr<const QImage>) {
        return std::unique_ptr<const QImage>();
    }));
    ASSERT_TRUE(model->documents().editImage(img, [obsoleteRuns](std::shared_ptr<const QImage> source) {
        ++*obsoleteRuns;
        QImage edited = *source;
        edited.fill(Qt::yellow);
        return std::make_unique<const QImage>(std::move(edited));
    }));
    model->documents().afterEdits(img, [&] {
        order.append("continuation");
        EXPECT_EQ(failures.count(), 1);
        // This new keystroke belongs here, before the save already in the FIFO.
        EXPECT_TRUE(model->documents().editImage(img, [validRuns](std::shared_ptr<const QImage> source) {
            ++*validRuns;
            return std::make_unique<const QImage>(source->flipped(Qt::Horizontal));
        }));
    });
    model->documents().saveFile(img, img, [&](DocumentOperations::SaveResult result) {
        EXPECT_FALSE(pixels.has_value());
        EXPECT_EQ(validRuns->load(), 1);
        saved = result;
        order.append("save");
    });
    model->documents().requestFullPixels(img, &receiver, [&](DocumentOperations::PixelResult result) {
        ASSERT_TRUE(saved.has_value());
        EXPECT_EQ(*saved, DocumentOperations::SaveResult::Saved);
        pixels = std::move(result);
        order.append("pixels");
    });
    EXPECT_TRUE(model->documents().editPending(img));
    EXPECT_TRUE(model->documents().pixelsBusy());
    EXPECT_TRUE(order.isEmpty());
    hold.release();

    ASSERT_TRY_TRUE_TIMEOUT(pixels.has_value() && !model->documents().editBusy() && !model->documents().pixelsBusy() &&
                                !model->loaderBusy(),
                            10000);
    EXPECT_EQ(failures.count(), 1);
    EXPECT_EQ(obsoleteRuns->load(), 0);
    EXPECT_EQ(validRuns->load(), 1);
    EXPECT_EQ(order, (QStringList{"failed", "continuation", "edit", "save", "pixels"}));
    ASSERT_TRUE(saved.has_value());
    EXPECT_EQ(*saved, DocumentOperations::SaveResult::Saved);
    EXPECT_FALSE(model->documents().hasEdit(img));
    EXPECT_EQ(QImage(img).convertToFormat(QImage::Format_ARGB32), expected);
    EXPECT_EQ(pixels->state, FullPixelsJob::State::Ready);
    EXPECT_FALSE(pixels->edited);
    ASSERT_NE(pixels->pixels, nullptr);
    EXPECT_EQ(pixels->pixels->convertToFormat(QImage::Format_ARGB32), expected);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), decodes);
}

TEST_F(TestEditSave, aFailedSaveKeepsItsDraftAndCanBeRetried) {
    const QString img = QDir(uniqueDir("savefailure")).filePath("rect.png");
    coretest::writeRectImage(img);
    ASSERT_TRUE(core().loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    const auto &model = core().directoryModel();
    core().editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled() && model->documents().hasEdit(img), 10000);
    const QByteArray original = readTestFile(img);
    const int decodes = UiDecodePermit::unpermittedDecodes();
    core().editing().saveCurrentFileAs(QDir(m_base).filePath("missing/out.png"));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled() && m_overlays.errorCalls == 1, 10000);
    EXPECT_TRUE(model->documents().hasEdit(img));
    EXPECT_FALSE(m_overlays.saving);
    EXPECT_EQ(readTestFile(img), original);
    const auto draft = model->cachedImage(img);
    ASSERT_TRUE(draft);
    EXPECT_EQ(draft->getImage()->pixelColor(0, 0), QColor(Qt::blue));

    core().editing().saveCurrentFile();
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled() && !model->documents().hasEdit(img), 10000);
    EXPECT_EQ(QImage(img).pixelColor(0, 0), QColor(Qt::blue));
    const auto saved = model->cachedImage(img);
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->getImage()->pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), decodes);
    EXPECT_EQ(m_overlays.successCalls, 1);
}

TEST_F(TestEditSave, editedSavesKeepMetadataOnUnicodePaths) {
#ifndef USE_EXIV2
    GTEST_SKIP() << "built without Exiv2: the metadata path is compiled out";
#else
    const QString dir = uniqueDir(QStringLiteral("保存目录"));
    const QString fixture = QDir(m_base).filePath("metadata-fixture.jpg");
    const QString source = QDir(dir).filePath(QStringLiteral("原图.jpg"));
    const QString copy = QDir(dir).filePath(QStringLiteral("另存.jpg"));
    QImage original(32, 16, QImage::Format_RGB32);
    original.fill(Qt::red);
    for(int y = 0; y < original.height(); ++y)
        for(int x = original.width() / 2; x < original.width(); ++x)
            original.setPixelColor(x, y, Qt::blue);
    ASSERT_TRUE(original.save(fixture, "JPEG", 95));
    {
        // Only fixture authoring uses Exiv2's filename API. Both real save
        // paths and the read-back below must work without its narrow paths.
        auto metadata = Exiv2::ImageFactory::open(fixture.toStdString());
        ASSERT_NE(metadata.get(), nullptr);
        metadata->readMetadata();
        metadata->exifData()["Exif.Image.Make"] = "Save Snapshot Camera";
        metadata->exifData()["Exif.Image.Orientation"] = uint16_t(6);
        metadata->exifData()["Exif.GPSInfo.GPSLatitude"] = "31/1 11/1 60/1";
        metadata->xmpData()["Xmp.dc.subject"] = "holiday";
        metadata->xmpData()["Xmp.tiff.Orientation"] = 6;
        metadata->iptcData()["Iptc.Application2.Keywords"] = "beach";
        metadata->writeMetadata();
    }
    ASSERT_TRUE(QFile::rename(fixture, source));
    WorkerPool pool(1);
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(source));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();
    for(const bool saveAs : {false, true}) {
        SCOPED_TRACE(saveAs ? "Save As" : "overwrite");
        core.editing().flipH();
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->documents().hasEdit(source), 10000);
        const auto draft = model->cachedImage(source);
        ASSERT_NE(draft, nullptr);
        const auto pixels = draft->getImage();
        ASSERT_NE(pixels, nullptr);
        QByteArray expectedBytes;
        QBuffer expectedBuffer(&expectedBytes);
        ASSERT_TRUE(expectedBuffer.open(QIODevice::WriteOnly));
        ASSERT_TRUE(pixels->save(&expectedBuffer, "JPEG", settings->JPEGSaveQuality()));
        const QImage expected = QImage::fromData(expectedBytes);
        ASSERT_FALSE(expected.isNull());
        const QByteArray sourceBefore = readTestFile(source);
        const int successes = m_overlays.successCalls;
        const int decodes = UiDecodePermit::unpermittedDecodes();
        if(saveAs)
            core.editing().saveCurrentFileAs(copy);
        else
            core.editing().saveCurrentFile();
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_overlays.successCalls == successes + 1, 10000);
        EXPECT_FALSE(model->documents().hasEdit(source));
        EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), decodes);
        const QString output = saveAs ? copy : source;
        EXPECT_EQ(QImage(output), expected);
        if(saveAs) {
            EXPECT_EQ(readTestFile(source), sourceBefore);
        }
        const QByteArray bytes = readTestFile(output);
        auto metadata =
            Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(bytes.constData()), bytes.size());
        ASSERT_NE(metadata.get(), nullptr);
        metadata->readMetadata();
        const auto &exif = metadata->exifData();
        const auto make = exif.findKey(Exiv2::ExifKey("Exif.Image.Make"));
        ASSERT_NE(make, exif.end()) << "saving stripped the camera metadata";
        EXPECT_EQ(make->toString(), "Save Snapshot Camera");
        EXPECT_NE(exif.findKey(Exiv2::ExifKey("Exif.GPSInfo.GPSLatitude")), exif.end());
        const auto orientation = exif.findKey(Exiv2::ExifKey("Exif.Image.Orientation"));
        ASSERT_NE(orientation, exif.end());
        EXPECT_EQ(orientation->toString(), "1");
        const auto &xmp = metadata->xmpData();
        const auto subject = xmp.findKey(Exiv2::XmpKey("Xmp.dc.subject"));
        ASSERT_NE(subject, xmp.end());
        EXPECT_EQ(subject->toString(), "holiday");
        const auto xmpOrientation = xmp.findKey(Exiv2::XmpKey("Xmp.tiff.Orientation"));
        ASSERT_NE(xmpOrientation, xmp.end());
        EXPECT_EQ(xmpOrientation->toString(), "1");
        const auto &iptc = metadata->iptcData();
        const auto keywords = iptc.findKey(Exiv2::IptcKey("Iptc.Application2.Keywords"));
        ASSERT_NE(keywords, iptc.end());
        EXPECT_EQ(keywords->toString(), "beach");
    }
    EXPECT_EQ(m_overlays.errorCalls, 0) << qPrintable(m_overlays.lastError);
#endif
}

TEST_F(TestEditSave, aSourceRewriteBeforeSaveRunsKeepsTheDraftForANewPng) {
    const QString dir = uniqueDir("saveconflict");
    const QString img = QDir(dir).filePath("rect.png");
    const QString existing = QDir(dir).filePath("existing.png");
    coretest::writeRectImage(img);
    coretest::writeRectImage(existing);
    WorkerPool pool(1);
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();
    core.editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->documents().hasEdit(img), 10000);
    const int decodes = UiDecodePermit::unpermittedDecodes();
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    core.editing().saveCurrentFile();
    ASSERT_TRUE(model->documents().savePending(img));
    QImage replacement(4, 2, QImage::Format_RGB32);
    replacement.fill(Qt::green);
    ASSERT_TRUE(replacement.save(img, "png"));
    const QByteArray rewritten = readTestFile(img);
    hold.release();

    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_overlays.errorCalls == 1, 10000);
    EXPECT_TRUE(model->documents().hasEdit(img));
    EXPECT_FALSE(m_overlays.saving);
    EXPECT_EQ(readTestFile(img), rewritten);
    EXPECT_TRUE(m_overlays.lastError.contains(QStringLiteral("original changed")));
    const QByteArray existingBefore = readTestFile(existing);
    core.editing().saveCurrentFileAs(existing);
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_overlays.errorCalls == 2, 10000);
    EXPECT_TRUE(model->documents().hasEdit(img));
    EXPECT_EQ(readTestFile(existing), existingBefore);

    const QString recovered = QDir(m_base).filePath("kept.png");
    core.editing().saveCurrentFileAs(recovered);
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && !model->documents().hasEdit(img), 10000);
    EXPECT_EQ(QImage(recovered).pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(readTestFile(img), rewritten);
    const auto image = model->cachedImage(img);
    ASSERT_TRUE(image);
    EXPECT_EQ(image->getImage()->pixelColor(0, 0), QColor(Qt::green));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), decodes);
}

// Reports from decodes submitted before a save can still be queued when the
// save's own full-quality reload starts. Only that reload may free the file.
TEST_F(TestEditSave, aSaveRedisplayIgnoresOlderLoaderDeliveries) {
    const QString img = QDir(uniqueDir("savereload")).filePath("rect.png");
    coretest::writeRectImage(img);
    WorkerPool pool(1);
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();
    const auto oldFrame = model->cachedImage(img);
    ASSERT_TRUE(oldFrame);
    core.editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->documents().hasEdit(img), 10000);
    bool injected = false;
    QObject::connect(&model->documents(), &DocumentOperations::imageUpdated, &core, [&](const QString &path) {
        if(injected || path != img || !model->documents().savePending(img) || model->documents().hasEdit(img))
            return;
        injected = true;
        // Two older deliveries also exercise the loader's bounded stale retry:
        // a path/stamp alone must not let either settle this save's reload.
        for(int delivery = 0; delivery < 2; ++delivery)
            EXPECT_TRUE(QMetaObject::invokeMethod(model.get(), "onImageReady", Qt::DirectConnection,
                                                  Q_ARG(std::shared_ptr<Image>, oldFrame), Q_ARG(QString, img),
                                                  Q_ARG(bool, false)));
    });
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    core.editing().saveCurrentFile();
    core.editing().saveCurrentFile();
    hold.release();

    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_overlays.successCalls == 2, 10000);
    EXPECT_TRUE(injected);
    EXPECT_FALSE(model->documents().hasEdit(img));
    EXPECT_EQ(QImage(img).pixelColor(0, 0), QColor(Qt::blue)) << "an older decode supplied the second save's pixels";
    const auto saved = model->cachedImage(img);
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->getImage()->pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(m_overlays.errorCalls, 0) << qPrintable(m_overlays.lastError);
}

TEST_F(TestEditSave, aSaveReloadSurvivesLoaderWindowPruning) {
    const QString dir = uniqueDir("savereloadwindow");
    const QString img = QDir(dir).filePath("a.png");
    const QString other = QDir(dir).filePath("b.png");
    coretest::writeRectImage(img);
    coretest::writeRectImage(other);
    WorkerPool pool(1);
    Loader loader(pool);
    testpool::PoolHold hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    bool delivered = false;
    const auto policy = captureLoadPolicy();
    loader.reloadAsync(img, false, policy, [&](auto image, const QString &path, bool scaled) {
        delivered = true;
        EXPECT_EQ(path, img);
        EXPECT_FALSE(scaled);
        ASSERT_TRUE(image && *image);
        EXPECT_EQ((*image)->getImage()->pixelColor(0, 0), QColor(Qt::red));
    });
    EXPECT_TRUE(loader.isLoading(img));
    // Internal convergence may change the window even though user navigation
    // is gated. A required save continuation is not a disposable preload.
    loader.loadWindow(other, QSet<QString>{other}, policy, true);
    EXPECT_TRUE(loader.isLoading(img));
    hold.release();
    ASSERT_TRY_TRUE_TIMEOUT(delivered && !loader.isBusy(), 10000);
}

// Exercise real edits and directory transitions. Once detached, the model is
// the only owner that can supply the edited pixels, even if the file is gone.
class TestDetachedEdit : public TestEditSave {
  protected:
    WorkerPool m_pool{1};
    EngineBridge m_bridge;
    DirectoryModel m_model{m_pool, m_bridge};
    DocumentOperations &m_documents = m_model.documents();
    QString m_source;
    QUuid m_id;
    QImage m_expected;

    void SetUp() override {
        TestEditSave::SetUp();
        m_source = coretest::writeRectImage(QDir(m_alpha).filePath("source.png"));
        m_expected = QImage(m_source).flipped(Qt::Horizontal);
        ASSERT_TRUE(m_model.setDirectory(m_alpha));
        ASSERT_TRY_TRUE_TIMEOUT(m_model.listing().containsFile(m_source) && m_model.listing().isSettled(), 10000);
        ASSERT_TRUE(m_documents.editImage(m_source, [](const auto &input) {
            return std::make_unique<const QImage>(input->flipped(Qt::Horizontal));
        }));
        ASSERT_TRY_TRUE_TIMEOUT(m_documents.hasEdit(m_source) && !m_documents.editBusy(), 10000);
        ASSERT_TRUE(m_documents.detachedEdits().isEmpty());
        ASSERT_TRUE(m_model.setDirectory(uniqueDir("other")));
        ASSERT_TRY_TRUE_TIMEOUT(m_model.listing().isSettled() && m_documents.detachedEdits().size() == 1, 10000);
        m_id = m_documents.detachedEdits().constFirst().id;
        ASSERT_FALSE(m_id.isNull());
        ASSERT_TRUE(QFile::remove(m_source));
    }
};

TEST_F(TestDetachedEdit, exportOwnsTheEditThroughItsQueuedGuiDelivery) {
    const QString destination = QDir(m_base).filePath("kept.png");
    const QString duplicate = QDir(m_base).filePath("duplicate.png");
    testpool::PoolHold hold(m_pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started(), 5000);
    QObject receiver;
    QList<bool> results;
    m_documents.exportDetachedEdit(m_id, destination, &receiver, [&](bool success) {
        results.append(success);
        EXPECT_FALSE(m_documents.exportBusy());
    });
    ASSERT_TRUE(m_documents.exportBusy());
    EXPECT_FALSE(m_documents.discardDetachedEdit(m_id));
    std::optional<bool> second;
    m_documents.exportDetachedEdit(m_id, duplicate, &receiver, [&](bool success) {
        second = success;
    });
    EXPECT_FALSE(second.has_value());
    ASSERT_TRY_TRUE_TIMEOUT(second.has_value(), 5000);
    EXPECT_FALSE(*second);
    EXPECT_FALSE(QFileInfo::exists(destination));
    hold.release();
    m_pool.waitForOwner(PoolOwner::Export);
    // The PNG is published. The UI has yet to consume the queued result.
    EXPECT_TRUE(QFileInfo::exists(destination));
    EXPECT_TRUE(m_documents.exportBusy());
    EXPECT_FALSE(m_documents.discardDetachedEdit(m_id));
    EXPECT_TRUE(results.isEmpty());
    ASSERT_TRY_EQ_TIMEOUT(results.size(), 1, 10000);
    EXPECT_TRUE(results.constFirst());
    EXPECT_TRUE(m_documents.detachedEdits().isEmpty());
    EXPECT_EQ(QImage(destination), m_expected);
    EXPECT_FALSE(QFileInfo::exists(duplicate));
}

TEST_F(TestDetachedEdit, aFailedExportRetainsTheEditAndCanRetryFromItsCallback) {
    const QString existing = coretest::writeRectImage(QDir(m_base).filePath("existing.png"));
    const QString retry = QDir(m_base).filePath("retry.png");
    const QByteArray original = readTestFile(existing);
    QObject receiver;
    QList<bool> results;
    m_documents.exportDetachedEdit(m_id, existing, &receiver, [&](bool success) {
        results.append(success);
        EXPECT_FALSE(m_documents.exportBusy());
        const auto remaining = m_documents.detachedEdits();
        ASSERT_EQ(remaining.size(), 1);
        EXPECT_EQ(remaining.constFirst().id, m_id);
        m_documents.exportDetachedEdit(m_id, retry, &receiver, [&](bool retried) {
            results.append(retried);
            EXPECT_FALSE(m_documents.exportBusy());
        });
        EXPECT_TRUE(m_documents.exportBusy());
    });
    ASSERT_TRY_EQ_TIMEOUT(results.size(), 2, 10000);
    EXPECT_EQ(results, (QList<bool>{false, true}));
    EXPECT_EQ(readTestFile(existing), original);
    EXPECT_EQ(QImage(retry), m_expected);
    EXPECT_TRUE(m_documents.detachedEdits().isEmpty());
}

TEST_F(TestDetachedEdit, exportOutlivesItsReceiverAndStillConsumesTheEdit) {
    const QString destination = QDir(m_base).filePath("receiver-gone.png");
    auto receiver = std::make_unique<QObject>();
    int callbacks = 0;
    m_documents.exportDetachedEdit(m_id, destination, receiver.get(), [&](bool) {
        ++callbacks;
    });
    receiver.reset();
    m_pool.waitForOwner(PoolOwner::Export);
    EXPECT_TRUE(m_documents.exportBusy());
    ASSERT_TRY_TRUE_TIMEOUT(!m_documents.exportBusy(), 10000);
    EXPECT_EQ(callbacks, 0);
    EXPECT_EQ(QImage(destination), m_expected);
    EXPECT_TRUE(m_documents.detachedEdits().isEmpty());
}

TEST_F(TestDetachedEdit, exportingADetachedSnapshotPreservesANewerLiveEditOfTheSamePath) {
    const QString destination = QDir(m_base).filePath("old-snapshot.png");
    ASSERT_TRUE(makeImageFile(m_source, QSize(5, 3), "PNG", Qt::yellow));
    const QByteArray original = readTestFile(m_source);
    ASSERT_TRUE(m_model.setDirectory(m_alpha));
    ASSERT_TRY_TRUE_TIMEOUT(m_model.listing().containsFile(m_source) && m_model.listing().isSettled(), 10000);
    EXPECT_FALSE(m_documents.hasEdit(m_source));
    ASSERT_TRUE(m_documents.editImage(m_source, [](const auto &input) {
        auto edited = std::make_unique<QImage>(*input);
        edited->fill(Qt::green);
        return edited;
    }));
    // Queue the new edit's GUI landing before the export report. Neither
    // worker wait pumps events, so the export captures the old snapshot.
    m_pool.waitForOwner(PoolOwner::Editor);
    EXPECT_TRUE(m_documents.editBusy());
    EXPECT_FALSE(m_documents.hasEdit(m_source));
    QObject receiver;
    std::optional<bool> result;
    m_documents.exportDetachedEdit(m_id, destination, &receiver, [&](bool success) {
        result = success;
        EXPECT_TRUE(m_documents.hasEdit(m_source));
    });
    m_pool.waitForOwner(PoolOwner::Export);
    EXPECT_FALSE(result.has_value());
    ASSERT_TRY_TRUE_TIMEOUT(result.has_value(), 10000);
    EXPECT_TRUE(*result);
    EXPECT_EQ(QImage(destination), m_expected);
    EXPECT_TRUE(m_documents.detachedEdits().isEmpty());
    ASSERT_TRUE(m_documents.hasEdit(m_source));
    const auto live = m_model.cachedImage(m_source);
    ASSERT_TRUE(live && live->isEdited());
    EXPECT_EQ(live->getImage()->pixelColor(0, 0), QColor(Qt::green));
    EXPECT_EQ(readTestFile(m_source), original);
}
