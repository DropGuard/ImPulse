#include "gtest_qt.h"
#include <utility>
#include <QSignalSpy>
#include <QApplication>
#include <QFile>
#include <QThread>
#include <QTimer>
#include <atomic>
#include <QBuffer>

#ifdef USE_EXIV2
#include <exiv2/exiv2.hpp>
#endif

#include "core_test_helpers.h"
#include "testhelpers.h"
#include "core.h"
#include "settings.h"
#include "sharedresources.h"
#include "components/actionmanager/actionmanager.h"
#include "components/scriptmanager/scriptmanager.h"
#include "utils/inputmap.h"
#include "utils/imagefactory.h"
#include "gui/dialogs/settingsdialog.h"

class TestEditSave : public ::testing::Test {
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

    // A headless Core over the three fakes, built on first use — see
    // core_fileops_tests for why it is lazy.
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
        m_base = QDir(m_home.path()).filePath("editsave");
        m_alpha = QDir(m_base).filePath("alpha");
        EXPECT_TRUE(QDir().mkpath(m_alpha));
        EXPECT_TRUE(QDir().mkpath(m_base));
    }
};

// The no-extra-arguments instantiation of Core::edit_template is the one
// flipH and flipV use, and gcov showed it had never been entered: the two
// flips were the only image operations with no test at all. What is pinned
// here is the `save` flag's contract, because that flag decides whether the
// user's file gets written: from the folder view an edit saves immediately,
// so it has to ask first; in document mode the edit stays in memory, asks
// nothing and must leave the file untouched. The fixture is 16x8 with the
// right half blue, so a horizontal flip is visible in pixels while the
// size stays the same.
// The edit contract is memory-only in every view. The folder view's
// flush-immediately mode retired with the view-scoped keymap: a thumbnail
// cannot show a transform's result, so writing behind an invisible
// confirmation was a silent rewrite. Ctrl+S is the only path to the disk,
// and this pin is the memory half — the pixels change, the disk does not.
TEST_F(TestEditSave, flipsEditInMemoryOnly) {
    const QString dir = uniqueDir("flips");
    const QString img = dir + QStringLiteral("/half.png");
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
    const QByteArray diskBefore = coretest::contentOf(img);

    core().editing().flipH();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().isSettled();
        },
        10000));
    EXPECT_EQ(m_ui.confirmCalls, 0);
    EXPECT_EQ(coretest::contentOf(img), diskBefore);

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
    EXPECT_EQ(coretest::contentOf(img), diskBefore); // never asked, never written

    // and the folder view cannot edit at all: the key is not in its map
    core().editing().discardEdits();
    core().enableFolderView();
    EXPECT_EQ(core().viewState().viewMode.value(), MODE_FOLDERVIEW);
    const QByteArray beforeFolderFlip = coretest::contentOf(img);
    core().editing().flipH();
    EXPECT_EQ(m_ui.confirmCalls, 0); // no confirmation: no write path exists
    EXPECT_EQ(coretest::contentOf(img), beforeFolderFlip);
}
TEST_F(TestEditSave, editingInDocumentModeEditsInMemoryWithoutConfirmation) {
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
    const QByteArray diskBefore = coretest::contentOf(img);

    core().editing().rotateLeft();

    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            const auto image = core().directoryModel()->cachedImage(img);
            return image && image->size() == QSize(8, 16);
        },
        10000));
    const auto image = core().directoryModel()->cachedImage(img);
    ASSERT_TRUE(image);
    EXPECT_EQ(image->size(), QSize(8, 16));
    EXPECT_EQ(m_ui.confirmCalls, 0);                 // document mode: in memory, no save, no ask
    EXPECT_EQ(coretest::contentOf(img), diskBefore); // the disk file is untouched until save
}
TEST_F(TestEditSave, resizeEditsTheLoadedImage) {
    const QString img = QDir(m_alpha).filePath("rect.png");
    coretest::writeRectImage(img);
    EXPECT_TRUE(core().loadPath(img));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().isSettled();
        },
        10000));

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

// resize commits to MEMORY only, so it needs a surface that can show the
// result and a later Ctrl+S. A thumbnail grid shows neither. The
// separation is structural now: resize's key is not in the folder view's
// map at all, so there is nothing to refuse and no guard to forget.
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
}

TEST_F(TestEditSave, discardEditsRestoresTheOnDiskImage) {
    const QString img = QDir(m_alpha).filePath("rect.png");
    coretest::writeRectImage(img);
    EXPECT_TRUE(core().loadPath(img));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().isSettled();
        },
        10000));

    core().editing().rotateLeft();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            const auto image = core().directoryModel()->cachedImage(img);
            return image && image->size() == QSize(8, 16);
        },
        10000));
    const auto edited = core().directoryModel()->cachedImage(img);
    ASSERT_TRUE(edited);
    EXPECT_EQ(edited->size(), QSize(8, 16));

    core().editing().discardEdits();

    ASSERT_TRY_TRUE_TIMEOUT(core().directoryModel()->cachedImage(img) && core().isSettled(), 10000);
    const auto restored = core().directoryModel()->cachedImage(img);
    ASSERT_TRUE(restored);
    EXPECT_EQ(restored->size(), QSize(16, 8)); // back to the disk state
}

// The crop surface is a seam now (ICropSurface, Deps.crop): a headless
// Core can hold one, toggle it under Core's own policy, and take its
// intent through Core's public edit legs — all of which used to be
// unreachable without a window (the old path dereferenced mw->crop()).
TEST_F(TestEditSave, cropSurfaceTogglesThroughTheSeamAndIntentReachesTheEditLeg) {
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

    // the intent leg: the surface's crop lands in Core's edit pipeline.
    // The fixture is 16x8; cropping to the left half leaves 8x8 in memory.
    core.editing().toggleCropPanel();
    QObject::connect(&crop, &coretest::FakeCropSurface::cropRequested, &core.editing(), &EditController::crop);
    emit crop.cropRequested(QRect(0, 0, 8, 8));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            const auto image = core.directoryModel()->cachedImage(img);
            return image && image->size() == QSize(8, 8);
        },
        10000));
    const auto cropped = core.directoryModel()->cachedImage(img);
    ASSERT_TRUE(cropped);
    EXPECT_EQ(cropped->size(), QSize(8, 8));
    EXPECT_TRUE(cropped->isEdited()); // in-memory: document mode never asks
    EXPECT_EQ(m_ui.confirmCalls, 0);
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
    ASSERT_TRY_TRUE_TIMEOUT(core().directoryModel()->hasEdit(img) && core().isSettled(), 10000);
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

// requestSavePath and recoverEdits open a save dialog and a draft picker, and
// the dialog host a headless Core owns has no window and no document widget
// to hang them on. Both commands belong to a windowed Core only. The guard
// used to read the window pointer; the edit controller cannot see the window,
// so Core tells it at construction. This pins that a headless Core still
// opens neither.
TEST_F(TestEditSave, aHeadlessCoreOpensNeitherTheSaveDialogNorTheRecoveryPicker) {
    const QString img = QDir(m_alpha).filePath("a.png");
    writeImage(img);
    EXPECT_TRUE(core().loadPath(img));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().isSettled();
        },
        10000));
    const int messages = m_overlays.messageCalls;
    const int errors = m_overlays.errorCalls;
    const int successes = m_overlays.successCalls;

    core().editing().recoverEdits();
    EXPECT_EQ(m_overlays.messageCalls, messages) << "a headless recover went on to its picker";

    core().editing().requestSavePath();
    EXPECT_EQ(m_overlays.errorCalls, errors) << "a headless save-as went on to its dialog";
    EXPECT_EQ(m_overlays.successCalls, successes) << "a headless save-as went on to its dialog";
}

int main(int argc, char **argv) {
    // QApplication, not QCoreApplication: the tested paths still touch no
    // widget — the save contract is pinned through FakeInteractions, the mode
    // through Core's own state — but the action registry now carries QActions,
    // and Qt's QAction constructor resolves its private-class factory through
    // QGuiApplicationPrivate::self, which a bare QCoreApplication leaves null:
    // the first action creation would segfault before any test could run.
    // Offscreen keeps the run headless, the same way the QApplication suites
    // run it.
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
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
    ASSERT_TRY_TRUE_TIMEOUT(core().directoryModel()->hasEdit(img) && core().isSettled(), 10000);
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
// carries no edit binding, but invokeAction checks no scope, and the command
// used to admit FolderView and loop over the whole multi-selection: every
// selected file paid a synchronous full decode and two whole-file digests on
// the UI thread, for a transform no thumbnail can show. The Core is windowed
// because only a real grid holds a selection: the headless fixture has none,
// which is why the folder-view half of flipsEditInMemoryOnly passed over an
// empty loop and pinned nothing.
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
    ASSERT_TRY_EQ_TIMEOUT(core.selection().currentSelection().count(), 2, 10000);

    for(const char *action : {"rotateRight", "rotateLeft", "flipH", "flipV"})
        EXPECT_TRUE(actionManager->invokeAction(QString::fromLatin1(action))) << action;
    core.editing().resize(QSize(4, 4));
    core.editing().crop(QRect(0, 0, 4, 4));

    for(const QString &path : {a, b}) {
        EXPECT_FALSE(core.directoryModel()->hasEdit(path)) << qPrintable(path + QStringLiteral(" carries a draft"));
    }
}

// The edit pipeline runs on the pool. These pins need the pool's timing under
// the test's control, so a hold job occupies a single-thread pool the test
// owns: everything submitted behind it waits until the test opens the gate.
// The gate is shared, not borrowed: the hold may still be polling it while the
// test body unwinds, and the PoolHold is declared after the Core so its
// destructor opens the gate before Core's teardown waits on the pool.
namespace {
class EditHoldJob : public PoolJob {
  public:
    EditHoldJob(std::shared_ptr<std::atomic_bool> gate, std::shared_ptr<std::atomic_int> started)
        : m_gate(std::move(gate)), m_started(std::move(started)) {
    }
    void run() override {
        m_started->fetch_add(1);
        while(!m_gate->load())
            QThread::msleep(1);
    }

  private:
    std::shared_ptr<std::atomic_bool> m_gate;
    std::shared_ptr<std::atomic_int> m_started;
};

struct PoolHold {
    std::shared_ptr<std::atomic_bool> gate = std::make_shared<std::atomic_bool>(false);
    std::shared_ptr<std::atomic_int> started = std::make_shared<std::atomic_int>(0);
    // Maintenance: no settle question asks about that owner, so the hold
    // itself cannot make a Core look busy
    void hold(WorkerPool &pool) {
        gate = std::make_shared<std::atomic_bool>(false);
        started->store(0);
        pool.submit(PoolOwner::Maintenance, 100, std::make_unique<EditHoldJob>(gate, started));
    }
    void release() {
        gate->store(true);
    }
    ~PoolHold() {
        release();
    }
};
} // namespace

// An edit used to decode the file again on the UI thread, whether or not the
// cache already held its full-resolution pixels, and then ran the transform
// there too. The pixels come from the cache when it holds them, and otherwise
// from a decode on the pool: either way the UI thread decodes nothing.
TEST_F(TestEditSave, anEditDecodesNothingOnTheUiThread) {
    const QString img = QDir(uniqueDir("asyncedit")).filePath("rect.png");
    coretest::writeRectImage(img);
    ASSERT_TRUE(core().loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    const auto &model = core().directoryModel();

    // cached: the full-resolution original is already held
    const int cached = UiDecodePermit::unpermittedDecodes();
    core().editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(model->hasEdit(img) && core().isSettled(), 10000);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), cached) << "an edit of a cached image decoded on the UI thread";
    const auto editedCached = model->cachedImage(img);
    ASSERT_TRUE(editedCached);
    EXPECT_EQ(editedCached->getImage()->pixelColor(0, 0), QColor(Qt::blue));

    // uncached: the original must be decoded, and the pool does it
    core().editing().discardEdits();
    ASSERT_TRY_TRUE_TIMEOUT(!model->hasEdit(img) && core().isSettled(), 10000);
    model->unload(img);
    ASSERT_FALSE(model->isLoaded(img));
    const int uncached = UiDecodePermit::unpermittedDecodes();
    core().editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(model->hasEdit(img) && core().isSettled(), 10000);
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
    ASSERT_TRUE(core().loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);

    core().editing().rotateRight();
    core().editing().rotateRight();
    core().editing().rotateRight();
    ASSERT_TRY_TRUE_TIMEOUT(core().directoryModel()->hasEdit(img) && core().isSettled(), 10000);

    const auto held = core().directoryModel()->cachedImage(img);
    ASSERT_TRUE(held);
    const QImage pixels = *held->getImage();
    EXPECT_EQ(pixels.size(), QSize(8, 16));
    // 270 degrees clockwise is 90 counter-clockwise: the blue right half rises
    EXPECT_EQ(pixels.pixelColor(4, 3), QColor(Qt::blue));
    EXPECT_EQ(pixels.pixelColor(4, 12), QColor(Qt::red));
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
    PoolHold hold;

    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();

    // (1) in flight: unsettled, and navigation refused
    hold.hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started->load() == 1, 5000);
    ASSERT_TRUE(core.isSettled()) << "the hold alone unsettled the core: the probe below would be vacuous";
    core.editing().flipH();
    EXPECT_FALSE(core.isSettled()) << "an edit still in flight reported settled";
    const int messages = m_overlays.messageCalls;
    core.enableFolderView();
    EXPECT_EQ(core.viewState().viewMode.value(), MODE_DOCUMENT) << "navigation left an edit in flight";
    EXPECT_EQ(m_overlays.messageCalls, messages + 1);
    EXPECT_TRUE(m_overlays.lastMessage.contains(QStringLiteral("Commit or discard")))
        << qPrintable(m_overlays.lastMessage);
    hold.release();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->hasEdit(a), 10000);
    const auto edited = model->cachedImage(a);
    ASSERT_TRUE(edited);
    EXPECT_EQ(edited->getImage()->pixelColor(0, 0), QColor(Qt::blue));

    // (2) a discard while an edit is in flight drops it too
    hold.hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started->load() == 1, 5000);
    core.editing().flipH();
    core.editing().discardEdits();
    hold.release();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_FALSE(model->hasEdit(a)) << "the in-flight edit landed after the discard";
    ASSERT_TRY_TRUE_TIMEOUT(model->cachedImage(a) != nullptr, 10000);
    const auto original = model->cachedImage(a);
    ASSERT_TRUE(original);
    EXPECT_EQ(original->getImage()->pixelColor(0, 0), QColor(Qt::red));

    // (3) a save while an edit is in flight writes the edit, not the original
    hold.hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started->load() == 1, 5000);
    core.editing().flipH();
    core.editing().saveCurrentFile();
    hold.release();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && !model->hasEdit(a), 10000);
    EXPECT_EQ(QImage(a).pixelColor(0, 0), QColor(Qt::blue)) << "the save wrote the original, not the edit";
    EXPECT_EQ(m_overlays.errorCalls, 0) << qPrintable(m_overlays.lastError);
}

// The cached original rides to the edit when its stamp matches the disk at the
// keystroke, but the edit's digest is taken later, on the pool. A file
// rewritten in between must not yield a draft of the old pixels pinned to the
// new bytes: the save would then pass its unchanged-source check and write the
// pre-rewrite image over the rewrite. The job holds the disk to the cached
// stamp after its digest, and decodes what the disk holds when they differ.
TEST_F(TestEditSave, aRewriteBeforeTheEditRunsIsWhatTheEditApplies) {
    for(const bool cached : {true, false}) {
        SCOPED_TRACE(cached ? "cached original" : "uncached original");
        const QString img = QDir(uniqueDir(cached ? "rewrite-cached" : "rewrite-uncached")).filePath("rect.png");
        coretest::writeRectImage(img);
        // Separate the stamps explicitly, independent of filesystem tick size.
        QFile original(img);
        ASSERT_TRUE(original.open(QIODevice::ReadWrite));
        ASSERT_TRUE(
            original.setFileTime(QDateTime::currentDateTime().addSecs(-120), QFileDevice::FileModificationTime));
        original.close();
        const auto stamp = QFileInfo(img).lastModified();

        WorkerPool pool(1);
        Core::Deps deps = headlessDeps();
        deps.pool = &pool;
        Core core(deps);
        PoolHold hold;

        ASSERT_TRUE(core.loadPath(img));
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
        const auto &model = core.directoryModel();
        const auto held = model->cachedImage(img);
        ASSERT_TRUE(held);
        ASSERT_FALSE(held->isScaledResult());
        ASSERT_NE(held->size(), QSize(4, 2));
        if(!cached) {
            model->unload(img);
            ASSERT_FALSE(model->isLoaded(img));
        }

        hold.hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started->load() == 1, 5000);
        core.editing().flipH();
        ASSERT_TRUE(model->editPending(img)) << "the flip did not wait behind the hold";
        QImage rewritten(4, 2, QImage::Format_RGB32);
        rewritten.fill(Qt::green);
        ASSERT_TRUE(rewritten.save(img, "png"));
        ASSERT_NE(QFileInfo(img).lastModified(), stamp);
        hold.release();

        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->hasEdit(img), 10000);
        const auto draft = model->cachedImage(img);
        ASSERT_TRUE(draft && draft->isEdited());
        EXPECT_EQ(draft->size(), QSize(4, 2)) << "the edit applied to pixels from before the rewrite";
        EXPECT_EQ(draft->getImage()->pixelColor(0, 0), QColor(Qt::green));

        core.editing().saveCurrentFile();
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && !model->hasEdit(img), 10000);
        EXPECT_EQ(QImage(img).size(), QSize(4, 2)) << "the save wrote the pre-rewrite image over the rewrite";
        EXPECT_EQ(m_overlays.errorCalls, 0) << qPrintable(m_overlays.lastError);
    }
}

// A held pool makes this a scheduling contract, not a large-image timing test.
// An unedited save must hold navigation too, even with the edit prompt off.
TEST_F(TestEditSave, aSaveInFlightKeepsTheUiResponsiveAndDeniesNavigation) {
    const QString dir = uniqueDir("saveflight");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    coretest::writeRectImage(a);
    coretest::writeRectImage(b);
    settings->setShowSaveOverlay(false);

    WorkerPool pool(1);
    Core::Deps deps = headlessDeps();
    deps.pool = &pool;
    Core core(deps);
    PoolHold hold;
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();

    for(const bool edited : {false, true}) {
        if(edited) {
            core.editing().flipH();
            ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->hasEdit(a), 10000);
        }
        hold.hold(pool);
        ASSERT_TRY_TRUE_TIMEOUT(hold.started->load() == 1, 5000);
        ASSERT_TRUE(core.isSettled());
        const QByteArray before = coretest::contentOf(a);
        const int decodes = UiDecodePermit::unpermittedDecodes();
        const int successes = m_overlays.successCalls;
        bool uiTurn = false;
        QTimer::singleShot(0, &core, [&] {
            uiTurn = true;
        });

        core.editing().saveCurrentFile();
        EXPECT_TRUE(model->savePending(a));
        EXPECT_TRUE(m_overlays.saving);
        EXPECT_FALSE(core.isSettled());
        ASSERT_TRY_TRUE_TIMEOUT(uiTurn, 5000);
        EXPECT_EQ(coretest::contentOf(a), before) << "saving bypassed the held worker";
        core.loadPath(b);
        EXPECT_EQ(core.currentFilePath(), a);
        core.enableFolderView();
        EXPECT_EQ(core.viewState().viewMode.value(), MODE_DOCUMENT);
        EXPECT_TRUE(m_overlays.lastMessage.contains(QStringLiteral("Saving")));
        EXPECT_EQ(m_overlays.successCalls, successes);

        hold.release();
        pool.waitForOwner(PoolOwner::Saver);
        // The worker's report is queued, not yet applied by this UI thread.
        EXPECT_TRUE(model->savePending(a));
        EXPECT_TRUE(m_overlays.saving);
        EXPECT_FALSE(core.isSettled());
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && !m_overlays.saving, 10000);
        EXPECT_EQ(m_overlays.successCalls, successes + 1);
        EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), decodes) << "save or redisplay decoded on the UI thread";
        EXPECT_FALSE(model->hasEdit(a));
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
    PoolHold hold;
    ASSERT_TRUE(core.loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();
    core.editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->hasEdit(img), 10000);
    hold.hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started->load() == 1, 5000);
    const int decodes = UiDecodePermit::unpermittedDecodes();
    core.editing().saveCurrentFile();
    ASSERT_TRUE(model->savePending(img));
    core.editing().flipH();
    hold.release();

    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->hasEdit(img), 10000);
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
    PoolHold hold;
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();
    core.editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->hasEdit(a), 10000);
    hold.hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started->load() == 1, 5000);
    core.editing().saveCurrentFileAs(b);
    ASSERT_TRUE(model->savePending(a));
    core.editing().rotateRight();
    hold.release();

    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->hasEdit(a), 10000);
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
    PoolHold hold;
    ASSERT_TRUE(core.loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();
    core.editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->hasEdit(img), 10000);
    hold.hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started->load() == 1, 5000);
    const int decodes = UiDecodePermit::unpermittedDecodes();
    core.editing().saveCurrentFile();
    core.editing().saveCurrentFile();
    core.editing().flipH();
    core.editing().saveCurrentFile();
    core.editing().discardEdits();
    hold.release();

    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_overlays.successCalls == 3, 10000);
    EXPECT_FALSE(model->hasEdit(img));
    EXPECT_FALSE(m_overlays.saving);
    EXPECT_EQ(QImage(img).pixelColor(0, 0), QColor(Qt::red));
    const auto original = model->cachedImage(img);
    ASSERT_TRUE(original);
    EXPECT_EQ(original->getImage()->pixelColor(0, 0), QColor(Qt::red));
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), decodes);
    EXPECT_EQ(m_overlays.errorCalls, 0) << qPrintable(m_overlays.lastError);
}

TEST_F(TestEditSave, aFailedSaveKeepsItsDraftAndCanBeRetried) {
    const QString img = QDir(uniqueDir("savefailure")).filePath("rect.png");
    coretest::writeRectImage(img);
    ASSERT_TRUE(core().loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled(), 10000);
    const auto &model = core().directoryModel();
    core().editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled() && model->hasEdit(img), 10000);
    const QByteArray original = coretest::contentOf(img);
    const int decodes = UiDecodePermit::unpermittedDecodes();
    core().editing().saveCurrentFileAs(QDir(m_base).filePath("missing/out.png"));
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled() && m_overlays.errorCalls == 1, 10000);
    EXPECT_TRUE(model->hasEdit(img));
    EXPECT_FALSE(m_overlays.saving);
    EXPECT_EQ(coretest::contentOf(img), original);
    const auto draft = model->cachedImage(img);
    ASSERT_TRUE(draft);
    EXPECT_EQ(draft->getImage()->pixelColor(0, 0), QColor(Qt::blue));

    core().editing().saveCurrentFile();
    ASSERT_TRY_TRUE_TIMEOUT(core().isSettled() && !model->hasEdit(img), 10000);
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
        ASSERT_NE(metadata, nullptr);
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
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->hasEdit(source), 10000);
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
        const QByteArray sourceBefore = coretest::contentOf(source);
        const int successes = m_overlays.successCalls;
        const int decodes = UiDecodePermit::unpermittedDecodes();
        if(saveAs)
            core.editing().saveCurrentFileAs(copy);
        else
            core.editing().saveCurrentFile();
        ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_overlays.successCalls == successes + 1, 10000);
        EXPECT_FALSE(model->hasEdit(source));
        EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), decodes);
        const QString output = saveAs ? copy : source;
        EXPECT_EQ(QImage(output), expected);
        if(saveAs) {
            EXPECT_EQ(coretest::contentOf(source), sourceBefore);
        }
        const QByteArray bytes = coretest::contentOf(output);
        auto metadata =
            Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(bytes.constData()), bytes.size());
        ASSERT_NE(metadata, nullptr);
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
    PoolHold hold;
    ASSERT_TRUE(core.loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();
    core.editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->hasEdit(img), 10000);
    const int decodes = UiDecodePermit::unpermittedDecodes();
    hold.hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started->load() == 1, 5000);
    core.editing().saveCurrentFile();
    ASSERT_TRUE(model->savePending(img));
    QImage replacement(4, 2, QImage::Format_RGB32);
    replacement.fill(Qt::green);
    ASSERT_TRUE(replacement.save(img, "png"));
    const QByteArray rewritten = coretest::contentOf(img);
    hold.release();

    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_overlays.errorCalls == 1, 10000);
    EXPECT_TRUE(model->hasEdit(img));
    EXPECT_FALSE(m_overlays.saving);
    EXPECT_EQ(coretest::contentOf(img), rewritten);
    EXPECT_TRUE(m_overlays.lastError.contains(QStringLiteral("original changed")));
    const QByteArray existingBefore = coretest::contentOf(existing);
    core.editing().saveCurrentFileAs(existing);
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_overlays.errorCalls == 2, 10000);
    EXPECT_TRUE(model->hasEdit(img));
    EXPECT_EQ(coretest::contentOf(existing), existingBefore);

    const QString recovered = QDir(m_base).filePath("kept.png");
    core.editing().saveCurrentFileAs(recovered);
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && !model->hasEdit(img), 10000);
    EXPECT_EQ(QImage(recovered).pixelColor(0, 0), QColor(Qt::blue));
    EXPECT_EQ(coretest::contentOf(img), rewritten);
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
    PoolHold hold;
    ASSERT_TRUE(core.loadPath(img));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    const auto &model = core.directoryModel();
    const auto oldFrame = model->cachedImage(img);
    ASSERT_TRUE(oldFrame);
    core.editing().flipH();
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && model->hasEdit(img), 10000);
    bool injected = false;
    QObject::connect(model.get(), &DirectoryModel::imageUpdated, &core, [&](const QString &path) {
        if(injected || path != img || !model->savePending(img) || model->hasEdit(img))
            return;
        injected = true;
        // Two older deliveries also exercise the loader's bounded stale retry:
        // a path/stamp alone must not let either settle this save's reload.
        for(int delivery = 0; delivery < 2; ++delivery)
            EXPECT_TRUE(QMetaObject::invokeMethod(model.get(), "onImageReady", Qt::DirectConnection,
                                                  Q_ARG(std::shared_ptr<Image>, oldFrame), Q_ARG(QString, img),
                                                  Q_ARG(bool, false)));
    });
    hold.hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started->load() == 1, 5000);
    core.editing().saveCurrentFile();
    core.editing().saveCurrentFile();
    hold.release();

    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && m_overlays.successCalls == 2, 10000);
    EXPECT_TRUE(injected);
    EXPECT_FALSE(model->hasEdit(img));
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
    PoolHold hold;
    hold.hold(pool);
    ASSERT_TRY_TRUE_TIMEOUT(hold.started->load() == 1, 5000);
    bool delivered = false;
    const auto policy = LoadPolicy::fromSettings();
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
    loader.loadWindow(other, QSet<QString>{other}, policy);
    EXPECT_TRUE(loader.isLoading(img));
    hold.release();
    ASSERT_TRY_TRUE_TIMEOUT(delivered && !loader.isBusy(), 10000);
}
