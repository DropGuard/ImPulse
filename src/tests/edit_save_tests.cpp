#include "gtest_qt.h"
#include <utility>
#include <QSignalSpy>
#include <QApplication>

#include "core_test_helpers.h"
#include "testhelpers.h"
#include "core.h"
#include "settings.h"
#include "sharedresources.h"
#include "components/actionmanager/actionmanager.h"
#include "components/scriptmanager/scriptmanager.h"
#include "utils/inputmap.h"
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

    auto edited = std::dynamic_pointer_cast<ImageStatic>(core().directoryModel()->getImage(img));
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
            return core().directoryModel()->getImage(img)->size() == QSize(8, 16);
        },
        10000));
    EXPECT_EQ(core().directoryModel()->getImage(img)->size(), QSize(8, 16));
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
            return core().directoryModel()->getImage(img)->size() == QSize(4, 4);
        },
        10000));
    EXPECT_EQ(core().directoryModel()->getImage(img)->size(), QSize(4, 4));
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
    const QSize before = core().directoryModel()->getImage(img)->size();
    const int messagesBefore = m_overlays.messageCalls;

    core().enableFolderView();
    EXPECT_EQ(core().viewState().viewMode.value(), MODE_FOLDERVIEW);

    // the key does not exist in the folder view's map: R names nothing,
    // so there is nothing to press and nothing to refuse — no message,
    // and the image is untouched
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_R)), QString());
    EXPECT_EQ(m_overlays.messageCalls, messagesBefore);
    EXPECT_EQ(core().directoryModel()->getImage(img)->size(), before);

    // and back in the document view the command's own entry point edits —
    // DialogHost::resizeRequested connects straight to it. From the folder
    // view the command itself refuses (folderViewSelectionIsNeverEdited).
    core().toggleFolderView();
    EXPECT_EQ(core().viewState().viewMode.value(), MODE_DOCUMENT);
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_R)), QStringLiteral("resize"));
    core().editing().resize(QSize(4, 4));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core().directoryModel()->getImage(img)->size() == QSize(4, 4);
        },
        10000));
    EXPECT_EQ(core().directoryModel()->getImage(img)->size(), QSize(4, 4));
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
            return core().directoryModel()->getImage(img)->size() == QSize(8, 16);
        },
        10000));
    EXPECT_EQ(core().directoryModel()->getImage(img)->size(), QSize(8, 16));

    core().editing().discardEdits();

    EXPECT_EQ(core().directoryModel()->getImage(img)->size(), QSize(16, 8)); // back to the disk state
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
            return core.directoryModel()->getImage(img)->size() == QSize(8, 8);
        },
        10000));
    EXPECT_EQ(core.directoryModel()->getImage(img)->size(), QSize(8, 8));
    EXPECT_TRUE(core.directoryModel()->getImage(img)->isEdited()); // in-memory: document mode never asks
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
    auto image = core().directoryModel()->getImage(img);
    EXPECT_TRUE(image->isEdited());

    QMimeData *first = core().transfer().getMimeDataForImage(image, TARGET_DROP);
    QMimeData *second = core().transfer().getMimeDataForImage(image, TARGET_DROP);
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
    auto image = core().directoryModel()->getImage(src);
    ASSERT_NE(image, nullptr);
    EXPECT_EQ(image->type(), DocumentType::ANIMATED);
    EXPECT_TRUE(!image->isEdited());

    const QString dest = QDir(m_base).filePath("copy.gif");
    core().editing().saveCurrentFileAs(dest);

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
    const int before = core().directoryModel()->syncDecodeCount();
    core().enableFolderView();
    EXPECT_EQ(core().viewState().viewMode.value(), MODE_FOLDERVIEW);
    EXPECT_EQ(core().directoryModel()->syncDecodeCount(), before)
        << "the navigation gate decoded the file on screen to read isEdited()";

    // a draft, nothing cached: the gate still refuses, and still decodes nothing
    core().toggleFolderView();
    ASSERT_EQ(core().viewState().viewMode.value(), MODE_DOCUMENT);
    ASSERT_EQ(core().currentFilePath(), img);
    core().editing().flipH();
    ASSERT_TRUE(core().directoryModel()->getImage(img)->isEdited());
    core().directoryModel()->unload(img);
    const int withDraft = core().directoryModel()->syncDecodeCount();
    const int messages = m_overlays.messageCalls;
    core().enableFolderView();
    EXPECT_EQ(core().viewState().viewMode.value(), MODE_DOCUMENT) << "the gate let an uncommitted edit leave";
    EXPECT_EQ(m_overlays.messageCalls, messages + 1);
    EXPECT_TRUE(m_overlays.lastMessage.contains(QStringLiteral("Commit or discard")))
        << qPrintable(m_overlays.lastMessage);
    EXPECT_EQ(core().directoryModel()->syncDecodeCount(), withDraft);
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
        const auto img = core.directoryModel()->getImage(path);
        ASSERT_TRUE(img) << qPrintable(path);
        EXPECT_FALSE(img->isEdited()) << qPrintable(path + QStringLiteral(" carries a draft"));
        EXPECT_EQ(img->size(), QSize(16, 8)) << qPrintable(path);
    }
}
