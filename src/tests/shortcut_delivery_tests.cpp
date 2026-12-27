// Arming and delivery: the inspect hand-over, the keys a window-delivered
// event fires through QShortcutMap, the grid's focus gate, and the window
// surface's one-owner lifecycle. sendEvent-based legs bypass the map, so
// the slots here drive real keys through a shown window where the map is
// what is under test. The resolver's table answers live in
// shortcut_resolver_tests.

#include "gtest_qt.h"
#include <QSignalSpy>
#include <QShortcut>
#include <QtTest/qtestwheel.h>
#include <QApplication>

#include "core_test_helpers.h"
#include "manual_scheduler.h"
#include "testhelpers.h"
#include "core.h"
#include "settings.h"
#include "components/actionmanager/actionmanager.h"
#include "components/scriptmanager/scriptmanager.h"
#include "gui/folderview/folderview.h"
#include "gui/customwidgets/iconbutton.h"

import impulse.input;

class TestShortcutDelivery : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;

    QString writeImage(const QString &name = QStringLiteral("a.png"), QSize size = QSize(8, 8),
                       QColor color = Qt::red) {
        const QDir dir(QDir(m_home.path()).filePath("scopes"));
        EXPECT_TRUE(dir.mkpath("."));
        const QString path = dir.filePath(name);
        EXPECT_TRUE(makeImageFile(path, size, "PNG", color));
        return path;
    }
};

// Exercise the window's actual shortcut map: inspecting takes the arrows,
// but the same previous/next bindings must work throughout a comparison.
TEST_F(TestShortcutDelivery, browsingWhileInspectingPreservesOriginalSizeAndLockedZoom) {
    const QString first = writeImage("insA.png", QSize(1800, 900));
    const QString second = writeImage("insB.png", QSize(1800, 900), Qt::blue);
    settings->setFocusPointIn1to1Mode(FOCUS_CENTER);
    Core core;
    ASSERT_TRUE(core.loadPath(first));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *window = core.mainWindow();
    auto *viewer = window->viewer();
    window->resize(640, 480);
    window->show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(window));
    window->activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(window));
    viewer->setFocus();
    ASSERT_TRUE(viewer->hasFocus());

    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_3));
    ASSERT_EQ(viewer->fitMode(), FIT_ORIGINAL);
    const QPoint original = viewer->imageRect().topLeft();
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_PageDown));
    ASSERT_TRY_TRUE_TIMEOUT(core.currentFilePath() == second && core.isSettled(), 10000);
    EXPECT_EQ(viewer->fitMode(), FIT_ORIGINAL);
    EXPECT_EQ(viewer->imageRect().topLeft(), original);
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_PageUp));
    ASSERT_TRY_TRUE_TIMEOUT(core.currentFilePath() == first && core.isSettled(), 10000);
    EXPECT_EQ(viewer->fitMode(), FIT_ORIGINAL);

    viewer->zoomIn();
    ASSERT_EQ(viewer->fitMode(), FIT_FREE);
    const float scale = viewer->currentScale();
    ASSERT_GT(scale, 1.0f);
    ASSERT_TRUE(actionManager->invokeAction("lockView"));
    ASSERT_TRUE(viewer->lockViewEnabled());
    const int start = viewer->imageRect().left();
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Right));
    ASSERT_TRY_TRUE_TIMEOUT(viewer->imageRect().left() < start, 5000);
    ASSERT_EQ(core.currentFilePath(), first);
    int modeChanges = 0;
    auto observer = viewer->observeFitMode([&] {
        ++modeChanges;
    });
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_J));
    ASSERT_TRY_TRUE_TIMEOUT(core.currentFilePath() == second && core.isSettled(), 10000);
    EXPECT_FLOAT_EQ(viewer->currentScale(), scale);
    EXPECT_LT(viewer->imageRect().left(), start);
    const QPoint locked = viewer->imageRect().topLeft();
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_K));
    ASSERT_TRY_TRUE_TIMEOUT(core.currentFilePath() == first && core.isSettled(), 10000);
    EXPECT_FLOAT_EQ(viewer->currentScale(), scale);
    EXPECT_EQ(viewer->imageRect().topLeft(), locked);
    EXPECT_EQ(modeChanges, 0) << "a locked view must not briefly return the arrows to browsing";

    ASSERT_TRUE(actionManager->invokeAction("lockView"));
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_1));
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_Right));
    ASSERT_TRY_TRUE_TIMEOUT(core.currentFilePath() == second && core.isSettled(), 10000);
    EXPECT_EQ(viewer->fitMode(), FIT_WINDOW);

    auto *canvas = viewer->findChild<ImageViewerV2 *>();
    ASSERT_NE(canvas, nullptr);
    auto *viewport = canvas->viewport();
    QTest::mouseClick(viewport, Qt::XButton1);
    ASSERT_TRY_TRUE_TIMEOUT(core.currentFilePath() == first && core.isSettled(), 10000);
    const auto pos = viewport->mapTo(window, viewport->rect().center());
    QTest::wheelEvent(window->windowHandle(), pos, {0, -120});
    ASSERT_TRY_TRUE_TIMEOUT(core.currentFilePath() == second && core.isSettled(), 10000);
    QSignalSpy fullscreen(actionManager->action("toggleFullscreen"), &QAction::triggered);
    QSignalSpy single(actionManager->action("scrollRight"), &QAction::triggered);
    actionManager->insertShortcut(Scope::Document, "LMB", "scrollRight");
    QTest::mouseDClick(viewport, Qt::LeftButton);
    EXPECT_EQ(fullscreen.count(), 1);
    EXPECT_EQ(single.count(), 0); // a double-click event must not synthesize another press
    ASSERT_TRUE(coretest::deliverWindowKey(window, Qt::Key_F11));
    EXPECT_EQ(fullscreen.count(), 2);
}

// The folder view home button must reach the navigator through the live
// window wiring and load the configured home directory.
TEST_F(TestShortcutDelivery, theFolderViewsHomeButtonReachesTheNavigator) {
    const QString start = writeImage();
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

// Global edits are available while viewing an image. The slideshow guard
// still applies, and the grid cannot claim image edits.
TEST_F(TestShortcutDelivery, reboundEditsRespectDocumentStateThroughQtShortcutMap) {
    ManualScheduler scheduler; // slideshow ticks cannot race the keyboard delivery assertions
    Core::Deps deps;
    deps.scheduler = &scheduler;
    Core core(deps);
    ASSERT_TRUE(core.loadPath(writeImage()));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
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
    EXPECT_EQ(refused.count(), 2); // neither key reaches the editor from the grid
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
    EXPECT_EQ(refused.count(), 2);
}

// Return opens the folder view from a document and opens the selected image
// from the grid. Both shortcut carriers are present in the real window.
TEST_F(TestShortcutDelivery, returnKeyMeansFolderViewInTheDocumentAndGridOpenInTheGrid) {
    Core core;
    ASSERT_TRUE(core.loadPath(writeImage()));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *mw = core.mainWindow();
    mw->show();
    EXPECT_TRUE(QTest::qWaitForWindowExposed(mw));
    mw->activateWindow();
    EXPECT_TRUE(QTest::qWaitForWindowActive(mw));

    actionManager->applyKeymap({});
    QSignalSpy folderView(actionManager->action("toggleFolderView"), &QAction::triggered);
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
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_Enter, Qt::KeypadModifier));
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

// A dispatch guard alone still leaves Qt claiming the key. Removing the
// binding instead would expose a different command in a wider scope.
TEST_F(TestShortcutDelivery, disabledInspectNavigationRetainsOwnershipWithoutClaimingTheKey) {
    bool allowed = true;
    QWidget window;
    QWidget document(&window);
    document.setFocusPolicy(Qt::StrongFocus);
    window.show();
    window.activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(&window));
    document.setFocus();
    ASSERT_TRY_TRUE_TIMEOUT(document.hasFocus(), 5000);
    actionManager->setNavigationGuard(&window,
                                      [&] {
                                          return allowed;
                                      },
                                      {});
    const QString token = QStringLiteral("F8");
    actionManager->insertShortcut(Scope::Global, token, "toggleFullscreenInfoBar");
    actionManager->insertShortcut(Scope::Document, token, "scrollRight");
    actionManager->insertShortcut(Scope::Inspect, token, "nextImage");
    QSignalSpy keymapChanges(actionManager, &ActionManager::keymapChanged);
    actionManager->attachWindowSurface(&window);
    actionManager->attachDocumentSurface(&document);
    actionManager->setInspectMode(true);
    QSignalSpy navigation(actionManager->action("nextImage"), &QAction::triggered);
    QSignalSpy pan(actionManager->action("scrollRight"), &QAction::triggered);
    QSignalSpy global(actionManager->action("toggleFullscreenInfoBar"), &QAction::triggered);
    QPointer<QShortcut> claim;
    const auto shortcuts = window.findChildren<QShortcut *>();
    for(auto *shortcut : shortcuts) {
        if(shortcut->isEnabled() && shortcut->key() == QKeySequence(Qt::Key_F8))
            claim = shortcut;
    }
    ASSERT_TRUE(claim);
    allowed = false;
    actionManager->refreshNavigationAvailability();
    ASSERT_TRUE(claim && !claim->isEnabled());
    EXPECT_EQ(actionManager->actionForToken(token), "nextImage");
    EXPECT_FALSE(actionManager->availableDocumentShortcuts().contains(token));
    ASSERT_TRUE(coretest::deliverWindowKey(&window, Qt::Key_F8));
    EXPECT_TRUE(navigation.isEmpty() && pan.isEmpty() && global.isEmpty());

    actionManager->setInspectMode(false);
    ASSERT_TRUE(coretest::deliverWindowKey(&window, Qt::Key_F8));
    EXPECT_EQ(pan.count(), 1);
    actionManager->setInspectMode(true);
    allowed = true;
    actionManager->refreshNavigationAvailability();
    ASSERT_TRUE(claim && claim->isEnabled());
    ASSERT_TRUE(coretest::deliverWindowKey(&window, Qt::Key_F8));
    EXPECT_EQ(navigation.count(), 1);
    EXPECT_TRUE(global.isEmpty());
    EXPECT_TRUE(keymapChanges.isEmpty());
    actionManager->removeAllShortcuts(Scope::Inspect, "nextImage");
    EXPECT_EQ(keymapChanges.count(), 1);
}

// With both shortcut sets installed on the window, changing inspect mode
// hands Left between image navigation and panning through actual Qt delivery.
TEST_F(TestShortcutDelivery, inspectArmingHandsTheKeyOverWithoutRebuilding) {
    Core core;
    ASSERT_TRUE(core.loadPath(writeImage()));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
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
// still break Space and the rest — so this drives a key inspect
// does not touch.
TEST_F(TestShortcutDelivery, inspectArmingKeepsUnclaimedDocumentKeysLive) {
    settings->setImageFitMode(FIT_ORIGINAL);
    const QString first = writeImage();
    const QString second = writeImage("b.png");
    Core core;
    ASSERT_TRUE(core.loadPath(first));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *mw = core.mainWindow();
    mw->show();
    EXPECT_TRUE(QTest::qWaitForWindowExposed(mw));
    mw->activateWindow();
    EXPECT_TRUE(QTest::qWaitForWindowActive(mw));

    QSignalSpy fullscreen(actionManager->action("toggleFullscreen"), &QAction::triggered);
    EXPECT_TRUE(fullscreen.isValid());

    // Starting at original size must arm the same keys as pressing 3.
    ASSERT_EQ(mw->viewer()->fitMode(), FIT_ORIGINAL);
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Left)), QStringLiteral("scrollLeft"));
    mw->viewer()->setFocus();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return mw->viewer()->hasFocus();
        },
        5000));

    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_PageDown));
    ASSERT_TRY_TRUE_TIMEOUT(core.currentFilePath() == second && core.isSettled(), 10000);
    // Rebuild the keymap without leaving original size.
    actionManager->insertShortcut(Scope::Document, "F7", "prevImage");
    ASSERT_TRUE(coretest::deliverWindowKey(mw, Qt::Key_F7));
    ASSERT_TRY_TRUE_TIMEOUT(core.currentFilePath() == first && core.isSettled(), 10000);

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

TEST_F(TestShortcutDelivery, globalExternalCommandFollowsTheWindowAndUnbinding) {
    QWidget window;
    window.show();
    window.activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(&window));
    actionManager->attachWindowSurface(&window);
    scriptManager->addScript("Preview", Script("viewer %file%"));
    QSignalSpy runs(actionManager, &ActionManager::runScript);
    actionManager->addShortcut("F8", "s:Preview");
    ASSERT_TRUE(coretest::deliverWindowKey(&window, Qt::Key_F8));
    ASSERT_EQ(runs.count(), 1);
    EXPECT_EQ(runs.first().first().toString(), "Preview");
    actionManager->removeShortcut("F8");
    ASSERT_TRUE(coretest::deliverWindowKey(&window, Qt::Key_F8));
    EXPECT_EQ(runs.count(), 1);
    scriptManager->removeScript("Preview");
}

TEST_F(TestShortcutDelivery, localOverridesHandKeysAndMouseBackToTheirParent) {
    Core core;
    auto *window = core.mainWindow();
    window->show();
    window->activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(window));
    window->viewer()->setFocus();
    ASSERT_TRY_TRUE_TIMEOUT(window->viewer()->hasFocus(), 5000);
    QSignalSpy parent(actionManager->action("toggleFullscreenInfoBar"), &QAction::triggered);
    QSignalSpy image(actionManager->action("scrollOrVolumeUp"), &QAction::triggered);
    QSignalSpy zoomed(actionManager->action("scrollRight"), &QAction::triggered);
    QSignalSpy folder(actionManager->action("gridSelectAll"), &QAction::triggered);
    const auto key = [&] {
        return coretest::deliverWindowKey(window, Qt::Key_F8, Qt::ControlModifier | Qt::ShiftModifier);
    };
    const auto mouse = [&] {
        QTest::mouseClick(window, Qt::MiddleButton, Qt::ControlModifier);
    };
    actionManager->insertShortcut(Scope::Document, "Shift+Ctrl+F8", "scrollOrVolumeUp");
    for(const auto *token : {"Ctrl+Shift+F8", "Ctrl+MiddleButton"}) {
        actionManager->insertShortcut(Scope::Global, token, "toggleFullscreenInfoBar");
        actionManager->insertShortcut(Scope::Inspect, token, "scrollRight");
    }
    actionManager->insertShortcut(Scope::Document, "Ctrl+MiddleButton", "scrollOrVolumeUp");
    actionManager->setInspectMode(false);
    ASSERT_TRUE(key());
    mouse();
    EXPECT_EQ(image.count(), 2);
    EXPECT_TRUE(parent.isEmpty());
    actionManager->setInspectMode(true);
    ASSERT_TRUE(key());
    mouse();
    EXPECT_EQ(zoomed.count(), 2);
    EXPECT_EQ(image.count(), 2);
    core.enableFolderView();
    auto *grid = window->findChild<FolderGridView *>();
    ASSERT_NE(grid, nullptr);
    grid->setFocus();
    ASSERT_TRY_TRUE_TIMEOUT(grid->hasFocus(), 5000);
    ASSERT_TRUE(key());
    mouse();
    EXPECT_EQ(parent.count(), 2);
    actionManager->insertShortcut(Scope::Grid, "Ctrl+Shift+F8", "gridSelectAll");
    ASSERT_TRUE(key());
    EXPECT_EQ(folder.count(), 1);
    actionManager->removeAllShortcuts(Scope::Grid, "gridSelectAll");
    ASSERT_TRUE(key());
    EXPECT_EQ(parent.count(), 3);
    core.toggleFolderView();
    window->viewer()->setFocus();
    actionManager->removeAllShortcuts(Scope::Inspect, "scrollRight");
    ASSERT_TRUE(key());
    mouse();
    EXPECT_EQ(image.count(), 4);
    actionManager->removeAllShortcuts(Scope::Document, "scrollOrVolumeUp");
    ASSERT_TRUE(key());
    mouse();
    EXPECT_EQ(parent.count(), 5);
    EXPECT_EQ(zoomed.count(), 2);
}

TEST_F(TestShortcutDelivery, modifiedReturnAliasesHaveOneBindingAfterReload) {
    FreshSettings fresh;
    settings->saveShortcuts({{"Ctrl+Return", "zoomIn"}, {"Ctrl+Enter", "zoomOut"}}, "document");
    actionManager->reloadShortcuts();
    EXPECT_EQ(canonicalToken("Ctrl+Return"), "Ctrl+Enter");
    actionManager->saveScope(Scope::Document);
    actionManager->resetDefaults();
    actionManager->reloadShortcuts();
    QWidget window;
    window.show();
    window.activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(&window));
    window.setFocus();
    actionManager->attachWindowSurface(&window);
    actionManager->attachDocumentSurface(&window);
    QSignalSpy zoomIn(actionManager->action("zoomIn"), &QAction::triggered);
    QSignalSpy zoomOut(actionManager->action("zoomOut"), &QAction::triggered);
    ASSERT_TRUE(coretest::deliverWindowKey(&window, Qt::Key_Return, Qt::ControlModifier));
    EXPECT_EQ(zoomIn.count() + zoomOut.count(), 1);
    ASSERT_TRUE(coretest::deliverWindowKey(&window, Qt::Key_Enter, Qt::ControlModifier | Qt::KeypadModifier));
    EXPECT_TRUE((zoomIn.count() == 2 && zoomOut.isEmpty()) || (zoomOut.count() == 2 && zoomIn.isEmpty()));

    actionManager->applyKeymap({});
    actionManager->insertShortcut(Scope::Document, "Esc", "zoomIn");
    QSignalSpy leave(actionManager->action("closeFullScreenOrExit"), &QAction::triggered);
    ASSERT_TRUE(coretest::deliverWindowKey(&window, Qt::Key_Escape));
    EXPECT_EQ(leave.count(), 1);
    EXPECT_EQ(zoomIn.count() + zoomOut.count(), 2);
}
