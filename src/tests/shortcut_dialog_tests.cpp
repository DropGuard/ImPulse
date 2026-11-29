// The settings dialog's keymap page and script list, driven through their
// public slots: sections render apart and save apart, offers render gray
// and are ignored by save, and deleting a script unbinds it from every
// table it lives in - the sweep that once forgot the document table.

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
class TestShortcutDialog : public ::testing::Test {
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

// Deleting a script must unbind it from EVERY table it lives in. The
// three-table sweep that did this forgot the document table — the same
// shape the conflict checker had forgotten once before — so a script
// bound in the document view survived the deletion and kept firing an
// action the user had just removed.
//
// This drives the REAL path (SettingsDialog::removeScript, invoked by its
// slot name) rather than the door it uses: a pin that calls the door only
// proves the door works, and the bug was in the caller.
TEST_F(TestShortcutDialog, deletingAScriptUnbindsItFromEveryScope) {
    const QString scriptName = QStringLiteral("scope-pin-script");
    const QString action = QStringLiteral("s:") + scriptName;
    scriptManager->addScript(scriptName, Script(QStringLiteral("/bin/true")));

    for(Scope scope : kAllScopes) {
        // one distinct key per scope so the bindings cannot collide
        const QString key = QStringLiteral("Ctrl+Alt+F") + QString::number(static_cast<int>(scope) + 1);
        actionManager->insertShortcut(scope, key, action);
        EXPECT_EQ(actionManager->tableForPublic(scope).value(key), action);
    }

    // the editor's own removal path, with the script selected in its list
    SettingsDialog dialog;
    dialog.readSettings();
    auto *scripts = dialog.findChild<QListWidget *>(QStringLiteral("scriptsListWidget"));
    EXPECT_TRUE(scripts) << "the scripts list did not materialize";
    int scriptRow = -1;
    for(int r = 0; r < scripts->count(); r++)
        if(scripts->item(r)->text() == scriptName)
            scriptRow = r;
    EXPECT_TRUE(scriptRow >= 0) << "the script was not listed";
    scripts->setCurrentRow(scriptRow);
    EXPECT_TRUE(QMetaObject::invokeMethod(&dialog, "removeScript", Qt::DirectConnection));

    for(Scope scope : kAllScopes) {
        const QMap<QString, QString> &table = actionManager->tableForPublic(scope);
        for(auto it = table.constBegin(); it != table.constEnd(); ++it)
            EXPECT_TRUE(it.value() != action)
                << qPrintable(QStringLiteral("a deleted script is still bound in scope ") + scopeTag(scope));
    }
    scriptManager->removeScript(scriptName);
}

// The keymap page renders as scenarios: one section per scope under a
// header row, and a row saves into the table its section stands for.
// The render half is pinned through readSettings (a public slot); the
// save half through saveShortcuts (public on the same seam) — an
// injected grid row must land in the grid table and nowhere else, and
// the cycle must otherwise be an identity.
TEST_F(TestShortcutDialog, shortcutDialogSectionsRenderAndSaveApart) {
    const QMap<QString, QString> gridSnapshot = actionManager->tableForPublic(Scope::Grid);
    const int globalBefore = actionManager->tableForPublic(Scope::Global).size();
    const int gridBefore = gridSnapshot.size();
    const int inspectBefore = actionManager->tableForPublic(Scope::Inspect).size();
    const int docBefore = actionManager->tableForPublic(Scope::Document).size();

    SettingsDialog dialog;
    dialog.readSettings();
    auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("shortcutsTableWidget"));
    EXPECT_TRUE(table) << "the shortcuts table did not materialize";
    int headers = 0, global = 0, grid = 0, inspect = 0, document = 0;
    for(int r = 0; r < table->rowCount(); r++) {
        QTableWidgetItem *item = table->item(r, 0);
        const QString tag = item ? item->data(Qt::UserRole).toString() : QString();
        // count only rows that carry a key: the section also offers the
        // scope's unbound actions as gray rows with an empty cell
        if(tag.isEmpty())
            headers++;
        else if(table->item(r, 1)->text().isEmpty())
            continue;
        else if(tag == QLatin1String("all"))
            global++;
        else if(tag == QLatin1String("grid"))
            grid++;
        else if(tag == QLatin1String("document"))
            document++;
        else if(tag == QLatin1String("inspect"))
            inspect++;
    }
    EXPECT_EQ(headers, static_cast<int>(std::size(kAllScopes))); // one section per scope
    EXPECT_EQ(global, globalBefore);
    EXPECT_EQ(grid, gridBefore);
    EXPECT_EQ(document, docBefore);
    EXPECT_EQ(inspect, inspectBefore);

    // an injected row in the grid section saves into the grid table only
    const int injectRow = table->rowCount();
    table->insertRow(injectRow);
    QTableWidgetItem *actionItem = new QTableWidgetItem(QStringLiteral("Select last"));
    // the row's identity is the tooltip (the registry name); the visible
    // cell is a display name, which a translated UI changes
    actionItem->setToolTip(QStringLiteral("gridSelectLast"));
    actionItem->setData(Qt::UserRole, QStringLiteral("grid"));
    table->setItem(injectRow, 0, actionItem);
    table->setItem(injectRow, 1, new QTableWidgetItem(QStringLiteral("F7")));

    dialog.saveShortcuts();

    EXPECT_EQ(actionManager->tableForPublic(Scope::Global).size(), globalBefore);
    EXPECT_EQ(actionManager->tableForPublic(Scope::Inspect).size(), inspectBefore);
    EXPECT_EQ(actionManager->tableForPublic(Scope::Document).size(), docBefore);
    EXPECT_EQ(actionManager->tableForPublic(Scope::Grid).size(), gridBefore + 1);
    EXPECT_EQ(actionManager->tableForPublic(Scope::Grid).value(QStringLiteral("F7")), QStringLiteral("gridSelectLast"));

    // put the manager back the way the rest of the suite expects it
    actionManager->removeAllShortcuts(Scope::Grid);
    for(auto it = gridSnapshot.constBegin(); it != gridSnapshot.constEnd(); ++it)
        actionManager->insertShortcut(Scope::Grid, it.key(), it.value());
}

// The actions no table claims are offered, not hidden: each unbound
// action renders as a gray row with an empty shortcut cell, in the
// section its first binding would land in. The save cycle must ignore
// the empty cells (an offer is not a binding), and editing one must
// bind into the section it sits in — placement IS the destination.
TEST_F(TestShortcutDialog, unboundActionsAreOfferedAndIgnoredBySave) {
    const QMap<QString, QString> docSnapshot = actionManager->tableForPublic(Scope::Document);
    const QMap<QString, QString> gridSnapshot = actionManager->tableForPublic(Scope::Grid);
    const QMap<QString, QString> globalSnapshot = actionManager->tableForPublic(Scope::Global);
    const QMap<QString, QString> inspectSnapshot = actionManager->tableForPublic(Scope::Inspect);

    SettingsDialog dialog;
    dialog.readSettings();
    auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("shortcutsTableWidget"));
    EXPECT_TRUE(table) << "the shortcuts table did not materialize";

    // the orphans render, gray, with an empty shortcut cell — and every
    // registered action appears at least once across bound + offered
    // rows (an action may hold several keys, so "at least once" is the
    // contract; the dupes are one action with multiple bindings)
    QSet<QString> seen;
    int unboundRows = 0;
    for(int r = 0; r < table->rowCount(); r++) {
        QTableWidgetItem *actionItem = table->item(r, 0);
        if(!actionItem || actionItem->data(Qt::UserRole).toString().isEmpty())
            continue; // a header
        // the registry name lives in the tooltip; the cell shows the
        // display name and may be translated — a sweep that read the text
        // would compare display names against registry names
        const QString action = actionItem->toolTip();
        EXPECT_TRUE(!action.isEmpty()) << "a bound or offered row carries no registry name";
        const QString shortcut = table->item(r, 1)->text();
        if(shortcut.isEmpty()) {
            unboundRows++;
            EXPECT_TRUE(!seen.contains(action))
                << qPrintable(QStringLiteral("unbound action offered twice: ") + action);
            EXPECT_TRUE(actionItem->foreground().color() == Qt::gray)
                << qPrintable(QStringLiteral("the unbound row for ") + action + " does not read as an offer");
        }
        EXPECT_TRUE(actionItem->text() != action || !ActionTable::descFor(action))
            << qPrintable(QStringLiteral("the row still shows the registry name instead of a display name: ") + action);
        seen.insert(action);
    }
    EXPECT_TRUE(unboundRows > 0) << "no unbound actions were offered — the orphans are still invisible";
    const QStringList registered = actionManager->actionList();
    for(const QString &action : registered)
        EXPECT_TRUE(seen.contains(action)) << qPrintable(QStringLiteral("registered action not offered: ") + action);
    EXPECT_EQ(seen.size(), registered.size());

    // the save cycle ignores the offers: an untouched dialog round-trips
    // every table unchanged
    dialog.saveShortcuts();
    EXPECT_EQ(actionManager->tableForPublic(Scope::Document), docSnapshot);
    EXPECT_EQ(actionManager->tableForPublic(Scope::Grid), gridSnapshot);
    EXPECT_EQ(actionManager->tableForPublic(Scope::Global), globalSnapshot);
    EXPECT_EQ(actionManager->tableForPublic(Scope::Inspect), inspectSnapshot);

    // editing an offer binds it into the section it sits in. quickCopy
    // has no default key anywhere; its row lives in the document
    // section, so that is where the binding must land.
    int quickCopyRow = -1;
    for(int r = 0; r < table->rowCount(); r++) {
        QTableWidgetItem *actionItem = table->item(r, 0);
        if(actionItem && actionItem->toolTip() == QLatin1String("quickCopy") &&
           !actionItem->data(Qt::UserRole).toString().isEmpty())
            quickCopyRow = r;
    }
    EXPECT_TRUE(quickCopyRow >= 0) << "quickCopy was not offered";
    const QString quickCopyScope = table->item(quickCopyRow, 0)->data(Qt::UserRole).toString();
    table->item(quickCopyRow, 1)->setText(QStringLiteral("F8"));
    dialog.saveShortcuts();
    if(quickCopyScope == QLatin1String("document"))
        EXPECT_EQ(actionManager->tableForPublic(Scope::Document).value(QStringLiteral("F8")),
                  QStringLiteral("quickCopy"));
    else if(quickCopyScope == QLatin1String("grid"))
        EXPECT_EQ(actionManager->tableForPublic(Scope::Grid).value(QStringLiteral("F8")), QStringLiteral("quickCopy"));
    else
        EXPECT_EQ(actionManager->tableForPublic(Scope::Global).value(QStringLiteral("F8")),
                  QStringLiteral("quickCopy"));

    // put the manager back the way the rest of the suite expects it
    actionManager->removeAllShortcuts(Scope::Document);
    for(auto it = docSnapshot.constBegin(); it != docSnapshot.constEnd(); ++it)
        actionManager->insertShortcut(Scope::Document, it.key(), it.value());
}
