// The cold open and the named open's lifecycle: the provisional frame, the
// landing that adopts or refuses it, the reveal that belongs to the first
// ready frame, and the row steps queued behind a landing. One subject - what
// happens between loadPath() and the first frame on screen - and the tests
// read it straight-line: right after the open, no event has run, so what
// already happened is provable without waiting. The real MainWindow is built
// under offscreen, as core_nav_tests does: the reveal is a window subject.

#include "gtest_qt.h"
#include <QtTest/qtestcase.h>
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QStringList>

#include "core.h"
#include "components/actionmanager/actionmanager.h"
#include "utils/imagefactory.h" // UiDecodePermit: the decode guard the opens answer to
#include "gui/crop/croppanel.h" // CropPanel: the shownOnce probe
#include "core_test_helpers.h"
#include "testhelpers.h"

class TestColdOpen : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons; // the app's process-wide state, by construction
    QString m_base;

    // 8x8 red PNG via the shared factory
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
        m_base = QDir(m_home.path()).filePath("cold");
        EXPECT_TRUE(QDir().mkpath(m_base));
    }
};

// A cold open whose file does not decode must still show the window. The
// reveal was owned by the first READY frame alone; a failed load closed the
// view and announced itself, but never cleared the pending reveal, so the
// window main deliberately held back stayed hidden with the error in it.
TEST_F(TestColdOpen, coldOpenOfAnUndecodableFileStillRevealsTheWindow) {
    const QString dir = uniqueDir("coldbroken");
    const QString broken = QDir(dir).filePath("broken.png");
    {
        QFile file(broken);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(file.write("this is not a png"), 0);
    }
    Core core;
    ASSERT_FALSE(core.mainWindow()->isVisible());
    ASSERT_TRUE(core.loadPath(broken));
    ASSERT_TRUE(core.firstFramePending());
    if(!core.firstFramePending()) // main's tail
        core.showGui();
    ASSERT_TRY_TRUE_TIMEOUT(!core.firstFramePending(), 10000);
    EXPECT_TRUE(core.mainWindow()->isVisible()) << "the failed first load left the window hidden";
    EXPECT_EQ(core.currentFilePath(), broken);
}

// Opening a file is a navigation like any other: the tier-1 decode runs on
// the pool and the frame arrives as imageReady. It used to take the
// synchronous branch of loadFileIndex, a full-resolution decode on the UI
// thread for every open from the command line or a file manager.
TEST_F(TestColdOpen, openingAFileDecodesNothingOnTheUiThread) {
    const QString dir = uniqueDir("opennosync");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    writeImage(a);
    writeImage(b);
    Core core;
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(!core.firstFramePending(), 10000);
    ASSERT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(a), 10000);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), 0) << "the cold open decoded on the UI thread";
    // and a warm open in the same directory
    ASSERT_TRUE(core.loadPath(b));
    ASSERT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(b), 10000);
    EXPECT_EQ(core.currentFilePath(), b);
    EXPECT_EQ(UiDecodePermit::unpermittedDecodes(), 0) << "the warm open decoded on the UI thread";
}

// The file the user names is listed by its content, not its name: the engine
// reads its head past the extension whitelist (scan.rs, meta::sniff), so a
// renamed image opens cold, and warm too — a folder already open is reopened
// with the name, since only an open carries it to the engine.
TEST_F(TestColdOpen, aNamedImageWithAnUnlistedExtensionOpensByItsContent) {
    const QString dir = uniqueDir("namedsniff");
    const QString a = QDir(dir).filePath("a.png");
    writeImage(a);
    const QString coldPng = QDir(dir).filePath("cold.png");
    const QString warmPng = QDir(dir).filePath("warm.png");
    writeImage(coldPng);
    writeImage(warmPng);
    const QString cold = QDir(dir).filePath("cold.dat");
    const QString warm = QDir(dir).filePath("warm.dat");
    ASSERT_TRUE(QFile::rename(coldPng, cold));
    ASSERT_TRUE(QFile::rename(warmPng, warm));

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(cold));
    ASSERT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(cold), 10000);
    EXPECT_EQ(core.currentFilePath(), cold);

    ASSERT_TRUE(core.loadPath(a));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled() && core.currentFilePath() == a, 10000);
    ASSERT_TRUE(core.loadPath(warm));
    ASSERT_TRY_TRUE_TIMEOUT(core.directoryModel()->isLoaded(warm), 10000);
    EXPECT_EQ(core.currentFilePath(), warm);
    EXPECT_EQ(overlayFake.errorCalls, 0) << qPrintable(overlayFake.lastError);
}

// ...and a file whose content is not an image is refused by the same decision,
// whatever it is called: it never joins the listing, and the open says so.
TEST_F(TestColdOpen, aNamedFileThatIsNotAnImageIsRefused) {
    const QString dir = uniqueDir("namedtext");
    writeImage(QDir(dir).filePath("a.png"));
    const QString txt = makeTxt(dir, "notes.txt", "just some text");

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(txt));
    ASSERT_TRY_TRUE_TIMEOUT(overlayFake.errorCalls > 0, 10000);
    EXPECT_TRUE(overlayFake.lastError.contains(txt)) << qPrintable(overlayFake.lastError);
    EXPECT_EQ(core.directoryModel()->listing().indexOfFile(txt), -1);
    EXPECT_NE(core.currentFilePath(), txt);
}

// The first frame of a named open no longer waits for enumeration: the decode
// is submitted while the engine is still scanning, and the landing adopts the
// row afterwards. Straight-line after the open, no event has been processed, so
// the landing provably has not happened and the decode provably has.
TEST_F(TestColdOpen, aColdOpenSubmitsTheFirstFrameBeforeTheListingLands) {
    const QString dir = uniqueDir("firstframe");
    const QString file = QDir(dir).filePath("first.png");
    writeImage(file);

    Core core;
    ASSERT_TRUE(core.loadPath(file));
    EXPECT_EQ(core.currentFilePath(), file);
    EXPECT_FALSE(core.directoryModel()->listing().containsFile(file));
    EXPECT_FALSE(core.directoryModel()->listing().isSettled());
    EXPECT_TRUE(core.directoryModel()->loaderBusy()) << "the cold open waited for its listing";
    EXPECT_TRUE(core.firstFramePending());

    // the landing adopts: the row exists, the open completes, the frame stays
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_TRUE(core.directoryModel()->listing().containsFile(file));
    EXPECT_EQ(core.currentFilePath(), file);
    EXPECT_TRUE(core.directoryModel()->isLoaded(file));
}

// A refused name is retired, not merely hidden: the provisional path stops
// being current, nothing stays cached under it, and no load is left in flight.
TEST_F(TestColdOpen, aRefusedNamedOpenRetiresItsProvisionalFrame) {
    const QString dir = uniqueDir("refusednamed");
    writeImage(QDir(dir).filePath("a.png"));
    const QString txt = makeTxt(dir, "notes.txt", "just some text");

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(txt));
    EXPECT_EQ(core.currentFilePath(), txt); // provisional, from the open

    ASSERT_TRY_TRUE_TIMEOUT(overlayFake.errorCalls > 0, 10000);
    EXPECT_TRUE(overlayFake.lastError.contains(txt));
    EXPECT_TRUE(core.currentFilePath().isEmpty()) << "the refused path stayed current";
    EXPECT_FALSE(core.directoryModel()->cachedImage(txt)) << "the refused frame stayed cached";
    EXPECT_EQ(core.directoryModel()->listing().indexOfFile(txt), -1);
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_FALSE(core.directoryModel()->loaderBusy()) << "a decode outlived the refusal";
}

// Opening the same file twice while its listing is in flight arms the same
// landing twice. The second arm must not mistake the first adoption's frame for
// an obsolete open and retire it.
TEST_F(TestColdOpen, aDuplicateColdOpenAdoptsTheSameFrameTwice) {
    const QString dir = uniqueDir("doubleopen");
    const QString file = QDir(dir).filePath("twice.png");
    writeImage(file);

    Core core;
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRUE(core.loadPath(file));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), file);
    EXPECT_TRUE(core.directoryModel()->listing().containsFile(file));
    EXPECT_TRUE(core.directoryModel()->isLoaded(file));
}

// The engine accepted the open and then failed its own scan: no landing will
// ever adopt the name, so the provisional frame is retired when the failure
// arrives. (The arrival itself is the engine's timing; the test drives the
// production signal, as the overlay tests drive loadFailed.)
TEST_F(TestColdOpen, anEngineOpenFailureRetiresTheProvisionalFrame) {
    const QString dir = uniqueDir("openfail");
    const QString file = QDir(dir).filePath("victim.png");
    writeImage(file);

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(file));
    EXPECT_EQ(core.currentFilePath(), file); // provisional

    emit core.directoryModel()->listing().loadingFailed(dir);
    EXPECT_TRUE(core.currentFilePath().isEmpty());
    EXPECT_FALSE(core.directoryModel()->isLoaded(file));
    EXPECT_TRUE(overlayFake.lastError.contains(dir)) << qPrintable(overlayFake.lastError);
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
}

// A row step issued while the named open's row is still landing is queued, not
// run against the previous listing and not dropped. Straight-line after the
// open, the landing provably has not happened, so this is the window itself.
TEST_F(TestColdOpen, aRowStepIssuedDuringTheColdOpenRunsAtTheLanding) {
    const QString dir = uniqueDir("coldstep");
    const QString a = QDir(dir).filePath("a.png");
    const QString b = QDir(dir).filePath("b.png");
    writeImage(a);
    writeImage(b);

    Core core;
    ASSERT_TRUE(core.loadPath(a));
    ASSERT_EQ(core.currentFilePath(), a);
    ASSERT_FALSE(core.directoryModel()->listing().containsFile(a));
    actionManager->action("nextImage")->trigger();
    EXPECT_EQ(core.currentFilePath(), a) << "the step ran before its row existed";

    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), b);
    EXPECT_TRUE(core.directoryModel()->isLoaded(b));
}

// A queued step is retired with the name it waited on: a refusal has no rows
// to step to.
TEST_F(TestColdOpen, aRowStepWaitingOnARefusedNameIsRetired) {
    const QString dir = uniqueDir("coldretire");
    writeImage(QDir(dir).filePath("a.png"));
    const QString txt = makeTxt(dir, "notes.txt", "just some text");

    coretest::FakeOverlayHost overlayFake;
    Core::Deps deps;
    deps.overlays = &overlayFake;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(txt));
    actionManager->action("nextImage")->trigger();

    ASSERT_TRY_TRUE_TIMEOUT(overlayFake.errorCalls > 0, 10000);
    EXPECT_TRUE(core.currentFilePath().isEmpty()) << "the retired step landed on a row anyway";
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
}

// 14a61f7a armed the cold open to the listing landing but left main's
// unconditional showGui in place: the window appeared empty first and the
// image arrived after. The reveal belongs to the first ready frame.
TEST_F(TestColdOpen, coldOpenKeepsTheWindowHiddenUntilTheFirstFrame) {
    QString dir = QDir(m_base).filePath("waitfirst");
    EXPECT_TRUE(QDir().mkpath(dir));
    QStringList files;
    for(const char *n : {"one", "two"}) {
        const QString path = QDir(dir).filePath(QString(n) + ".png");
        writeImage(path);
        files << path;
    }

    Core core;
    EXPECT_TRUE(!core.mainWindow()->isVisible());
    EXPECT_TRUE(core.loadPath(files.at(0)));
    EXPECT_TRUE(core.firstFramePending());
    // main's tail, faithfully: show only when nothing is pending
    if(!core.firstFramePending())
        core.showGui();
    EXPECT_TRUE(!core.mainWindow()->isVisible());

    EXPECT_TRY_TRUE_TIMEOUT(!core.firstFramePending(), 10000);
    EXPECT_TRUE(core.mainWindow()->isVisible());
    EXPECT_EQ(core.currentFilePath(), files.at(0));
    // the heavy panels arrive with the window's own first show (shownOnce,
    // not a timer): crop panel existence is the probe — it is built in
    // setupFullUi and nowhere else
    EXPECT_TRY_TRUE_TIMEOUT(core.mainWindow()->findChild<CropPanel *>(), 10000);
}
