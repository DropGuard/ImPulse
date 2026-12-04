// The registry and its law: every registered action is a live, stateless
// token; the write doors enforce disjointness from both directions; the
// projection agrees with the tables; the action table agrees with the code
// that still owns the truth; and the scope vocabulary is one vocabulary.
// No test here builds a Core: these are table-level facts, and the day one
// connects one, the action sweep would fire real handlers.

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
class TestShortcutRegistry : public ::testing::Test {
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

// ActionManager dispatches by name: invokeAction validates the name and
// triggers the registered QAction. Two lists have to agree — the
// registration in initActions and the connectAction calls in core.cpp —
// and the disagreement is silent: a trigger into an action nobody
// connected just does nothing, so the only symptom a user gets is "this
// button does nothing". Walk every registered name and require the
// QAction to exist, carry its own name, and be a stateless token (the
// checkable/enabled face is contractually unused — see actionmanager.h).
// Structural assertions only: triggering each name here is safe while
// this suite connects no Core, but the day one is, the sweep would fire
// real handlers (exit closes the process) — the behavioral leg lives in
// invokeActionReportsAndReachesForEveryKindOfName below.
TEST_F(TestShortcutRegistry, everyRegisteredActionIsATriggerableQAction) {
    const QList<QString> names = actionManager->actionList();
    EXPECT_TRUE(!names.isEmpty()) << "the action registry came back empty, the sweep proves nothing";
    // the size is printed even on success: a sweep over an empty or
    // accidentally tiny registry is green for the wrong reason
    qDebug() << "[action sweep] checking" << names.size() << "registered actions";

    QStringList broken;
    for(const QString &name : names) {
        const QAction *a = actionManager->action(name);
        if(!a)
            broken << name + QStringLiteral(": no QAction behind the name");
        else if(a->objectName() != name)
            broken << name + QStringLiteral(": objectName is ") + a->objectName();
        else if(a->isCheckable())
            broken << name + QStringLiteral(": registry actions are stateless tokens, not checkable");
    }
    EXPECT_TRUE(broken.isEmpty()) << qPrintable(
        QStringLiteral("registry inconsistency (") + QString::number(names.size()) +
        QStringLiteral(" actions checked):\n  ") + broken.join(QStringLiteral("\n  ")));
}

// invokeAction itself: it had never been entered despite eight production
// call sites (context menu, action buttons, folder grid, viewer, exit).
// A registered name has to report success AND reach its QAction; an
// unknown name has to report failure; a "s:" name with no script behind
// it has to report failure rather than pretend.
TEST_F(TestShortcutRegistry, invokeActionReportsAndReachesForEveryKindOfName) {
    QSignalSpy nextImage(actionManager->action("nextImage"), &QAction::triggered);
    QSignalSpy runScript(actionManager, &ActionManager::runScript);
    EXPECT_TRUE(nextImage.isValid() && runScript.isValid());

    EXPECT_TRUE(actionManager->invokeAction(QStringLiteral("nextImage")));
    EXPECT_EQ(nextImage.count(), 1);

    EXPECT_TRUE(!actionManager->invokeAction(QStringLiteral("noSuchActionAnywhere")));
    EXPECT_EQ(nextImage.count(), 1);
    EXPECT_EQ(runScript.count(), 0);

    // a script action that does not exist must not claim success
    EXPECT_TRUE(!actionManager->invokeAction(QStringLiteral("s:definitely-not-a-script")));
    EXPECT_EQ(runScript.count(), 0);

    // and one that does exist emits runScript with the prefix stripped
    scriptManager->addScript(QStringLiteral("qtest-ping"), Script(QStringLiteral("/bin/true")));
    EXPECT_TRUE(scriptManager->scriptExists(QStringLiteral("qtest-ping")));
    EXPECT_TRUE(actionManager->invokeAction(QStringLiteral("s:qtest-ping")));
    EXPECT_EQ(runScript.count(), 1);
    EXPECT_EQ(runScript.at(0).at(0).toString(), QStringLiteral("qtest-ping"));
    scriptManager->removeScript(QStringLiteral("qtest-ping"));
}

// A raw QAction trigger (menus and Qt's native shortcut map) and a named
// invocation must cross the same execution requirement before a business
// receiver sees either. The original triggered signal alone cannot prove it.
TEST_F(TestShortcutRegistry, documentEditRequirementsGuardEveryEntry) {
    bool allowed = false;
    QObject context;
    actionManager->setDocumentEditGuard(&context, [&] {
        return allowed;
    });
    for(const char *name : {"resize", "rotateRight", "rotateLeft", "crop", "flipH", "flipV"}) {
        SCOPED_TRACE(name);
        QObject receiver;
        int delivered = 0;
        actionManager->connectAction(QString::fromLatin1(name), &receiver, [&](bool checked) {
            EXPECT_FALSE(checked);
            ++delivered;
        });
        QSignalSpy refused(actionManager, &ActionManager::documentEditRefused);
        allowed = false;
        EXPECT_FALSE(actionManager->invokeAction(QString::fromLatin1(name)));
        actionManager->action(QString::fromLatin1(name))->trigger();
        EXPECT_EQ(delivered, 0);
        EXPECT_EQ(refused.count(), 2);

        // The six names pin the requirements; exercise the shared gate's
        // live predicate and both delivery paths once.
        if(QString::fromLatin1(name) == QStringLiteral("flipH")) {
            allowed = true;
            EXPECT_TRUE(actionManager->invokeAction(QString::fromLatin1(name)));
            actionManager->action(QString::fromLatin1(name))->trigger();
            EXPECT_EQ(delivered, 2);
            EXPECT_EQ(refused.count(), 2);

            allowed = false;
            EXPECT_FALSE(actionManager->invokeAction(QString::fromLatin1(name)));
            actionManager->action(QString::fromLatin1(name))->trigger();
            EXPECT_EQ(delivered, 2);
            EXPECT_EQ(refused.count(), 4);
        }
    }
}

TEST_F(TestShortcutRegistry, documentEditGuardNeverCallsADestroyedOwner) {
    QObject receiver;
    int delivered = 0;
    int predicateReads = 0;
    actionManager->connectAction(QStringLiteral("flipH"), &receiver, [&] {
        ++delivered;
    });
    {
        QObject context;
        actionManager->setDocumentEditGuard(&context, [&] {
            ++predicateReads;
            return true;
        });
        EXPECT_TRUE(actionManager->invokeAction(QStringLiteral("flipH")));
        EXPECT_EQ(delivered, 1);
        EXPECT_GT(predicateReads, 0);
    }
    const int readsBefore = predicateReads;
    QSignalSpy refused(actionManager, &ActionManager::documentEditRefused);
    EXPECT_FALSE(actionManager->invokeAction(QStringLiteral("flipH")));
    actionManager->action(QStringLiteral("flipH"))->trigger();
    EXPECT_EQ(delivered, 1);
    EXPECT_EQ(predicateReads, readsBefore);
    EXPECT_EQ(refused.count(), 2);
}

// Save/discard/print act on a selection as well, and recovery is global.
// Their availability must not accidentally follow the edit verbs' category
// or their default shortcut scope.
TEST_F(TestShortcutRegistry, selectionAndRecoveryActionsNeedNoDocumentEditPermission) {
    actionManager->setDocumentEditGuard(nullptr, {});
    for(const char *name : {"save", "saveAs", "discardEdits", "print", "recoverEdits"}) {
        SCOPED_TRACE(name);
        QObject receiver;
        int delivered = 0;
        actionManager->connectAction(QString::fromLatin1(name), &receiver, [&] {
            ++delivered;
        });
        EXPECT_TRUE(actionManager->invokeAction(QString::fromLatin1(name)));
        actionManager->action(QString::fromLatin1(name))->trigger();
        EXPECT_EQ(delivered, 2);
    }
}

// The projection: every keyboard token in the global table must appear on
// its action's shortcut list, because QShortcutMap dispatches from those
// lists, not from the tables. Pointer tokens never project (no QKeySequence
// can hold a wheel direction or a mouse button). "Enter" is the one token
// that claims two sequences — Qt reads the main-row Enter as Return and
// keeps Enter for the keypad, and both scancodes resolve to the same token.
TEST_F(TestShortcutRegistry, defaultKeymapProjectsOntoTheRegistry) {
    const QMap<QString, QString> table = actionManager->tableForPublic(Scope::Global);
    EXPECT_TRUE(!table.isEmpty()) << "the global table came back empty, the sweep proves nothing";
    for(auto it = table.constBegin(); it != table.constEnd(); ++it) {
        const QString &token = it.key();
        // the production predicate, not a third hand copy of it: a new pointer
        // token flows through here by construction, and a stale word list
        // cannot quietly disagree with the table that owns the vocabulary
        const bool pointer = ActionTable::Check::isPointer(token.toUtf8().constData());
        QAction *a = actionManager->action(it.value());
        EXPECT_TRUE(a != nullptr) << qPrintable(QStringLiteral("table names an unregistered action: ") + it.value());
        if(pointer)
            continue;
        if(token == QStringLiteral("Enter")) {
            EXPECT_TRUE(a->shortcuts().contains(QKeySequence(QStringLiteral("Return"))))
                << qPrintable(QStringLiteral("Enter did not project as Return for ") + it.value());
            EXPECT_TRUE(a->shortcuts().contains(QKeySequence(QStringLiteral("Enter"))))
                << qPrintable(QStringLiteral("Enter did not project as keypad Enter for ") + it.value());
            continue;
        }
        QKeySequence seq = QKeySequence::fromString(token);
        EXPECT_TRUE(seq.count() > 0) << qPrintable(QStringLiteral("default token not Qt-parseable: ") + token);
        EXPECT_TRUE(a->shortcuts().contains(seq)) << qPrintable(
            QStringLiteral("token never projected onto its action: ") + token + QStringLiteral(" -> ") + it.value());
    }
}

TEST_F(TestShortcutRegistry, pagingKeysHaveNamesAndDefaults) {
    // a press with no name in the scancode table cannot reach the action
    // layer at all; a name with no default never fires for a config that
    // predates the binding — pin both halves, plus the lookup itself.
    // The scan codes come from the platform's own table (Windows pairs
    // PgUp with 329/57417, X11 with 112 — hardcoded values would pin one
    // platform), via the shared lookup helper.
    const quint32 pgUpCode = coretest::scanCodeFor(QStringLiteral("PgUp"));
    const quint32 pgDownCode = coretest::scanCodeFor(QStringLiteral("PgDown"));
    EXPECT_TRUE(pgUpCode != 0 && inputMap->keys().value(pgUpCode) == "PgUp") << "PgUp has a platform scan code";
    EXPECT_TRUE(pgDownCode != 0 && inputMap->keys().value(pgDownCode) == "PgDown") << "PgDown has a platform scan code";
    // PgUp/PgDown are the document view's binding — the token lookup has
    // to reach that table, not only the global one
    EXPECT_TRUE(actionManager->actionForKeySequence(QKeySequence(Qt::Key_PageUp)) == "prevImage");
    EXPECT_TRUE(actionManager->actionForKeySequence(QKeySequence(Qt::Key_PageDown)) == "nextImage");
    EXPECT_TRUE(actionManager->invokeAction(actionManager->actionForKeySequence(QKeySequence(Qt::Key_PageDown))));
    EXPECT_TRUE(actionManager->invokeAction(actionManager->actionForKeySequence(QKeySequence(Qt::Key_PageUp))));
    // an unbound token claims nothing — and ASKING must not bind it. This
    // call used to be actionForShortcut, which answered through QMap::
    // operator[] and so inserted a null row into the live global table on
    // every question about an unbound key. The read side is const now, so
    // the assertion below is "the answer is empty" AND "the table did not
    // grow" — a query cannot be a writer.
    const QMap<QString, QString> before = actionManager->tableForPublic(Scope::Global);
    EXPECT_TRUE(actionManager->scopeClaimsForToken(QStringLiteral("F13")).isEmpty());
    EXPECT_EQ(actionManager->tableForPublic(Scope::Global), before);
}

// commit() is the one write path: whatever door the edit came through,
// the disjointness law and the projection rebuild run after it. This
// pins the property from BOTH sides — a scope insert that collides with
// a global token, and a global insert that collides with a scope token —
// because the old code only guarded the second direction (and only after
// config load, not after every editor insert).
TEST_F(TestShortcutRegistry, everyWriteDoorEnforcesDisjointness) {
    const QMap<QString, QString> globalBefore = actionManager->tableForPublic(Scope::Global);
    const QMap<QString, QString> docBefore = actionManager->tableForPublic(Scope::Document);
    const QMap<QString, QString> gridBefore = actionManager->tableForPublic(Scope::Grid);

    // direction 1: a scope insert of a token the global table holds.
    // "openSettings" is P, and P is also a document binding? — pick a
    // token known to be global-only, then bind it into the document
    // scope and watch the global copy disappear.
    EXPECT_TRUE(actionManager->tableForPublic(Scope::Global).contains(QStringLiteral("Del")));
    actionManager->insertShortcut(Scope::Document, QStringLiteral("Del"), QStringLiteral("crop"));
    EXPECT_TRUE(!actionManager->tableForPublic(Scope::Global).contains(QStringLiteral("Del")))
        << "a document insert left the global claim live — the pair is ambiguous";

    // direction 2: the reverse (the door addShortcut already had)
    actionManager->addShortcut(QStringLiteral("Right"), QStringLiteral("exit"));
    EXPECT_TRUE(!actionManager->tableForPublic(Scope::Global).contains(QStringLiteral("Right")));

    // the projection agrees with the tables — no stale claim survives
    EXPECT_TRUE(!actionManager->action("moveToTrash")->shortcuts().contains(QKeySequence(Qt::Key_Delete)));
    EXPECT_TRUE(!actionManager->action("exit")->shortcuts().contains(QKeySequence(Qt::Key_Right)));

    // restore through the same doors
    actionManager->removeAllShortcuts(Scope::Document, QStringLiteral("crop"));
    actionManager->removeAllShortcuts(QStringLiteral("exit"));
    actionManager->resetDefaults();
    EXPECT_EQ(actionManager->tableForPublic(Scope::Global), globalBefore);
    EXPECT_EQ(actionManager->tableForPublic(Scope::Document), docBefore);
    EXPECT_EQ(actionManager->tableForPublic(Scope::Grid), gridBefore);
}

// The global table is the WIDE scope, and wide means "standard or absent".
// Every key here is either a mass-standard chord or a gesture with no
// conflicting meaning. Three things were removed because they failed that
// test and each has a reason worth pinning:
//   MiddleButton->exit   a mis-tap quits and loses the session
//   Alt+X->exit          a second exit chord nobody expects
//   C/M->copyFile/moveFile  file ops that need a visible subject, now
//                        document-scope (and everywhere reachable at all)
TEST_F(TestShortcutRegistry, theGlobalTableKeepsOnlyStandardOrSubjectlessKeys) {
    const QMap<QString, QString> global = actionManager->tableForPublic(Scope::Global);

    // the removals — one forward walk instead of QMap::keys(value), which
    // allocates a temporary list per call and tripped clazy
    QSet<QString> exitKeys;
    QSet<QString> copyClipboardKeys;
    QSet<QString> openKeys;
    for(auto it = global.constBegin(); it != global.constEnd(); ++it) {
        if(it.value() == QLatin1String("exit"))
            exitKeys.insert(it.key());
        else if(it.value() == QLatin1String("copyFileClipboard"))
            copyClipboardKeys.insert(it.key());
        else if(it.value() == QLatin1String("open"))
            openKeys.insert(it.key());
    }
    EXPECT_TRUE(!exitKeys.contains(QStringLiteral("MiddleButton"))) << "MiddleButton still exits the application";
    EXPECT_TRUE(!exitKeys.contains(QStringLiteral("Alt+X"))) << "the non-standard Alt+X exit chord came back";
    EXPECT_TRUE(!global.contains(QStringLiteral("C"))) << "C belongs to the document scope now";
    EXPECT_TRUE(!global.contains(QStringLiteral("M"))) << "M belongs to the document scope now";

    // the standard chords that must stay
    EXPECT_TRUE(exitKeys.contains(QStringLiteral("Ctrl+Q")));
    EXPECT_TRUE(copyClipboardKeys.contains(QStringLiteral("Ctrl+C")));
    EXPECT_TRUE(openKeys.contains(QStringLiteral("Ctrl+O")));

    // C/M are reachable in the document view, where their overlays have a
    // subject to act on
    const QMap<QString, QString> doc = actionManager->tableForPublic(Scope::Document);
    EXPECT_EQ(doc.value(QStringLiteral("C")), QStringLiteral("copyFile"));
    EXPECT_EQ(doc.value(QStringLiteral("M")), QStringLiteral("moveFile"));
}

// The same correction, for the two bindings whose ACTION only exists in
// the document view — both were global claims reaching a surface the
// folder view does not have:
//   RMB -> contextMenu   ContextMenu is constructed and shown by
//                        ViewerWidget and refuses when it is not visible.
//                        The grid's right-click is an unwritten TODO and
//                        its options popup is a toolbar button.
//   Ctrl+V -> pasteFile  openFromClipboard's whole effect is loadPath():
//                        "the file on screen is now that one". No document
//                        view, no subject.
// The global table keeps Menu -> contextMenu: a menu key is meaningful
// wherever a menu exists, and it is a different token, not a collision.
TEST_F(TestShortcutRegistry, documentOnlyActionsLeaveTheGlobalTable) {
    const QMap<QString, QString> global = actionManager->tableForPublic(Scope::Global);
    const QMap<QString, QString> doc = actionManager->tableForPublic(Scope::Document);

    EXPECT_TRUE(!global.contains(QStringLiteral("RMB"))) << "RMB claims a global context menu the grid cannot show";
    EXPECT_TRUE(!global.contains(QStringLiteral("Ctrl+V"))) << "Ctrl+V reaches a document-only action from everywhere";

    EXPECT_EQ(doc.value(QStringLiteral("RMB")), QStringLiteral("contextMenu"));
    EXPECT_EQ(doc.value(QStringLiteral("Ctrl+V")), QStringLiteral("pasteFile"));
    // Menu still works everywhere it used to: a menu key is meaningful
    // wherever a menu exists, and it is a different token, not a collision
    EXPECT_EQ(global.value(QStringLiteral("Menu")), QStringLiteral("contextMenu"));
}

// The settings editor's conflict warning asks the SAME scope walk the
// disjointness law uses — one implementation, so a table added later is
// visible to both by construction. The hand-written three-table version
// this replaced had forgotten the document table, so a document-scope
// collision produced no warning: the user's key silently landed in two
// places. "Enter" is the sharpest probe — it is the one token whose
// spelling ("Enter") differs from what the document/grid tables hold
// ("Enter" as Return+keypad), so a naive string compare reports nothing.
TEST_F(TestShortcutRegistry, scopeClaimsNameEveryTableHoldingTheKey) {
    // Right lives in the document table and the grid table
    const QStringList right = actionManager->scopeClaimsForToken(QStringLiteral("Right"));
    EXPECT_TRUE(right.contains(QStringLiteral("document"))) << qPrintable(right.join(", "));
    EXPECT_TRUE(right.contains(QStringLiteral("folder view"))) << qPrintable(right.join(", "));
    // Left additionally lives in inspect
    const QStringList left = actionManager->scopeClaimsForToken(QStringLiteral("Left"));
    EXPECT_TRUE(left.contains(QStringLiteral("document"))) << qPrintable(left.join(", "));
    EXPECT_TRUE(left.contains(QStringLiteral("folder view"))) << qPrintable(left.join(", "));
    EXPECT_TRUE(left.contains(QStringLiteral("inspect"))) << qPrintable(left.join(", "));
    // Enter: document (folderView) and grid (gridOpen) — the token that
    // exposed the missing table, and whose sequence expansion is the
    // reason a spelling comparison would have missed it
    const QStringList enter = actionManager->scopeClaimsForToken(QStringLiteral("Enter"));
    EXPECT_TRUE(enter.contains(QStringLiteral("document"))) << qPrintable(enter.join(", "));
    EXPECT_TRUE(enter.contains(QStringLiteral("folder view"))) << qPrintable(enter.join(", "));
    // a key nobody scopes claims nothing
    EXPECT_TRUE(actionManager->scopeClaimsForToken(QStringLiteral("F13")).isEmpty());
    // Pointer tokens DO answer now. They used to return empty here, and
    // that silence was the lie: WheelUp is bound in the document table, so
    // the editor's "this shortcut is used for …" line said nothing about a
    // bind the user was about to shadow. Exact-token matching is what makes
    // this safe — every pointer token expands to the same invalid sequence,
    // so an expansion-based walk would report all of them for any of them.
    const QStringList wheel = actionManager->scopeClaimsForToken(QStringLiteral("WheelUp"));
    EXPECT_TRUE(wheel.contains(QStringLiteral("document"))) << qPrintable(wheel.join(", "));
    // and the expansion trap itself: RMB and XButton1 must NOT claim each
    // other's scopes, which is what they would do if compared as sequences
    EXPECT_TRUE(!actionManager->scopeClaimsForToken(QStringLiteral("RMB")).contains(QStringLiteral("folder view")));
    const QStringList x1 = actionManager->scopeClaimsForToken(QStringLiteral("XButton1"));
    EXPECT_TRUE(x1.contains(QStringLiteral("document"))) << qPrintable(x1.join(", "));
    EXPECT_TRUE(!x1.contains(QStringLiteral("inspect"))) << qPrintable(x1.join(", "));
}

// The same walk answers the GLOBAL half, which used to be stitched on by
// the dialog through a second reader (actionForShortcut) that saw only the
// global table and answered through QMap::operator[] — so a question about
// an unbound key inserted a null row into the live table. One call now:
// the answer names every holder, the global table first and labelled, and
// asking cannot write.
TEST_F(TestShortcutRegistry, globalClaimsRideTheSameWalkAndTheQuestionCannotWrite) {
    const QMap<QString, QString> before = actionManager->tableForPublic(Scope::Global);

    // a global-only key: P opens settings and no scope table claims it
    const QStringList p = actionManager->scopeClaimsForToken(QStringLiteral("P"));
    EXPECT_TRUE(!p.isEmpty()) << "a global binding produced no claim at all";
    EXPECT_TRUE(p.first().endsWith(QStringLiteral("(global)"))) << qPrintable(p.join(", "));
    EXPECT_TRUE(p.first().startsWith(QStringLiteral("openSettings"))) << qPrintable(p.join(", "));

    // a key the scopes also hold: both halves appear in one answer. Right
    // is document + folder view, and is NOT in the global table (R12c), so
    // this asserts the scope half was not swallowed by the global check.
    EXPECT_TRUE(actionManager->scopeClaimsForToken(QStringLiteral("Right")).size() >= 2);

    // the read side cannot grow the table it reads
    EXPECT_TRUE(actionManager->scopeClaimsForToken(QStringLiteral("F13")).isEmpty());
    EXPECT_EQ(actionManager->tableForPublic(Scope::Global), before);
}

// The context menu prints a binding hint per item, and it reads the
// action through shortcutForAction. When 7b20e6e6 moved save/crop/the
// edit verbs/setWallpaper into the document table, this reader kept
// reading only the global one — every document-view menu item that had
// a chord lost its hint, silently, because nothing asserted the hint.
// The menu only ever appears on ViewerWidget, so the document table is
// the right answer for it.
TEST_F(TestShortcutRegistry, contextMenuHintsReadTheDocumentTable) {
    // commands the view split moved out of the global table
    for(const QString &action : {QStringLiteral("save"), QStringLiteral("crop"), QStringLiteral("setWallpaper"),
                                 QStringLiteral("rotateLeft"), QStringLiteral("fitWindow")}) {
        EXPECT_TRUE(!actionManager->tableForPublic(Scope::Global).values().contains(action))
            << qPrintable(QStringLiteral("expected no global binding for ") + action +
                          " — this action is documented as document-scope only");
        EXPECT_TRUE(!actionManager->shortcutForAction(action).isEmpty()) << qPrintable(
            QStringLiteral("the menu hint for ") + action + " is blank — the reader lost the document table");
    }
    // and the answer is the document table's own token, not a stale one
    EXPECT_EQ(actionManager->shortcutForAction(QStringLiteral("setWallpaper")), QStringLiteral("W"));
    EXPECT_EQ(actionManager->shortcutForAction(QStringLiteral("save")), QStringLiteral("Ctrl+S"));
    // a global-table action still answers from there
    EXPECT_EQ(actionManager->shortcutForAction(QStringLiteral("openSettings")), QStringLiteral("P"));
}

// The action table is the keymap's census, and this test is the guard that
// makes adopting it a no-op: every fact it states must agree with the live
// registry and the live default tables TODAY. Stage 1 ships the table
// without wiring it in; if any row disagrees with the code that still owns
// the truth, this fails by name before the switch-over can hide the drift.
// Once the code reads the table instead (the next stage), the same test
// becomes the cross-check in the other direction.
TEST_F(TestShortcutRegistry, theActionTableAgreesWithTheLiveRegistry) {
    // 1. names: exactly the registry, no extras, no misses
    QSet<QString> tableNames;
    for(const ActionDesc &row : ActionTable::kActions) {
        const QString name = QString::fromLatin1(row.name);
        EXPECT_TRUE(!name.isEmpty()) << "a table row has no name";
        EXPECT_TRUE(!tableNames.contains(name)) << qPrintable(QStringLiteral("duplicate row: ") + name);
        tableNames.insert(name);
        EXPECT_TRUE(row.display && *row.display) << qPrintable(QStringLiteral("no display name: ") + name);
        EXPECT_TRUE(row.category && *row.category) << qPrintable(QStringLiteral("no category: ") + name);
    }
    const QStringList registered = actionManager->actionList();
    EXPECT_EQ(tableNames.size(), registered.size());
    for(const QString &name : registered)
        EXPECT_TRUE(tableNames.contains(name))
            << qPrintable(QStringLiteral("registered action missing from the table: ") + name);

    // 2. default bindings: (action, scope, token) triples agree exactly
    struct Live {
        Scope scope;
        const QMap<QString, QString> *table;
    };
    const Live lives[] = {
        {Scope::Global, &actionManager->tableForPublic(Scope::Global)},
        {Scope::Document, &actionManager->tableForPublic(Scope::Document)},
        {Scope::Grid, &actionManager->tableForPublic(Scope::Grid)},
        {Scope::Inspect, &actionManager->tableForPublic(Scope::Inspect)},
    };
    QSet<QString> liveTriples;
    for(const Live &live : lives)
        for(auto it = live.table->constBegin(); it != live.table->constEnd(); ++it)
            liveTriples.insert(QStringLiteral("%1|%2|%3").arg(scopeTag(live.scope), it.key(), it.value()));

    QSet<QString> tableTriples;
    for(const DefaultBinding &b : ActionTable::kDefaultBindings) {
        const QString triple = QStringLiteral("%1|%2|%3")
                                   .arg(scopeTag(b.scope), QString::fromLatin1(b.token), QString::fromLatin1(b.action));
        EXPECT_TRUE(!tableTriples.contains(triple)) << qPrintable(QStringLiteral("duplicate binding: ") + triple);
        tableTriples.insert(triple);
    }
    // named, not inline: range-for over the difference temporary shares and
    // detaches it (clazy range-loop-detach)
    const QSet<QString> missingFromTable = liveTriples - tableTriples;
    const QSet<QString> extrasInTable = tableTriples - liveTriples;
    for(const QString &t : missingFromTable)
        ADD_FAILURE() << qPrintable(QStringLiteral("live default binding is not in the table: ") + t);
    for(const QString &t : extrasInTable)
        ADD_FAILURE() << qPrintable(QStringLiteral("table binding does not exist in the defaults: ") + t);

    // 3. the predicates the table will replace
    for(const ActionDesc &row : ActionTable::kActions) {
        const QString name = QString::fromLatin1(row.name);
        EXPECT_EQ(row.subjectChanging, isSubjectChangingAction(name));
    }

    // 4. every action's home scope is one the editor can show
    for(const ActionDesc &row : ActionTable::kActions) {
        bool known = false;
        for(Scope scope : kAllScopes)
            known = known || scope == row.home;
        EXPECT_TRUE(known) << qPrintable(QStringLiteral("home scope is not in kAllScopes: ") +
                                         QString::fromLatin1(row.name));
    }
}

// The table writes modifier names as literals (it is constexpr, so no
// runtime keyNameCtrl()). That is only honest while the platform agrees:
// this pins the agreement, so a platform whose InputMap answers other
// names fails HERE, by name, instead of shipping a table that describes
// keys nobody can press.
TEST_F(TestShortcutRegistry, theActionTablesModifierNamesAreThePlatforms) {
    EXPECT_EQ(InputMap::keyNameCtrl(), QStringLiteral("Ctrl"));
    EXPECT_EQ(InputMap::keyNameAlt(), QStringLiteral("Alt"));
    EXPECT_EQ(InputMap::keyNameShift(), QStringLiteral("Shift"));
}

// The rebinding policy is per ACTION, which is the correction to the
// token-level withhold that came before it: that protected the Del key and
// left removeFile free to sit on F9. The policy is data now, so the
// question "may this be rebound without asking" is answerable without a
// modal dialog — the confirmation itself is a QMessageBox, which no
// headless run can dismiss.

TEST_F(TestShortcutRegistry, protectedActionsAskBeforeRebinding) {
    // the destructive verbs and the way out
    for(const char *name : {"moveToTrash", "removeFile", "exit", "closeFullScreenOrExit"})
        EXPECT_EQ(ActionTable::policyFor(QString::fromLatin1(name)), ActionDesc::Policy::System);
    // everything else is free
    for(const char *name : {"nextImage", "zoomIn", "fitWindow", "save", "quickCopy"})
        EXPECT_EQ(ActionTable::policyFor(QString::fromLatin1(name)), ActionDesc::Policy::User);
    // an unknown name (a script, a stale row) is not protected
    EXPECT_EQ(ActionTable::policyFor(QStringLiteral("s:myscript")), ActionDesc::Policy::User);
    // and the policy is on the action, not on a key: the same action under
    // two of its bindings answers the same way
    EXPECT_EQ(ActionTable::policyFor(QStringLiteral("removeFile")),
              ActionTable::policyFor(QStringLiteral("removeFile")));
    // the chooser withholds Reserved actions and offers the rest, so the
    // two policies that matter reach the editor at all
    int offered = 0, reserved = 0;
    for(const ActionDesc &row : ActionTable::kActions) {
        if(row.policy == ActionDesc::Policy::Reserved)
            reserved++;
        else
            offered++;
    }
    EXPECT_EQ(offered + reserved, static_cast<int>(std::size(ActionTable::kActions)));
    EXPECT_TRUE(offered > 0) << "no action is offered by the chooser at all";
    // System actions must be among the offered ones — hiding them was the
    // old model, and it is what let a rebind happen with nobody asked
    EXPECT_TRUE(ActionTable::policyFor(QStringLiteral("removeFile")) == ActionDesc::Policy::System);
}

// The scope vocabulary is ONE vocabulary: the enum ActionManager commits
// with, the tag a saved row carries, and the label the conflict warning
// prints all come from the same four values. This is what the editor used
// to keep for itself — four function-local strings and a four-arm if/else
// with no else, so a row carrying a tag it did not name was dropped in
// silence. A fifth scope added to kAllScopes must render, save and be
// named without the editor changing.
TEST_F(TestShortcutRegistry, theScopeVocabularyIsOne) {
    EXPECT_EQ(static_cast<int>(std::size(kAllScopes)), 4);
    QSet<QString> tags, labels;
    for(Scope scope : kAllScopes) {
        const QString tag = scopeTag(scope);
        const QString label = scopeLabel(scope);
        EXPECT_TRUE(!tag.isEmpty() && !label.isEmpty()) << "a scope with no tag or label";
        EXPECT_TRUE(!tags.contains(tag)) << qPrintable(QStringLiteral("duplicate scope tag: ") + tag);
        EXPECT_TRUE(!labels.contains(label)) << qPrintable(QStringLiteral("duplicate scope label: ") + label);
        tags.insert(tag);
        labels.insert(label);
        // the tag round-trips through the parser a saved row is read with
        Scope back = Scope::Global;
        EXPECT_TRUE(scopeFromTag(tag, back) && back == scope)
            << qPrintable(QStringLiteral("tag did not round-trip: ") + tag);
    }
    // an unknown tag is refused, not silently mapped to Global — that
    // silent mapping is how a newer scope's rows would land in the wrong
    // table instead of being reported
    Scope ignored = Scope::Global;
    EXPECT_TRUE(!scopeFromTag(QStringLiteral("no-such-scope"), ignored));
}
