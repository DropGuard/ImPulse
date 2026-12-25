// Shortcut lookup and fallback. Real Qt delivery is in shortcut_delivery_tests.
#include "gtest_qt.h"
#include <QSignalSpy>
#include <QApplication>

#include "core_test_helpers.h"
#include "testhelpers.h"
#include "core.h"
#include "components/actionmanager/actionmanager.h"

class TestShortcutResolver : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;
};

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
    actionManager->setDocumentActive(false);
    EXPECT_EQ(actionManager->actionForToken(token), "exit");
    actionManager->setDocumentActive(true);
    actionManager->removeAllShortcuts(Scope::Inspect, "scrollLeft");
    EXPECT_EQ(actionManager->actionForToken(token), "prevImage");
    actionManager->removeAllShortcuts(Scope::Document, "prevImage");
    EXPECT_EQ(actionManager->actionForToken(token), "exit");

    // restore the family to its defaults for the rest of the suite
    actionManager->removeAllShortcuts(Scope::Global, QStringLiteral("exit"));
    actionManager->removeAllShortcuts(Scope::Inspect, QStringLiteral("scrollLeft"));
    actionManager->resetDefaults();
    actionManager->setDocumentActive(true);
    actionManager->setInspectMode(false);
}

// The one token->sequence expansion every reader shares: "Enter" claims
// both Returns, and a non-Qt token expands to nothing rather than to a
// guess.
TEST_F(TestShortcutResolver, tokenExpansionIsTheSharedOne) {
    const QList<QKeySequence> enter = ActionManager::sequencesForToken(QStringLiteral("Enter"));
    EXPECT_EQ(enter.size(), 2);
    EXPECT_TRUE(enter.contains(QKeySequence(Qt::Key_Return)));
    EXPECT_TRUE(enter.contains(QKeySequence(Qt::Key_Enter)));

    EXPECT_TRUE(ActionManager::sequencesForToken(QStringLiteral("Ctrl+S")).size() == 1);
    EXPECT_EQ(ActionManager::sequencesForToken(QStringLiteral("Ctrl+S")).constFirst(),
              QKeySequence::fromString(QStringLiteral("Ctrl+S")));
}

TEST_F(TestShortcutResolver, tokenWalkAnswersThroughTheSameTables) {
    const QString path = QDir(m_home.path()).filePath("a.png");
    ASSERT_TRUE(makeImageFile(path, QSize(8, 8)));
    Core core;
    ASSERT_TRUE(core.loadPath(path));
    ASSERT_TRY_TRUE_TIMEOUT(core.isSettled(), 10000);
    auto *window = core.mainWindow();
    window->show();
    window->activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(window));
    window->viewer()->setFocus();
    EXPECT_EQ(actionManager->actionForToken("Right"), "nextImage");
    EXPECT_EQ(actionManager->actionForToken("Ctrl+V"), "pasteFile");
    EXPECT_EQ(actionManager->actionForToken("Backspace"), "toggleFolderView");
    core.enableFolderView();
    auto *grid = window->findChild<FolderGridView *>();
    ASSERT_NE(grid, nullptr);
    grid->setFocus();
    ASSERT_TRY_TRUE_TIMEOUT(grid->hasFocus(), 5000);
    EXPECT_EQ(actionManager->actionForToken("Right"), "gridSelectNext");
    EXPECT_EQ(actionManager->actionForToken("Ctrl+V"), "pasteFilesHere");
    EXPECT_EQ(actionManager->actionForToken("Backspace"), "goUp");
    EXPECT_TRUE(actionManager->actionForToken("WheelDown").isEmpty());
    core.toggleFolderView();

    // the dispatch leg fires the action the walk named
    QSignalSpy next(actionManager->action("nextImage"), &QAction::triggered);
    EXPECT_TRUE(actionManager->invokeActionForShortcut(QStringLiteral("WheelDown")));
    EXPECT_EQ(next.count(), 1);
    // an unbound token dispatches nothing and reports the miss
    EXPECT_TRUE(!actionManager->invokeActionForShortcut(QStringLiteral("F13")));
    EXPECT_EQ(next.count(), 1);
}

TEST_F(TestShortcutResolver, fixedNavigationKeysCannotBeReassignedGlobally) {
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
