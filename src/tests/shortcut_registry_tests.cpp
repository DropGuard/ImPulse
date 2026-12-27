// Registry, action guards and default bindings without a live Core.
#include <span>
#include "gtest_qt.h"
#include <iterator>
#include <memory>
#include <QSignalSpy>

#include "core_test_helpers.h"
#include "testhelpers.h"
#include "components/actionmanager/actionmanager.h"
#include "components/scriptmanager/scriptmanager.h"

import impulse.actions;
import impulse.input;

class TestShortcutRegistry : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;
};

// ActionManager dispatches by name: invokeAction validates the name and
// triggers the registered QAction. Two lists have to agree — the
// registration in initActions and the connectAction calls in core.cpp —
// and the disagreement is silent: a trigger into an action nobody
// connected just does nothing, so the only symptom a user gets is "this
// button does nothing". Walk every registered name and require the
// QAction to exist, carry its own name, and remain non-checkable.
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
            broken << name + QStringLiteral(": registry actions cannot be checkable");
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

// A live receiver can see a newer state than the last projection. Check the
// business receiver because a raw trigger still emits QAction::triggered.
TEST_F(TestShortcutRegistry, navigationRechecksDispatchAndKeepsTheSlideshowStopAvailable) {
    bool allowed = true;
    bool running = true;
    int delivered = 0;
    int reads = 0;
    QObject receiver;
    actionManager->connectAction("nextImage", &receiver, [&] {
        ++delivered;
    });
    QObject context;
    actionManager->setNavigationGuard(
        &context,
        [&] {
            ++reads;
            return allowed;
        },
        [&] {
            return running;
        });
    auto *next = actionManager->action("nextImage");
    allowed = false; // no notification yet
    ASSERT_TRUE(next->isEnabled());
    next->trigger();
    EXPECT_FALSE(actionManager->invokeAction("nextImage"));
    EXPECT_EQ(delivered, 0);

    QSignalSpy changed(actionManager, &ActionManager::navigationAvailabilityChanged);
    reads = 0;
    actionManager->refreshNavigationAvailability();
    EXPECT_EQ(reads, 1);
    actionManager->refreshNavigationAvailability();
    EXPECT_EQ(changed.count(), 1);
    for(const char *name : {"nextImage", "prevImage", "nextDirectory", "prevDirectory", "jumpToFirst", "jumpToLast",
                            "toggleFolderView", "open", "pasteFile", "goUp", "gridOpen"}) {
        SCOPED_TRACE(name);
        EXPECT_FALSE(actionManager->action(QString::fromLatin1(name))->isEnabled());
    }
    actionManager->insertShortcut(Scope::Document, "F8", "toggleSlideshow");
    const QKeyEvent toggle(QEvent::ShortcutOverride, Qt::Key_F8, Qt::NoModifier);
    EXPECT_FALSE(actionManager->panelOwnsKey(&toggle));
    EXPECT_TRUE(actionManager->invokeActionForShortcut("F8"));
    EXPECT_TRUE(actionManager->invokeAction("scrollLeft"));
    running = false;
    actionManager->refreshNavigationAvailability();
    EXPECT_TRUE(actionManager->panelOwnsKey(&toggle));
    EXPECT_FALSE(actionManager->action("toggleSlideshow")->isEnabled());

    allowed = true;
    actionManager->setDocumentActive(false);
    EXPECT_FALSE(next->isEnabled());
    EXPECT_TRUE(actionManager->action("gridOpen")->isEnabled());
    EXPECT_TRUE(actionManager->action("open")->isEnabled());
    actionManager->setDocumentActive(true);
    EXPECT_TRUE(actionManager->invokeAction("nextImage"));
    EXPECT_EQ(delivered, 1);
}

// QAction emits synchronously in the middle of a refresh. An outer pass
// must not overwrite the state installed by a replacement guard.
TEST_F(TestShortcutRegistry, navigationRefreshFollowsOnlyTheLiveOwnerAcrossReentry) {
    int replacementReads = 0;
    auto replacement = std::make_unique<QObject>();
    auto *next = actionManager->action("nextImage");
    {
        QObject first;
        QObject::connect(next, &QAction::changed, &first, [&] {
            if(!next->isEnabled()) {
                actionManager->setNavigationGuard(replacement.get(),
                                                  [&] {
                                                      ++replacementReads;
                                                      return true;
                                                  },
                                                  {});
            }
        });
        actionManager->setNavigationGuard(&first,
                                          [] {
                                              return false;
                                          },
                                          {});
        EXPECT_TRUE(next->isEnabled());
        EXPECT_TRUE(actionManager->action("prevImage")->isEnabled());
    }
    EXPECT_TRUE(actionManager->invokeAction("nextImage"));
    const int before = replacementReads;
    replacement.reset();
    EXPECT_FALSE(next->isEnabled());
    EXPECT_FALSE(actionManager->invokeAction("nextImage"));
    EXPECT_EQ(replacementReads, before);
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
    for(const char *name : {"resize", "rotateRight", "rotateLeft", "crop", "flipH", "flipV", "undoEdit"}) {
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

TEST_F(TestShortcutRegistry, printingNeedsNoDocumentEditPermission) {
    actionManager->setDocumentEditGuard(nullptr, {});
    QObject receiver;
    int delivered = 0;
    actionManager->connectAction("print", &receiver, [&] {
        ++delivered;
    });
    EXPECT_TRUE(actionManager->invokeAction("print"));
    actionManager->action("print")->trigger();
    EXPECT_EQ(delivered, 2);
}

// The projection: every keyboard token in the global table must appear on
// its action's shortcut list, because QShortcutMap dispatches from those
// lists, not from the tables. Pointer tokens never project (no QKeySequence
// can hold a wheel direction or a mouse button).
TEST_F(TestShortcutRegistry, defaultKeymapProjectsOntoTheRegistry) {
    const QMap<QString, QString> table = actionManager->tableForPublic(Scope::Global);
    EXPECT_TRUE(!table.isEmpty()) << "the global table came back empty, the sweep proves nothing";
    for(auto it = table.constBegin(); it != table.constEnd(); ++it) {
        const QString &token = it.key();
        // the production predicate, not a third hand copy of it: a new pointer
        // token flows through here by construction, and a stale word list
        // cannot quietly disagree with the table that owns the vocabulary
        const bool pointer = isPointerToken(token);
        QAction *a = actionManager->action(it.value());
        EXPECT_TRUE(a != nullptr) << qPrintable(QStringLiteral("table names an unregistered action: ") + it.value());
        if(pointer)
            continue;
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
    EXPECT_NE(nativeKeyNames().key(QStringLiteral("PgUp")), 0u);
    EXPECT_NE(nativeKeyNames().key(QStringLiteral("PgDown")), 0u);
    // PgUp/PgDown are the document view's binding — the token lookup has
    // to reach that table, not only the global one
    EXPECT_TRUE(actionManager->actionForKeySequence(QKeySequence(Qt::Key_PageUp)) == "prevImage");
    EXPECT_TRUE(actionManager->actionForKeySequence(QKeySequence(Qt::Key_PageDown)) == "nextImage");
    EXPECT_TRUE(actionManager->invokeAction(actionManager->actionForKeySequence(QKeySequence(Qt::Key_PageDown))));
    EXPECT_TRUE(actionManager->invokeAction(actionManager->actionForKeySequence(QKeySequence(Qt::Key_PageUp))));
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
    EXPECT_EQ(doc.value(QStringLiteral("L")), QStringLiteral("quickCopy"));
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

// The context menu prints a binding hint per item, and it reads the
// action through shortcutForAction. When 7b20e6e6 moved crop/the
// edit verbs/setWallpaper into the document table, this reader kept
// reading only the global one — every document-view menu item that had
// a chord lost its hint, silently, because nothing asserted the hint.
// The menu only ever appears on ViewerWidget, so the document table is
// the right answer for it.
TEST_F(TestShortcutRegistry, contextMenuHintsReadTheDocumentTable) {
    // commands the view split moved out of the global table
    for(const QString &action : {QStringLiteral("crop"), QStringLiteral("setWallpaper"), QStringLiteral("rotateLeft"),
                                 QStringLiteral("fitWindow")}) {
        EXPECT_TRUE(!actionManager->tableForPublic(Scope::Global).values().contains(action))
            << qPrintable(QStringLiteral("expected no global binding for ") + action +
                          " — this action is documented as document-scope only");
        EXPECT_TRUE(!actionManager->shortcutForAction(action).isEmpty()) << qPrintable(
            QStringLiteral("the menu hint for ") + action + " is blank — the reader lost the document table");
    }
    // and the answer is the document table's own token, not a stale one
    EXPECT_EQ(actionManager->shortcutForAction(QStringLiteral("setWallpaper")), QStringLiteral("W"));
    // a global-table action still answers from there
    EXPECT_EQ(actionManager->shortcutForAction(QStringLiteral("openSettings")), QStringLiteral("P"));
}

// Table data must reach the registry and per-scope default maps without
// losing bindings to duplicate tokens or the wrong scope. The descriptor
// checks also pin the display fields and scope vocabulary the editor needs.
TEST_F(TestShortcutRegistry, theActionTableAgreesWithTheLiveRegistry) {
    // Descriptor fields used by the action editor must be populated.
    for(const ActionDesc &row : ActionTable::actions()) {
        const QString name = QString::fromLatin1(row.name);
        EXPECT_TRUE(!name.isEmpty()) << "a table row has no name";
        EXPECT_TRUE(row.display && *row.display) << qPrintable(QStringLiteral("no display name: ") + name);
        EXPECT_TRUE(row.category && *row.category) << qPrintable(QStringLiteral("no category: ") + name);
    }

    // The compiler rejects duplicate defaults. Check what reached each live scope.
    for(const auto &binding : ActionTable::defaults()) {
        const auto &live = actionManager->tableForPublic(binding.scope);
        EXPECT_EQ(live.value(QString::fromLatin1(binding.token)), QString::fromLatin1(binding.action))
            << qPrintable(scopeTag(binding.scope)) << " " << binding.token;
    }
    qsizetype liveCount = 0;
    for(Scope scope : kAllScopes)
        liveCount += actionManager->tableForPublic(scope).size();
    EXPECT_EQ(liveCount, std::ssize(ActionTable::defaults()));

    for(const ActionDesc &row : ActionTable::actions()) {
        bool known = false;
        for(Scope scope : kAllScopes)
            known = known || scope == row.home;
        EXPECT_TRUE(known) << qPrintable(QStringLiteral("home scope is not in kAllScopes: ") +
                                         QString::fromLatin1(row.name));
    }
}

TEST_F(TestShortcutRegistry, protectedActionsAskBeforeRebinding) {
    // the destructive verbs and the way out
    for(const char *name : {"moveToTrash", "removeFile", "exit"})
        EXPECT_EQ(ActionTable::descFor(QString::fromLatin1(name))->policy, ActionDesc::Policy::System);
    for(const char *name : {"closeFullScreenOrExit", "gridOpen", "gridSelectNext", "gridPageUp"})
        EXPECT_EQ(ActionTable::descFor(QString::fromLatin1(name))->policy, ActionDesc::Policy::Reserved);
    for(const char *name : {"nextImage", "zoomIn", "fitWindow", "quickCopy"})
        EXPECT_EQ(ActionTable::descFor(QString::fromLatin1(name))->policy, ActionDesc::Policy::User);
}
