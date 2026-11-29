// The shortcut resolver's own surface: which table answers a token or a key
// sequence, the one token->sequence expansion every reader shares, and the
// disjointness precondition the resolver's simplicity stands on. What is
// deliberately NOT here any more is a caller-declared surface rank - the
// keyboard left this path entirely, and a focused surface ranks by claiming
// its keys back before dispatch ever reaches this code. Delivery through
// Qt's shortcut map lives in shortcut_delivery_tests.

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
#include "components/directorymanager/enginebridge.h"
#include "components/workerpool/workerpool.h"
#include "components/scriptmanager/scriptmanager.h"
#include "utils/inputmap.h"
#include "gui/dialogs/settingsdialog.h"
#include "actions_table.h"
#include "gui/folderview/folderview.h"
#include "gui/folderview/folderview.h"
#include "gui/customwidgets/iconbutton.h"
class TestShortcutResolver : public ::testing::Test {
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

// The resolution order of the pointer funnel: the armed inspect layer, then
// the global table. What is deliberately NOT here any more is a
// caller-declared surface rank — the keyboard left this path entirely, and
// a focused surface ranks by claiming its keys back (QShortcuts plus
// ShortcutOverride) before dispatch ever reaches this code. That is pinned
// where it lives: gridFocusAnswersThroughTheGridsTable and
// windowDeliveryFiresTheProjectedAction.
//
// So this test now pins what the funnel still owns: the inspect layer
// overrides the global table for its keys, and disarm gives them back.
// Each layer is heard through its own signal, so the assertion is on what
// FIRED, not on what returned. The arming runs through the real MW
// observer and the viewer's fit state, hence this suite stays on
// QApplication-under-offscreen rather than going headless.
TEST_F(TestShortcutResolver, pointerFunnelResolvesInspectThenGlobal) {
    Core core;
    EXPECT_TRUE(core.loadPath(QDir(m_alpha).filePath("a.png")));
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.isSettled();
        },
        10000));
    core.mainWindow()->fitOriginal(); // arms the inspect scope through the real observer
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.mainWindow()->viewer()->fitMode() == FIT_ORIGINAL;
        },
        5000));
    EXPECT_EQ(core.mainWindow()->viewer()->fitMode(), FIT_ORIGINAL);

    QSignalSpy next(actionManager->action("nextImage"), &QAction::triggered);
    QSignalSpy scroll(actionManager->action("scrollLeft"), &QAction::triggered);

    // armed: the document view's inspect variant answers Left
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Left)), QStringLiteral("scrollLeft"));
    EXPECT_TRUE(actionManager->invokeAction(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Left))));
    EXPECT_EQ(scroll.count(), 1);
    EXPECT_EQ(next.count(), 0);

    // disarmed, the same key is the document view's own walk
    core.mainWindow()->fitWindow();
    EXPECT_TRUE(QTest::qWaitFor(
        [&] {
            return core.mainWindow()->viewer()->fitMode() == FIT_WINDOW;
        },
        5000));
    EXPECT_EQ(core.mainWindow()->viewer()->fitMode(), FIT_WINDOW);
    QSignalSpy prev(actionManager->action("prevImage"), &QAction::triggered);
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Left)), QStringLiteral("prevImage"));
    EXPECT_TRUE(actionManager->invokeAction(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Left))));
    EXPECT_EQ(prev.count(), 1);
    EXPECT_EQ(scroll.count(), 1);
}

// Pointer tokens never ride QShortcutMap, so they have no projection to
// prove: what can be wrong is the RESOLUTION ORDER, which is code and was
// pinned by nothing. The order is inspect -> document -> global, and the
// last step is not decoration: the global table is the folder view's
// fallback for a pointer token (documentActive is false there), which is
// why enforceDisjointness deliberately does NOT erase a global entry a
// scope also holds. Both halves are asserted here — the ordering, and the
// fallback existing at all.
TEST_F(TestShortcutResolver, pointerTokensResolveInOrderAndKeepTheirGlobalFallback) {
    const QString token = QStringLiteral("WheelUp");
    EXPECT_TRUE(actionManager->tableForPublic(Scope::Document).value(token) == QLatin1String("prevImage"))
        << "the fixture assumes the document table owns WheelUp";

    // 1. the document scope answers while the document view is live
    actionManager->setInspectMode(false);
    actionManager->setDocumentActive(true);
    EXPECT_EQ(actionManager->actionForToken(token), QStringLiteral("prevImage"));

    // 2. the global table is the fallback when no scope is live — the
    // binding this test plants exists only for the duration of the test
    actionManager->insertShortcut(Scope::Global, token, QStringLiteral("exit"));
    actionManager->setDocumentActive(false);
    EXPECT_EQ(actionManager->actionForToken(token), QStringLiteral("exit"));
    // and it did not have to be erased to coexist with the scope claim
    EXPECT_EQ(actionManager->tableForPublic(Scope::Global).value(token), QStringLiteral("exit"));
    EXPECT_EQ(actionManager->tableForPublic(Scope::Document).value(token), QStringLiteral("prevImage"));

    // 3. the armed inspect layer outranks the document table
    actionManager->setDocumentActive(true);
    actionManager->insertShortcut(Scope::Inspect, token, QStringLiteral("scrollLeft"));
    actionManager->setInspectMode(true);
    EXPECT_EQ(actionManager->actionForToken(token), QStringLiteral("scrollLeft"));
    actionManager->setInspectMode(false);
    EXPECT_EQ(actionManager->actionForToken(token), QStringLiteral("prevImage"));

    // restore the family to its defaults for the rest of the suite
    actionManager->removeAllShortcuts(Scope::Global, QStringLiteral("exit"));
    actionManager->removeAllShortcuts(Scope::Inspect, QStringLiteral("scrollLeft"));
    actionManager->resetDefaults();
    actionManager->setDocumentActive(true);
    actionManager->setInspectMode(false);
}

// The armed inspect layer replaces the global claims for its keys and
// gives them back on disarm — the projection's answer to "fit original
// pans with the arrows instead of changing images".
// The contract the resolver's simplicity stands on: the global table can
// never hold a token a scope owns (enforceDisjointness runs on every
// commit), so actionForKeySequence needs no de-claim pass — asking the
// tables in focus order IS the answer. Pinned here so a future change to
// either side breaks this test, not the dispatch.
TEST_F(TestShortcutResolver, resolverAnswersTheLiveTableWithoutADeclaimPass) {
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
    sendFocus(grid, QEvent::FocusIn);

    // the grid's token is absent from the global table even while the
    // grid is live — disjointness is unconditional, not focus-dependent
    EXPECT_TRUE(!actionManager->tableForPublic(Scope::Global).contains(QStringLiteral("Right")));
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Right)), QStringLiteral("gridSelectNext"));

    sendFocus(grid, QEvent::FocusOut);
    EXPECT_EQ(actionManager->actionForKeySequence(QKeySequence(Qt::Key_Right)), QStringLiteral("nextImage"));
}

// The one token->sequence expansion every reader shares: "Enter" claims
// both Returns, and a non-Qt token expands to nothing rather than to a
// guess. The crop overlay's save-chord veto and the rename overlay's
// filter read through this — a second spelling here would desync them.
TEST_F(TestShortcutResolver, tokenExpansionIsTheSharedOne) {
    const QList<QKeySequence> enter = ActionManager::sequencesForToken(QStringLiteral("Enter"));
    EXPECT_EQ(enter.size(), 2);
    EXPECT_TRUE(enter.contains(QKeySequence(Qt::Key_Return)));
    EXPECT_TRUE(enter.contains(QKeySequence(Qt::Key_Enter)));

    EXPECT_TRUE(ActionManager::sequencesForToken(QStringLiteral("Ctrl+S")).size() == 1);
    EXPECT_EQ(ActionManager::sequencesForToken(QStringLiteral("Ctrl+S")).constFirst(),
              QKeySequence::fromString(QStringLiteral("Ctrl+S")));
}

// The token walk's contract, after the merge: invokeActionForShortcut
// answers through actionForToken — the same tables, order and gates
// actionForKeySequence runs, with the pointer-token exception (the grid
// gate asks which surface holds keyboard focus; a pointer event reaching
// the funnel was not consumed by any surface, so it has no surface to
// rank). The dispatch leg is heard through its own signal; the lookup
// leg is asserted by name.
TEST_F(TestShortcutResolver, tokenWalkAnswersThroughTheSameTables) {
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

    // keyboard token, grid unfocused: the document table answers
    sendFocus(grid, QEvent::FocusOut);
    EXPECT_EQ(actionManager->actionForToken(QStringLiteral("Right")), QStringLiteral("nextImage"));
    EXPECT_EQ(actionManager->actionForToken(QStringLiteral("Ctrl+V")), QStringLiteral("pasteFile"));

    // keyboard token, grid focused: the grid's table answers — the same
    // gate actionForKeySequence applies
    sendFocus(grid, QEvent::FocusIn);
    EXPECT_EQ(actionManager->actionForToken(QStringLiteral("Right")), QStringLiteral("gridSelectNext"));
    EXPECT_EQ(actionManager->actionForToken(QStringLiteral("Ctrl+V")), QStringLiteral("pasteFilesHere"));
    sendFocus(grid, QEvent::FocusOut);

    // the pointer exception: WheelDown answers the document table even
    // while the grid holds focus — the gate is a keyboard-focus question,
    // and the wheel event the funnel sees was not consumed by any surface
    sendFocus(grid, QEvent::FocusIn);
    EXPECT_EQ(actionManager->actionForToken(QStringLiteral("WheelDown")), QStringLiteral("nextImage"));
    sendFocus(grid, QEvent::FocusOut);

    // the dispatch leg fires the action the walk named
    QSignalSpy next(actionManager->action("nextImage"), &QAction::triggered);
    EXPECT_TRUE(actionManager->invokeActionForShortcut(QStringLiteral("WheelDown")));
    EXPECT_EQ(next.count(), 1);
    // an unbound token dispatches nothing and reports the miss
    EXPECT_TRUE(!actionManager->invokeActionForShortcut(QStringLiteral("F13")));
    EXPECT_EQ(next.count(), 1);
}

// The one-key-one-surface law holds against the editor and the config,
// not just the defaults: a token a scope table claims cannot enter the
// global table. addShortcut is the editor's insert door; initShortcuts
// runs the same drop after readShortcuts for configs saved by older
// releases (which carry the pre-split global table, Enter included).
// A dropped entry must not reach the projection either — the ambiguity
// never gets to QShortcutMap.
TEST_F(TestShortcutResolver, globalTableRefusesTokensOwnedByScopes) {
    const QMap<QString, QString> before = actionManager->tableForPublic(Scope::Global);

    // Enter: the grid's and the doc's; Right: the doc's and the grid's
    actionManager->addShortcut(QStringLiteral("Enter"), QStringLiteral("exit"));
    actionManager->addShortcut(QStringLiteral("Right"), QStringLiteral("exit"));
    EXPECT_TRUE(!actionManager->tableForPublic(Scope::Global).contains(QStringLiteral("Enter")));
    EXPECT_TRUE(!actionManager->tableForPublic(Scope::Global).contains(QStringLiteral("Right")));
    EXPECT_TRUE(!actionManager->action("exit")->shortcuts().contains(QKeySequence(Qt::Key_Return)));
    EXPECT_TRUE(!actionManager->action("exit")->shortcuts().contains(QKeySequence(Qt::Key_Right)));

    // a token nobody scopes still lands — the door is narrow, not shut
    actionManager->addShortcut(QStringLiteral("F13"), QStringLiteral("exit"));
    EXPECT_TRUE(actionManager->tableForPublic(Scope::Global).contains(QStringLiteral("F13")));
    EXPECT_TRUE(actionManager->action("exit")->shortcuts().contains(QKeySequence(Qt::Key_F13)));
    actionManager->removeShortcut(QStringLiteral("F13"));

    EXPECT_EQ(actionManager->tableForPublic(Scope::Global), before);
}
