// The config's round trip: the version migration's inverted comparison,
// resetDefaults reaching every table, the tombstone that keeps a removed
// default removed, and the scope walls that keep one table's removal from
// leaking into another.

#include "gtest_qt.h"

#include "stack_test_helpers.h"
#include "testhelpers.h"
#include "core.h"
#include "settings.h"
#include "components/actionmanager/actionmanager.h"
#include "components/scriptmanager/scriptmanager.h"
#include "gui/dialogs/settingsdialog.h"

import impulse.runtime;

class TestShortcutPersistence : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;
};

// Core::onUpdate: the version-migration path, run from the constructor when
// firstRun is off and appVersion differs from the stored version. The
// pre-1.0.1 binding rewrites retired with the rename — ImPulse has no
// released ancestor whose users carry those formats, and the only
// population that could ever arrive with them was hypothetical. What the
// path still does is record the version, and the trigger is 'different'
// rather than 'greater': a qimgv 1.0.3 past compares as a numeric
// downgrade against 0.1.0, and the migration must fire for it anyway —
// that inverted comparison is exactly what this pin guards. lastVer is
// read back through the K_LastVer* rows, so this also pins that those
// rows serve a written value. ActionManager is a process-wide singleton,
// so its shortcut map is snapshotted and put back.
TEST_F(TestShortcutPersistence, versionMigrationRecordsTheVersionFromAnInheritedPast) {
    FreshSettings fresh;
    const QMap<QString, QString> snapshot = actionManager->tableForPublic(Scope::Global);

    settings->setFirstRun(false);
    QVersionNumber inherited(1, 0, 3);
    settings->setLastVersion(inherited);
    EXPECT_EQ(settings->lastVersion(), inherited); // the rows serve what was written

    {
        Core core; // the constructor is what decides to migrate
    }

    EXPECT_EQ(settings->lastVersion(), appVersion);

    // put the singleton back the way the rest of the suite expects it
    actionManager->removeAllShortcuts();
    for(auto it = snapshot.constBegin(); it != snapshot.constEnd(); ++it)
        actionManager->addShortcut(it.key(), it.value());
}

// resetDefaults restores every table — the document table joined the
// family in the view split and the reset left it behind, so the keymap
// editor's reset button could not undo a document-scope rebinding
TEST_F(TestShortcutPersistence, resetDefaultsRestoresEveryTable) {
    const auto before = actionManager->keymap();

    actionManager->addShortcut(QStringLiteral("F13"), QStringLiteral("exit"));
    actionManager->insertShortcut(Scope::Document, QStringLiteral("F14"), QStringLiteral("crop"));
    actionManager->insertShortcut(Scope::Grid, QStringLiteral("F15"), QStringLiteral("gridSelectAll"));
    actionManager->insertShortcut(Scope::Inspect, QStringLiteral("F16"), QStringLiteral("scrollLeft"));
    actionManager->resetDefaults();

    EXPECT_EQ(actionManager->keymap(), before);
}

TEST_F(TestShortcutPersistence, editorSaveSurvivesStartupInEveryScope) {
    FreshSettings fresh;
    auto expected = actionManager->defaultKeymap();
    expected[Scope::Global].remove(QStringLiteral("F11"));
    expected[Scope::Document].remove(QStringLiteral("X"));
    expected[Scope::Document].insert(QStringLiteral("F7"), QStringLiteral("crop"));
    expected[Scope::Document].remove(QStringLiteral("L"));
    expected[Scope::Document].insert(QStringLiteral("F8"), QStringLiteral("quickCopy"));
    expected[Scope::Grid].insert(QStringLiteral("F7"), QStringLiteral("gridSelectAll"));
    expected[Scope::Inspect].insert(QStringLiteral("F7"), QStringLiteral("scrollRight"));
    actionManager->applyKeymap(expected);
    SettingsDialog dialog;
    dialog.saveSettings();
    settings->sync();
    actionManager->resetDefaults();
    actionManager->reloadShortcuts();
    for(Scope scope : kAllScopes)
        EXPECT_EQ(actionManager->tableForPublic(scope), expected[scope]);
    actionManager->resetDefaults();
}

TEST_F(TestShortcutPersistence, previousScopeTablesKeepOverridesAndUnbindingsAcrossApply) {
    FreshSettings fresh;
    auto store = confStoreHandle(QCoreApplication::applicationName());
    store.setValue("Controls/all", QStringList{"save=Shift+Del", "-removeFile", "-exit"});
    store.setValue("Controls/document",
                   QStringList{"discardEdits=Ctrl+Z", "toggleFitMode=Space", "scrollUp=Up", "scrollDown=Down",
                               "folderView=Backspace", "crop=F7", "save=L", "saveAs=MiddleButton", "-print"});
    store.setValue("Controls/grid", QStringList{"gridSelectAll=F8"});
    store.setValue("Controls/inspect", QStringList{"scrollRight=F9"});
    store.sync();
    actionManager->reloadShortcuts();
    const auto &doc = actionManager->tableForPublic(Scope::Document);
    EXPECT_EQ(doc.value("Ctrl+Z"), "undoEdit");
    EXPECT_EQ(doc.value("Space"), "playPauseOrFit");
    EXPECT_EQ(doc.value("Up"), "scrollOrVolumeUp");
    EXPECT_EQ(doc.value("Down"), "scrollOrVolumeDown");
    EXPECT_EQ(doc.value("Backspace"), "toggleFolderView");
    EXPECT_EQ(doc.value("F7"), "crop");
    EXPECT_EQ(doc.value("L"), "quickCopy");
    EXPECT_FALSE(doc.contains("MiddleButton"));
    EXPECT_FALSE(actionManager->action("save"));
    EXPECT_FALSE(actionManager->action("saveAs"));
    EXPECT_FALSE(doc.contains("Ctrl+P"));
    EXPECT_FALSE(actionManager->tableForPublic(Scope::Global).contains("Shift+Del"));
    EXPECT_FALSE(actionManager->tableForPublic(Scope::Global).contains("Ctrl+Q"));
    EXPECT_EQ(actionManager->tableForPublic(Scope::Grid).value("F8"), "gridSelectAll");
    EXPECT_EQ(actionManager->tableForPublic(Scope::Inspect).value("F9"), "scrollRight");

    const auto loaded = actionManager->keymap();
    SettingsDialog dialog;
    dialog.saveSettings();
    settings->sync();
    actionManager->resetDefaults();
    actionManager->reloadShortcuts();
    EXPECT_EQ(actionManager->keymap(), loaded);
    actionManager->resetDefaults();
}

TEST_F(TestShortcutPersistence, resetClearsOnlyUserOverridesAndDoesNotImportOldSettings) {
    FreshSettings fresh;
    settings->saveShortcuts({{"F7", "crop"}}, QStringLiteral("docShortcuts"));
    actionManager->removeAllShortcuts(Scope::Document, QStringLiteral("crop"));
    actionManager->saveScope(Scope::Document);
    actionManager->resetDefaults();
    actionManager->reloadShortcuts();
    EXPECT_TRUE(actionManager->tableForPublic(Scope::Document).key("crop").isEmpty());
    actionManager->resetDefaults();
    actionManager->saveScope(Scope::Document);
    actionManager->reloadShortcuts();
    EXPECT_EQ(actionManager->keymap(), actionManager->defaultKeymap());
}

TEST_F(TestShortcutPersistence, fixedKeysAndInternalActionsStayOutsideTheEditableMap) {
    FreshSettings fresh;
    scriptManager->addScript("Preview", Script("preview %file%"));
    settings->saveShortcuts({{"Esc", "s:Preview"}, {"Enter", "exit"}, {"F7", "gridSelectNext"}}, "all");
    settings->saveShortcuts({{"Return", "exit"},
                             {"Num+Enter", "s:Preview"},
                             {"F8", "gridOpen"},
                             {"F9", "goUp"},
                             {"F10", "gridSelectAll"},
                             {"F11", "closeFullScreenOrExit"}},
                            "document");
    settings->saveShortcuts({{"Enter", "s:Preview"},
                             {"Right", "exit"},
                             {"F7", "gridPageUp"},
                             {"F8", "crop"},
                             {"F9", "toggleMute"},
                             {"F10", "zoomIn"},
                             {"WheelUp", "goUp"}},
                            "grid");
    settings->saveShortcuts({{"Esc", "exit"}, {"Return", "s:Preview"}, {"F9", "sortBySize"}}, "inspect");
    actionManager->reloadShortcuts();
    actionManager->insertShortcut(Scope::Grid, "F8", "gridOpen");
    actionManager->insertShortcut(Scope::Document, "L", "gridSelectNext");
    EXPECT_EQ(actionManager->keymap(), actionManager->defaultKeymap());
    EXPECT_EQ(actionManager->actionForToken("Return"), "toggleFolderView");
    EXPECT_EQ(actionManager->actionForToken("Esc"), "closeFullScreenOrExit");
    scriptManager->removeScript("Preview");
}
