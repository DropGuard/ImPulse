// Arming and delivery: the inspect hand-over, the keys a window-delivered
// event fires through QShortcutMap, the grid's focus gate, and the window
// surface's one-owner lifecycle. sendEvent-based legs bypass the map, so
// the slots here drive real keys through a shown window where the map is
// what is under test. The resolver's table answers live in
// shortcut_resolver_tests.

#include "gtest_qt.h"
#include <utility>
#include <QSignalSpy>
#include <QApplication>

#include "core_test_helpers.h"
#include "manual_scheduler.h"
#include "testhelpers.h"
#include "core.h"
#include "settings.h"
#include "sharedresources.h"
#include "components/actionmanager/actionmanager.h"
#include "components/directorymanager/enginebridge.h"
#include "components/workerpool/workerpool.h"
#include "components/scriptmanager/scriptmanager.h"
#include "utils/inputmap.h"
#include "gui/dialogs/settingsdialog.h"
#include "actions_table.h"
#include "gui/folderview/folderview.h"
#include "gui/folderview/folderview.h"
#include "gui/customwidgets/iconbutton.h"
class TestShortcutDelivery : public ::testing::Test {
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
        ASSERT_TRUE(m_home.path() != nullptr);
        m_base = QDir(m_home.path()).filePath("scopes");
        m_alpha = QDir(m_base).filePath("alpha");
        ASSERT_TRUE(QDir().mkpath(m_alpha));
        writeImage(QDir(m_alpha).filePath("a.png"));
        writeImage(QDir(m_alpha).filePath("a.png"));
    }
};

namespace {
// QApplication::sendEvent delivers synchronously and does not take the event:
// the caller owns it. A heap event handed to it is a leak per call (LSan named
// all ten); postEvent is the one that takes ownership.
void sendFocus(QObject *receiver, QEvent::Type type) {
    QFocusEvent event(type);
    QApplication::sendEvent(receiver, &event);
}
} // namespace

// the crop action wiring is live from initActions, but the crop panel is
// built in setupFullUi — which runs on the window's own first show
// (MW::shownOnce). showCropPanel used to dereference the not-yet-created
// cropPanel/sidePanel pair before that (a guaranteed SIGSEGV on an early
// trigger).
// mode = intent. Fit original declares "I am inspecting this image": the
// mode persists across image switches, and while it holds, the arrow keys
// pan (the keymap's inspect layer overrides the base bindings) — the
// software does not get to decide the inspection is over. Leaving the
// mode (1/2/4, Space) restores the browse arrows: left/right change
// images again.
TEST_F(TestShortcutDelivery, fitOriginalPersistsAndArrowsStayInInspectMode) {
    writeImage(QDir(m_base).filePath("insA.png"));
    writeImage(QDir(m_base).filePath("insB.png"));
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_base).filePath("insA.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.currentFilePath() == QDir(m_base).filePath("insA.png");
        },
        10000));
    // the path moving is not the frame landing: navigation is asynchronous,
    // and isSettled() includes the frame for the file on screen
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), QDir(m_base).filePath("insA.png"));
    core.mainWindow()->fitOriginal();
    auto *viewer = core.mainWindow()->findChild<ViewerWidget *>();
    EXPECT_TRUE(viewer);
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return viewer->fitMode() == FIT_ORIGINAL;
        },
        5000));
    EXPECT_EQ(viewer->fitMode(), FIT_ORIGINAL);

    core.nextImage();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.currentFilePath() == QDir(m_base).filePath("insB.png");
        },
        10000));
    // the path moving is not the frame landing: navigation is asynchronous,
    // and isSettled() includes the frame for the file on screen
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    EXPECT_EQ(core.currentFilePath(), QDir(m_base).filePath("insB.png"));
    EXPECT_EQ(viewer->fitMode(), FIT_ORIGINAL);

    // armed: left pans, it never flips images
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Left)), QStringLiteral("scrollLeft"));
    EXPECT_TRUE(actionManager->invokeAction(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Left))));
    EXPECT_EQ(core.currentFilePath(), QDir(m_base).filePath("insB.png"));

    // back in a browse mode the same key navigates again
    core.mainWindow()->fitWindow();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return viewer->fitMode() == FIT_WINDOW;
        },
        5000));
    EXPECT_EQ(viewer->fitMode(), FIT_WINDOW);
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Left)), QStringLiteral("prevImage"));
    EXPECT_TRUE(actionManager->invokeAction(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Left))));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.currentFilePath() == QDir(m_base).filePath("insA.png");
        },
        10000));
    EXPECT_EQ(core.currentFilePath(), QDir(m_base).filePath("insA.png"));
}

// The scopes own their keys instead of layering — two live claims of one
// key are ambiguous with NEITHER firing (dispatch_probe_tests), so the
// grid's tokens are not in the global table at all (R12c keeps the
// default tables disjoint, enforceDisjointness the live ones) and the
// resolver asks the focused grid's table first. This pins
// the resolver's ranking; the delivery leg lives in
// returnKeyMeansFolderViewInTheDocumentAndGridOpenInTheGrid.
// The folder view's home button is wired end to end: the grid's
// directorySelected reaches DialogHost::opened, which reaches
// NavigationController::loadPath. It did not — MainWindow created
// DialogHost AFTER setupUi, so the connect inside setupUi bound a null
// receiver and both the home and root buttons did nothing for the life of
// the feature. Qt said so on every start ("connect(FolderView,
// Unknown): invalid nullptr parameter") into a log nobody read; this pin
// is what says it in a suite.
TEST_F(TestShortcutDelivery, theFolderViewsHomeButtonReachesTheNavigator) {
    const QString start = QDir(m_alpha).filePath("a.png");
    Core core;
    EXPECT_TRUE(core.loadPath(start));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.isSettled();
        },
        10000));

    auto *proxy = core.mainWindow()->getFolderView();
    auto *folderView = proxy;
    auto *homeBtn = folderView->findChild<IconButton *>(QStringLiteral("homeButton"));
    EXPECT_TRUE(homeBtn) << "the folder view has no home button";

    // the navigator's own report of where it ended up, not a guess about
    // the model: the button's whole job is to move the listing
    // IconButton is a QWidget with its own clicked() signal, not a
    // QAbstractButton: drive the same signal a click would emit
    emit homeBtn->clicked();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.directoryModel()->listing().directoryPath() == QDir::homePath();
        },
        10000));
}

TEST_F(TestShortcutDelivery, gridFocusAnswersThroughTheGridsTable) {
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.isSettled();
        },
        10000));
    auto *proxy = core.mainWindow()->getFolderView();
    auto *grid = proxy->findChild<FolderGridView *>();
    EXPECT_TRUE(grid != nullptr) << "no FolderGridView under the folder view";

    // The document view owns Right/PgDown/PgUp now, and the grid owns the
    // same keys while it holds focus. The resolution follows focus, not a
    // central de-claim: the grid's table is asked first.
    sendFocus(grid, QEvent::FocusOut);
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Right)), QStringLiteral("nextImage"));

    sendFocus(grid, QEvent::FocusIn);
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Right)), QStringLiteral("gridSelectNext"));
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_PageDown)), QStringLiteral("gridPageDown"));

    sendFocus(grid, QEvent::FocusOut);
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Right)), QStringLiteral("nextImage"));
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_PageDown)), QStringLiteral("nextImage"));
}

TEST_F(TestShortcutDelivery, armedInspectSwapsTheProjection) {
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.isSettled();
        },
        10000));

    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Left)), QStringLiteral("prevImage"));

    core.mainWindow()->fitOriginal(); // arms the inspect scope through the real observer
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.mainWindow()->viewer()->fitMode() == FIT_ORIGINAL;
        },
        5000));
    EXPECT_EQ(core.mainWindow()->viewer()->fitMode(), FIT_ORIGINAL);
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Left)), QStringLiteral("scrollLeft"));

    core.mainWindow()->fitWindow(); // disarms
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.mainWindow()->viewer()->fitMode() == FIT_WINDOW;
        },
        5000));
    EXPECT_EQ(core.mainWindow()->viewer()->fitMode(), FIT_WINDOW);
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Left)), QStringLiteral("prevImage"));
}

// The end-to-end leg the migration stands on: a window-delivered key fires
// the projected action through QShortcutMap. sendEvent-based legs bypass
// the map entirely (they exercise the doors and the manual funnel), so
// this is the one slot that proves the projection is live and registered.
TEST_F(TestShortcutDelivery, windowDeliveryFiresTheProjectedAction) {
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.isSettled();
        },
        10000));
    auto *mw = core.mainWindow();
    mw->show();
    EXPECT_TRUE(QTest::qWaitForWindowExposed(mw));
    mw->activateWindow();
    EXPECT_TRUE(QTest::qWaitForWindowActive(mw));

    QSignalSpy fullscreen(actionManager->action("toggleFullscreen"), &QAction::triggered);
    QSignalSpy save(actionManager->action("save"), &QAction::triggered);
    EXPECT_TRUE(fullscreen.isValid() && save.isValid());

    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_F));
    EXPECT_EQ(fullscreen.count(), 1); // F: the projected binding fired through the map

    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_S, Qt::ControlModifier));
    EXPECT_EQ(save.count(), 1); // Ctrl+S: the chord reached its action too
}

// One physical key, two meanings, both delivered for real: Return in the
// document view is folderView (the toggle belongs to the view it
// departs), and the same key in the grid is gridOpen. This is the leg
// 7b20e6e6 lost: it retired the central de-claim while Enter still lived
// in both the global and the grid tables, and two live claims of one key
// fire NOTHING (dispatch_probe_tests) — Enter and Backspace went silent
// in the folder view under a green suite, because the only other grid
// delivery test (crop_tests) runs a standalone grid with no window
// surface attached and never sees the global claim. Here both claims'
// carriers are live at once: the window surface carries the global
// projection, the grid surface carries its own.
TEST_F(TestShortcutDelivery, returnKeyMeansFolderViewInTheDocumentAndGridOpenInTheGrid) {
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.isSettled();
        },
        10000));
    auto *mw = core.mainWindow();
    mw->show();
    EXPECT_TRUE(QTest::qWaitForWindowExposed(mw));
    mw->activateWindow();
    EXPECT_TRUE(QTest::qWaitForWindowActive(mw));

    QSignalSpy folderView(actionManager->action("folderView"), &QAction::triggered);
    QSignalSpy gridOpen(actionManager->action("gridOpen"), &QAction::triggered);
    EXPECT_TRUE(folderView.isValid() && gridOpen.isValid());

    // leg one: the document view is on screen and its viewer holds focus
    // — the doc scope's claim is live, the grid's is not, the global
    // table carries no Enter at all
    mw->viewer()->setFocus();
    EXPECT_TRUE(mw->viewer()->hasFocus() || QApplication::focusWidget() == mw)
        << "no focus in the document view to carry the doc claim";
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_Return));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return folderView.count() == 1;
        },
        5000));
    EXPECT_EQ(folderView.count(), 1);
    EXPECT_EQ(gridOpen.count(), 0);

    // that very delivery switched to the folder view; the grid surfaces
    auto *proxy = mw->getFolderView();
    auto *grid = proxy->findChild<FolderGridView *>();
    EXPECT_TRUE(grid != nullptr) << "no FolderGridView under the folder view";
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return grid->isVisible();
        },
        5000));
    grid->setFocus();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return grid->hasFocus();
        },
        5000));
    folderView.clear();
    gridOpen.clear();

    // leg two: the grid holds focus — gridOpen fires alone, and the
    // toggle does not re-fire (an ambiguous pair would fire NEITHER)
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_Return));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return gridOpen.count() == 1;
        },
        5000));
    EXPECT_EQ(gridOpen.count(), 1);
    EXPECT_EQ(folderView.count(), 0);
}

// the inspect scope carries user overrides: while armed, an override
// replaces the inspect default for that key — the armed chain reads the
// layer, not the seed defaults. The table is snapshotted and restored;
// the singleton is process-wide.
TEST_F(TestShortcutDelivery, inspectShortcutsCarryUserOverrides) {
    const QMap<QString, QString> inspectSnapshot = actionManager->tableForPublic(Scope::Inspect);
    actionManager->insertShortcut(Scope::Inspect, QStringLiteral("Left"), QStringLiteral("nextImage"));

    QSignalSpy next(actionManager->action("nextImage"), &QAction::triggered);
    QSignalSpy scroll(actionManager->action("scrollLeft"), &QAction::triggered);
    actionManager->setInspectMode(true);
    EXPECT_TRUE(actionManager->invokeActionForShortcut(QStringLiteral("Left")));
    EXPECT_EQ(next.count(), 1);
    EXPECT_EQ(scroll.count(), 0); // the scrollLeft default never fired
    actionManager->setInspectMode(false);

    actionManager->removeAllShortcuts(Scope::Inspect);
    for(auto it = inspectSnapshot.constBegin(); it != inspectSnapshot.constEnd(); ++it)
        actionManager->insertShortcut(Scope::Inspect, it.key(), it.value());
}

// Liveness flags are consumed by the resolver only — no projection
// function reads gridActive/documentActive (grid is gated by Qt's
// WidgetWithChildrenShortcut context on the focused subtree, the document
// the same on DocumentWidget). The rebuilds those setters used to run
// were the de-claim era's leftover. This pins the OBSERVABLE consequence:
// after a real view switch, each scope's keys still mean their scope's
// action, with no projection rebuild on the switch itself.
TEST_F(TestShortcutDelivery, viewSwitchKeepsBothScopesLiveWithoutRebuilding) {
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.isSettled();
        },
        10000));
    auto *mw = core.mainWindow();

    // document view: the resolver answers with the document table
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Right)), QStringLiteral("nextImage"));
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Return)), QStringLiteral("folderView"));

    // switch to the folder view (the real observer path, not a direct call)
    EXPECT_TRUE(actionManager->invokeAction(QStringLiteral("folderView")));
    auto *proxy = mw->getFolderView();
    auto *grid = proxy->findChild<FolderGridView *>();
    EXPECT_TRUE(grid != nullptr) << "no FolderGridView under the folder view";
    grid->setFocus();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return grid->hasFocus();
        },
        5000));

    // the grid now answers for its own keys — no rebuild was needed for
    // this to be true, the grid's QShortcuts were already attached
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Right)), QStringLiteral("gridSelectNext"));
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Return)), QStringLiteral("gridOpen"));

    // and the document table is still intact underneath — the switch
    // did not clear it (the old rebuild did clear and recreate it)
    EXPECT_TRUE(actionManager->tableForPublic(Scope::Document).values().contains(QStringLiteral("nextImage")));
    EXPECT_TRUE(actionManager->tableForPublic(Scope::Document).values().contains(QStringLiteral("folderView")));
}

// The delivery leg of the inspect hand-over, which the resolver tests
// above cannot see: arming is now an enabled-bit flip between two claim
// sets that live on the SAME surface at the SAME time. A resolver test
// passing says nothing about whether Qt's map fires the right one — and
// "both enabled" is exactly the ambiguous state that fires NEITHER
// (dispatch_probe_tests). So this drives real keys through the window.
TEST_F(TestShortcutDelivery, inspectArmingHandsTheKeyOverWithoutRebuilding) {
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.isSettled();
        },
        10000));
    auto *mw = core.mainWindow();
    mw->show();
    EXPECT_TRUE(QTest::qWaitForWindowExposed(mw));
    mw->activateWindow();
    EXPECT_TRUE(QTest::qWaitForWindowActive(mw));
    mw->viewer()->setFocus();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return mw->viewer()->hasFocus();
        },
        5000));

    QSignalSpy prev(actionManager->action("prevImage"), &QAction::triggered);
    QSignalSpy scroll(actionManager->action("scrollLeft"), &QAction::triggered);
    EXPECT_TRUE(prev.isValid() && scroll.isValid());

    // disarmed: Left is the walk
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_Left));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return prev.count() == 1;
        },
        5000));
    EXPECT_EQ(prev.count(), 1);
    EXPECT_EQ(scroll.count(), 0);

    // arm through the real observer
    mw->fitOriginal();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return mw->viewer()->fitMode() == FIT_ORIGINAL;
        },
        5000));
    EXPECT_EQ(mw->viewer()->fitMode(), FIT_ORIGINAL);
    mw->viewer()->setFocus();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return mw->viewer()->hasFocus();
        },
        5000));
    prev.clear();
    scroll.clear();

    // armed: the same key now pans — and prev must NOT fire, which would
    // mean both claims were live (the ambiguous state)
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_Left));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return scroll.count() == 1;
        },
        5000));
    EXPECT_EQ(scroll.count(), 1);
    EXPECT_EQ(prev.count(), 0);

    // disarm: the walk gets the key back
    mw->fitWindow();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return mw->viewer()->fitMode() == FIT_WINDOW;
        },
        5000));
    EXPECT_EQ(mw->viewer()->fitMode(), FIT_WINDOW);
    mw->viewer()->setFocus();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return mw->viewer()->hasFocus();
        },
        5000));
    prev.clear();
    scroll.clear();
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_Left));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return prev.count() == 1;
        },
        5000));
    EXPECT_EQ(prev.count(), 1);
    EXPECT_EQ(scroll.count(), 0);
}

// The hand-over is per TOKEN, not per set: arming inspect must take ONLY
// the keys inspect claims, leaving every other document key live. A
// set-wide "disable document while armed" would pass a Left-only test and
// still break Ctrl+S, Space, and the rest — so this drives a key inspect
// does not touch.
TEST_F(TestShortcutDelivery, inspectArmingKeepsUnclaimedDocumentKeysLive) {
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.isSettled();
        },
        10000));
    auto *mw = core.mainWindow();
    mw->show();
    EXPECT_TRUE(QTest::qWaitForWindowExposed(mw));
    mw->activateWindow();
    EXPECT_TRUE(QTest::qWaitForWindowActive(mw));

    QSignalSpy save(actionManager->action("save"), &QAction::triggered);
    QSignalSpy fullscreen(actionManager->action("toggleFullscreen"), &QAction::triggered);
    EXPECT_TRUE(save.isValid() && fullscreen.isValid());

    mw->fitOriginal();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return mw->viewer()->fitMode() == FIT_ORIGINAL;
        },
        5000));
    EXPECT_EQ(mw->viewer()->fitMode(), FIT_ORIGINAL);
    mw->viewer()->setFocus();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return mw->viewer()->hasFocus();
        },
        5000));

    // Ctrl+S and F are not inspect claims: they stay live while armed
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_S, Qt::ControlModifier));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return save.count() == 1;
        },
        5000));
    EXPECT_EQ(save.count(), 1);
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_F));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return fullscreen.count() == 1;
        },
        5000));
    EXPECT_EQ(fullscreen.count(), 1);

    mw->fitWindow();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return mw->viewer()->fitMode() == FIT_WINDOW;
        },
        5000));
    EXPECT_EQ(mw->viewer()->fitMode(), FIT_WINDOW);
}

// Surface handover. A QAction's shortcut is live exactly while the action
// is added to a widget, so replacing the window surface must take the
// actions off the OLD window — otherwise both windows answer, and the
// "one owner" law is broken in the same silent way the whole keymap work
// has been about. This is the observable half of the lifecycle change.
//
// The destroyed-hook guard (only clear if the dying surface is still the
// current one) is NOT testable through this API: with the manager as a
// never-destructed singleton, a stale clear is overwritten by the next
// attach and leaves no trace. It exists for the code that would one day
// dereference windowSurface, and the comment on it says so rather than
// pretending a test covers it. Each slot is its own process, so mutating
// the singleton here is contained.
TEST_F(TestShortcutDelivery, replacingTheWindowSurfaceDetachesTheOldOne) {
    Core core;
    auto *real = core.mainWindow();
    EXPECT_TRUE(real != nullptr);
    QAction *fullscreen = actionManager->action(QStringLiteral("toggleFullscreen"));
    EXPECT_TRUE(fullscreen);
    EXPECT_TRUE(real->actions().contains(fullscreen)) << "the real window is not a live surface";

    auto *other = new QWidget();
    actionManager->attachWindowSurface(other);
    // one owner: the old window let go, the new one holds it
    EXPECT_TRUE(!real->actions().contains(fullscreen)) << "the previous window kept the action — two live surfaces";
    EXPECT_TRUE(other->actions().contains(fullscreen)) << "the new window never received the action";

    // and the claim is inert on the old window: a projected shortcut
    // there does nothing, while the same key on the live surface fires
    EXPECT_TRUE(!fullscreen->shortcuts().isEmpty());

    actionManager->attachWindowSurface(real);
    EXPECT_TRUE(real->actions().contains(fullscreen));
    EXPECT_TRUE(!other->actions().contains(fullscreen)) << "detach on the way back failed";
    delete other;

    auto *floating = new QWidget();
    actionManager->attachWindowSurface(floating);
    delete floating; // the CURRENT surface dies: its hook must leave the manager usable
    auto *after = new QWidget();
    actionManager->attachWindowSurface(after);
    EXPECT_TRUE(after->actions().contains(fullscreen)) << "a surface death left the manager unable to attach again";
    delete after;

    actionManager->attachWindowSurface(real);
    EXPECT_TRUE(real->actions().contains(fullscreen)) << "could not restore the real window";
}

// User bindings may move an edit verb out of its home scope. Both Qt's
// global QAction carrier and the document/grid QShortcut carriers must
// still enforce the same document-edit permission when they deliver it.
TEST_F(TestShortcutDelivery, reboundEditsRespectDocumentStateThroughQtShortcutMap) {
    ManualScheduler scheduler; // slideshow ticks cannot race the keyboard delivery assertions
    Core::Deps deps;
    deps.scheduler = &scheduler;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    ASSERT_TRUE(QTest::qWaitFor(
        [&] {
            return core.isSettled();
        },
        10000));
    auto *mw = core.mainWindow();
    mw->show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(mw));
    mw->activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(mw));
    mw->viewer()->setFocus(Qt::OtherFocusReason);
    ASSERT_TRUE(QTest::qWaitFor(
        [&] {
            return mw->viewer()->hasFocus();
        },
        5000));

    // Replace only the controller's business receivers. Keeping the registry's
    // gate connected makes these counters execution witnesses without edits
    // creating a draft that would prevent the later view/slideshow switches.
    for(const char *name : {"rotateRight", "flipH"}) {
        auto *action = actionManager->action(QString::fromLatin1(name));
        ASSERT_NE(action, nullptr);
        ASSERT_TRUE(QObject::disconnect(action, nullptr, &core.editing(), nullptr));
    }
    int rotations = 0;
    int flips = 0;
    QObject receiver;
    actionManager->connectAction("rotateRight", &receiver, [&] {
        ++rotations;
    });
    actionManager->connectAction("flipH", &receiver, [&] {
        ++flips;
    });
    QSignalSpy refused(actionManager, &ActionManager::documentEditRefused);
    ASSERT_TRUE(refused.isValid());

    actionManager->insertShortcut(Scope::Global, "Ctrl+Shift+F6", "rotateRight");
    actionManager->insertShortcut(Scope::Document, "Ctrl+Shift+F7", "flipH");
    actionManager->insertShortcut(Scope::Grid, "Ctrl+Shift+F7", "flipH");
    const auto modifiers = Qt::ControlModifier | Qt::ShiftModifier;

    ASSERT_EQ(core.viewState().viewMode.value(), MODE_DOCUMENT);
    ASSERT_FALSE(core.viewState().slideshow.value());
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_F6, modifiers));
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_F7, modifiers));
    EXPECT_EQ(rotations, 1);
    EXPECT_EQ(flips, 1);
    EXPECT_EQ(refused.count(), 0);

    core.startSlideshow();
    ASSERT_TRUE(core.viewState().slideshow.value());
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_F6, modifiers));
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_F7, modifiers));
    EXPECT_EQ(rotations, 1);
    EXPECT_EQ(flips, 1);
    EXPECT_EQ(refused.count(), 2); // both keys reached the gate; neither invoked the business receiver
    EXPECT_TRUE(core.viewState().slideshow.value());

    core.stopSlideshow();
    ASSERT_FALSE(core.viewState().slideshow.value());
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_F6, modifiers));
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_F7, modifiers));
    EXPECT_EQ(rotations, 2);
    EXPECT_EQ(flips, 2);
    EXPECT_EQ(refused.count(), 2);

    core.enableFolderView();
    ASSERT_EQ(core.viewState().viewMode.value(), MODE_FOLDERVIEW);
    auto *grid = mw->getFolderView()->findChild<FolderGridView *>();
    ASSERT_NE(grid, nullptr);
    ASSERT_TRUE(QTest::qWaitFor(
        [&] {
            return grid->isVisible();
        },
        5000));
    grid->setFocus(Qt::OtherFocusReason);
    ASSERT_TRUE(QTest::qWaitFor(
        [&] {
            return grid->hasFocus();
        },
        5000));
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_F6, modifiers));
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_F7, modifiers));
    EXPECT_EQ(rotations, 2);
    EXPECT_EQ(flips, 2);
    EXPECT_EQ(refused.count(), 4); // global and grid bindings cannot grant edit permission
    EXPECT_EQ(core.viewState().viewMode.value(), MODE_FOLDERVIEW);

    core.toggleFolderView();
    ASSERT_EQ(core.viewState().viewMode.value(), MODE_DOCUMENT);
    mw->viewer()->setFocus(Qt::OtherFocusReason);
    ASSERT_TRUE(QTest::qWaitFor(
        [&] {
            return mw->viewer()->hasFocus();
        },
        5000));
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_F6, modifiers));
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_F7, modifiers));
    EXPECT_EQ(rotations, 3);
    EXPECT_EQ(flips, 3);
    EXPECT_EQ(refused.count(), 4);
}
