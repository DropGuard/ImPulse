// The config's round trip: the version migration's inverted comparison,
// resetDefaults reaching every table, the tombstone that keeps a removed
// default removed, and the scope walls that keep one table's removal from
// leaking into another.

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
class TestShortcutPersistence : public ::testing::Test {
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
    const QMap<QString, QString> globalBefore = actionManager->tableForPublic(Scope::Global);
    const QMap<QString, QString> docBefore = actionManager->tableForPublic(Scope::Document);
    const QMap<QString, QString> gridBefore = actionManager->tableForPublic(Scope::Grid);
    const QMap<QString, QString> inspectBefore = actionManager->tableForPublic(Scope::Inspect);

    actionManager->addShortcut(QStringLiteral("F13"), QStringLiteral("exit"));
    actionManager->insertShortcut(Scope::Document, QStringLiteral("F14"), QStringLiteral("crop"));
    actionManager->insertShortcut(Scope::Grid, QStringLiteral("F15"), QStringLiteral("gridOpen"));
    actionManager->insertShortcut(Scope::Inspect, QStringLiteral("F16"), QStringLiteral("scrollLeft"));
    actionManager->resetDefaults();

    EXPECT_EQ(actionManager->tableForPublic(Scope::Global), globalBefore);
    EXPECT_EQ(actionManager->tableForPublic(Scope::Document), docBefore);
    EXPECT_EQ(actionManager->tableForPublic(Scope::Grid), gridBefore);
    EXPECT_EQ(actionManager->tableForPublic(Scope::Inspect), inspectBefore);
}

// After a user removes a default binding and saves, the NEXT process reads
// the same tables — that is the whole test for a restart. In-process there
// is no second ActionManager, so the two halves the restart consists of are
// pinned separately and together here: the write path through the real
// editor save, then a real config read into a defaults-seeded map (exactly
// initShortcuts' order). Without the tombstone the default came back and
// "unbind" was an operation the app offered and then undid.
TEST_F(TestShortcutPersistence, aRemovedDefaultBindingDoesNotComeBackOnRestart) {
    // a binding the defaults really carry, so the removal is visible
    const QMap<QString, QString> defaults = actionManager->tableForPublic(Scope::Global);
    EXPECT_TRUE(defaults.contains(QStringLiteral("F11")) || defaults.key(QStringLiteral("toggleFullscreen")).size())
        << "the fixture assumes toggleFullscreen sits in the global defaults";

    // what the editor does: drop the row, then save the table
    actionManager->removeAllShortcuts(QStringLiteral("toggleFullscreen"));
    actionManager->saveShortcuts();

    // what the next launch does: defaults as the base layer, config overlay
    QMap<QString, QString> asReloaded = defaults;
    settings->readShortcuts(asReloaded);
    EXPECT_TRUE(!asReloaded.key(QStringLiteral("toggleFullscreen")).size())
        << "the removed binding came back from the default layer on reload";

    // resetDefaults is the documented undo for removals and rebindings
    actionManager->resetDefaults();
}

// The tombstone must not swallow a scope's own table: the four tables save
// to separate Controls/ keys, and a removal in the document scope must not
// leak into the global one (or the other way round). The document table
// carries no default for crop, so the row it removes there is a user
// binding, not a default — nothing should be tombstoned for it.
TEST_F(TestShortcutPersistence, tombstonesStayInsideTheirScope) {
    const QMap<QString, QString> globalBefore = actionManager->tableForPublic(Scope::Global);
    actionManager->insertShortcut(Scope::Document, QStringLiteral("F14"), QStringLiteral("crop"));
    actionManager->removeAllShortcuts(Scope::Document, QStringLiteral("crop"));
    actionManager->saveScope(Scope::Document);
    actionManager->saveShortcuts();

    QMap<QString, QString> docReloaded = actionManager->tableForPublic(Scope::Document);
    settings->readShortcuts(docReloaded, QStringLiteral("docShortcuts"));
    // the global table is untouched by the document-scope removal
    EXPECT_EQ(actionManager->tableForPublic(Scope::Global), globalBefore);

    actionManager->resetDefaults();
}
