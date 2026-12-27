#include "gtest_qt.h"
#include <QTimer>
#include <QDialogButtonBox>
#include <QSignalSpy>
#include "gui/contextmenu.h"
#include "gui/customwidgets/contextmenuitem.h"
#include <QMenu>
#include <QMessageBox>
#include <QLabel>
#include "gui/customwidgets/keysequenceedit.h"
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QApplication>

#include "core_test_helpers.h"
#include "testhelpers.h"
#include "components/actionmanager/actionmanager.h"
#include "components/scriptmanager/scriptmanager.h"
#include "gui/dialogs/settingsdialog.h"

import impulse.actions;

class TestShortcutDialog : public ::testing::Test {
  protected:
    IsolatedHome m_home;
    coretest::AppSingletons m_singletons;
};

namespace {
int rowFor(const QTableWidget *table, const QString &name) {
    for(int row = 0; row < table->rowCount(); ++row) {
        const auto *item = table->item(row, 0);
        if(item && item->data(Qt::UserRole).toString() == name)
            return row;
    }
    return -1;
}

void chooseBinding(const QString &token) {
    auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
    ASSERT_NE(menu, nullptr);
    const auto actions = menu->actions();
    for(auto *action : actions) {
        if(action->text().contains(token)) {
            menu->setActiveAction(action);
            QTest::keyClick(menu, Qt::Key_Return);
            return;
        }
    }
    menu->close();
    FAIL() << "Missing shortcut " << qPrintable(token);
}
}

TEST_F(TestShortcutDialog, shortcutRowsStayUniformAfterOpeningAndFiltering) {
    FreshSettings fresh;
    const auto snapshot = actionManager->keymap();
    auto edited = snapshot;
    edited[Scope::Document].remove("PgDown");
    edited[Scope::Document].insert("Ctrl+Alt+F8", "nextImage");
    actionManager->applyKeymap(edited);
    SettingsDialog dialog;
    actionManager->applyKeymap(snapshot);
    auto *table = dialog.findChild<QTableWidget *>("shortcutsTableWidget");
    auto *filter = dialog.findChild<QLineEdit *>("shortcutFilter");
    ASSERT_NE(table, nullptr);
    ASSERT_NE(filter, nullptr);
    dialog.show();
    dialog.findChild<QStackedWidget *>("stackedWidget")->setCurrentWidget(dialog.findChild<QWidget *>("Controls"));
    QApplication::processEvents();
    const int single = rowFor(table, "quickCopy");
    ASSERT_GE(single, 0);
    const int height = table->rowHeight(single);
    table->setFixedWidth(360);
    filter->setText("nextImage");
    const int next = rowFor(table, "nextImage");
    ASSERT_GE(next, 0);
    const auto *keys = table->item(next, 1);
    ASSERT_NE(keys, nullptr);
    EXPECT_TRUE(keys->toolTip().contains("Ctrl+Alt+F8"));
    EXPECT_TRUE(keys->toolTip().contains("PgDown"));
    EXPECT_EQ(table->rowHeight(next), height);
}

TEST_F(TestShortcutDialog, externalCommandCanStartMenuOnlyAndGainAKeyOnApply) {
    FreshSettings fresh;
    ContextMenu menu;
    auto *commands = menu.findChild<QVBoxLayout *>("commandsLayout");
    ASSERT_NE(commands, nullptr);
    menu.showAt({20, 20});
    EXPECT_EQ(commands->count(), 0);
    menu.hide();
    SettingsDialog dialog;
    auto *table = dialog.findChild<QTableWidget *>("shortcutsTableWidget");
    ASSERT_NE(table, nullptr);
    QTimer::singleShot(0, &dialog, [] {
        auto *editor = qobject_cast<ShortcutCreatorDialog *>(QApplication::activeModalWidget());
        ASSERT_NE(editor, nullptr);
        editor->findChild<QRadioButton *>("externalRadioButton")->click();
        auto *ok = editor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok);
        editor->findChild<QLineEdit *>("commandName")->setText("Preview");
        EXPECT_FALSE(ok->isEnabled());
        editor->findChild<QLineEdit *>("commandLine")->setText("viewer %file%");
        EXPECT_TRUE(ok->isEnabled());
        editor->accept();
    });
    ASSERT_TRUE(QMetaObject::invokeMethod(&dialog, "addShortcut"));
    EXPECT_FALSE(scriptManager->scriptExists("Preview"));
    const int row = rowFor(table, "s:Preview");
    ASSERT_GE(row, 0);
    dialog.saveSettings();
    menu.showAt({20, 20});
    ASSERT_EQ(commands->count(), 1);
    auto *item = qobject_cast<ContextMenuItem *>(commands->itemAt(0)->widget());
    ASSERT_NE(item, nullptr);
    EXPECT_EQ(item->text(), "Preview");
    EXPECT_TRUE(item->shortcut().isEmpty());
    QSignalSpy runs(actionManager, &ActionManager::runScript);
    QTest::keyClick(&menu, Qt::Key_Up);
    QTest::keyClick(&menu, Qt::Key_Return);
    ASSERT_EQ(runs.count(), 1);
    EXPECT_EQ(runs.first().first().toString(), "Preview");
    QTimer::singleShot(0, &dialog, [] {
        auto *editor = qobject_cast<ShortcutCreatorDialog *>(QApplication::activeModalWidget());
        ASSERT_NE(editor, nullptr);
        EXPECT_EQ(editor->command(), "viewer %file%");
        editor->setShortcut("F8");
        editor->accept();
    });
    ASSERT_TRUE(QMetaObject::invokeMethod(&dialog, "editShortcut", Q_ARG(int, row)));
    dialog.saveSettings();
    menu.showAt({20, 20});
    ASSERT_EQ(commands->count(), 1);
    EXPECT_EQ(qobject_cast<ContextMenuItem *>(commands->itemAt(0)->widget())->shortcut(), "F8");
    menu.hide();
    table->setCurrentCell(rowFor(table, "s:Preview"), 0);
    QTimer::singleShot(0, &dialog, [] {
        chooseBinding("F8");
    });
    ASSERT_TRUE(QMetaObject::invokeMethod(&dialog, "removeShortcut"));
    dialog.saveSettings();
    EXPECT_TRUE(ActionTable::bindingsFor(actionManager->keymap(), "s:Preview").isEmpty());
    EXPECT_TRUE(scriptManager->scriptExists("Preview"));
    scriptManager->removeScript("Preview");
}

TEST_F(TestShortcutDialog, externalCommandRenameAndDeletionFollowApplyAcrossAllScopes) {
    FreshSettings fresh;
    scriptManager->addScript("Old", Script("viewer %file%"));
    for(Scope scope : kAllScopes) {
        const auto key = QStringLiteral("Ctrl+Alt+F%1").arg(static_cast<int>(scope) + 1);
        actionManager->insertShortcut(scope, key, "s:Old");
    }
    SettingsDialog dialog;
    auto *table = dialog.findChild<QTableWidget *>("shortcutsTableWidget");
    ASSERT_NE(table, nullptr);
    const int row = rowFor(table, "s:Old");
    ASSERT_GE(row, 0);
    QTimer::singleShot(0, &dialog, [&dialog] {
        ASSERT_NO_FATAL_FAILURE(chooseBinding("Ctrl+Alt+F1"));
        QTimer::singleShot(0, &dialog, [] {
            auto *editor = qobject_cast<ShortcutCreatorDialog *>(QApplication::activeModalWidget());
            ASSERT_NE(editor, nullptr);
            editor->findChild<QLineEdit *>("commandName")->setText("New");
            editor->accept();
        });
    });
    ASSERT_TRUE(QMetaObject::invokeMethod(&dialog, "editShortcut", Q_ARG(int, row)));
    EXPECT_TRUE(scriptManager->scriptExists("Old"));
    dialog.saveSettings();
    scriptManager->readScripts();
    actionManager->reloadShortcuts();
    EXPECT_FALSE(scriptManager->scriptExists("Old"));
    EXPECT_TRUE(scriptManager->scriptExists("New"));
    const auto remove = [&] {
        const auto commandRow = rowFor(table, "s:New");
        ASSERT_GE(commandRow, 0);
        table->setCurrentCell(commandRow, 0);
        QTimer::singleShot(0, &dialog, [] {
            auto *popup = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            ASSERT_NE(popup, nullptr);
            // Delete the command itself, the only choice without a binding.
            const auto actions = popup->actions();
            for(auto *action : actions) {
                if(!action->data().isValid()) {
                    popup->setActiveAction(action);
                    QTest::keyClick(popup, Qt::Key_Return);
                    return;
                }
            }
            popup->close();
            FAIL() << "Missing command deletion choice";
        });
        ASSERT_TRUE(QMetaObject::invokeMethod(&dialog, "removeShortcut"));
    };
    remove();
    dialog.reject();
    EXPECT_TRUE(scriptManager->scriptExists("New"));
    for(Scope scope : kAllScopes)
        EXPECT_FALSE(actionManager->tableForPublic(scope).key("s:New").isEmpty());
    dialog.readSettings();
    remove();
    dialog.saveSettings();
    scriptManager->readScripts();
    actionManager->reloadShortcuts();
    EXPECT_FALSE(scriptManager->scriptExists("New"));
    EXPECT_EQ(actionManager->keymap(), actionManager->defaultKeymap());
}

TEST_F(TestShortcutDialog, oneRowPerActionAndAutomaticFolderBinding) {
    const auto snapshot = actionManager->keymap();
    SettingsDialog dialog;
    auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("shortcutsTableWidget"));
    ASSERT_NE(table, nullptr);
    QMap<QString, QString> displayedKeys;
    for(int r = 0; r < table->rowCount(); ++r) {
        const auto *keys = table->item(r, 1);
        if(!keys)
            continue;
        const auto *item = table->item(r, 0);
        ASSERT_NE(item, nullptr);
        const auto id = item->data(Qt::UserRole).toString();
        EXPECT_FALSE(displayedKeys.contains(id)) << qPrintable(id);
        displayedKeys.insert(id, keys->text());
    }
    QSet<QString> boundActions;
    for(Scope scope : kAllScopes) {
        for(auto it = snapshot[scope].cbegin(); it != snapshot[scope].cend(); ++it) {
            boundActions.insert(it.value());
            EXPECT_TRUE(displayedKeys.value(it.value()).contains(it.key()))
                << qPrintable(it.value()) << " is missing " << qPrintable(it.key());
        }
    }
    EXPECT_EQ(displayedKeys.size(), boundActions.size());
    auto *filter = dialog.findChild<QLineEdit *>(QStringLiteral("shortcutFilter"));
    ASSERT_NE(filter, nullptr);
    filter->setText(QStringLiteral("gridSelectAll"));
    const int gridRow = rowFor(table, "gridSelectAll");
    ASSERT_GE(gridRow, 0);
    EXPECT_EQ(rowFor(table, "quickCopy"), -1);
    table->setCurrentCell(gridRow, 0);
    QTimer::singleShot(0, &dialog, [] {
        auto *editor = qobject_cast<ShortcutCreatorDialog *>(QApplication::activeModalWidget());
        ASSERT_NE(editor, nullptr);
        EXPECT_EQ(editor->selectedAction(), QStringLiteral("gridSelectAll"));
        editor->setShortcut(QStringLiteral("F7"));
        editor->accept();
    });
    ASSERT_TRUE(QMetaObject::invokeMethod(&dialog, "addShortcut"));
    dialog.saveShortcuts();
    auto expected = snapshot;
    expected[Scope::Grid].insert(QStringLiteral("F7"), QStringLiteral("gridSelectAll"));
    EXPECT_EQ(actionManager->keymap(), expected);
    actionManager->applyKeymap(snapshot);
}

TEST_F(TestShortcutDialog, editingTheMouseMenuKeepsTheMenuKeyAfterReload) {
    FreshSettings fresh;
    SettingsDialog dialog;
    auto *table = dialog.findChild<QTableWidget *>("shortcutsTableWidget");
    ASSERT_NE(table, nullptr);
    const int row = rowFor(table, "contextMenu");
    ASSERT_GE(row, 0);
    QTimer::singleShot(0, &dialog, [&dialog] {
        ASSERT_NO_FATAL_FAILURE(chooseBinding("RMB"));
        QTimer::singleShot(0, &dialog, [] {
            auto *editor = qobject_cast<ShortcutCreatorDialog *>(QApplication::activeModalWidget());
            ASSERT_NE(editor, nullptr);
            EXPECT_EQ(editor->selectedShortcut(), "RMB");
            QTest::mouseClick(editor->findChild<KeySequenceEdit *>(), Qt::MiddleButton, Qt::ControlModifier);
            editor->accept();
        });
    });
    ASSERT_TRUE(QMetaObject::invokeMethod(&dialog, "editShortcut", Q_ARG(int, row)));
    dialog.saveSettings();
    actionManager->resetDefaults();
    actionManager->reloadShortcuts();
    EXPECT_EQ(actionManager->actionForToken("Menu"), "contextMenu");
    EXPECT_EQ(actionManager->actionForToken("Ctrl+MiddleButton"), "contextMenu");
    EXPECT_TRUE(actionManager->actionForToken("RMB").isEmpty());
    table->setCurrentCell(rowFor(table, "contextMenu"), 0);
    QTimer::singleShot(0, &dialog, [] {
        chooseBinding("Menu");
    });
    ASSERT_TRUE(QMetaObject::invokeMethod(&dialog, "removeShortcut"));
    const int remaining = rowFor(table, "contextMenu");
    ASSERT_GE(remaining, 0);
    EXPECT_EQ(table->item(remaining, 1)->text(), "Ctrl+MiddleButton");
}

TEST_F(TestShortcutDialog, unassignedActionsExpandInPlaceAndStaySearchableWhenCollapsed) {
    const auto snapshot = actionManager->keymap();
    SettingsDialog dialog;
    auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("shortcutsTableWidget"));
    ASSERT_NE(table, nullptr);
    auto *search = dialog.findChild<QLineEdit *>(QStringLiteral("shortcutFilter"));
    ASSERT_NE(search, nullptr);
    dialog.show();
    dialog.findChild<QStackedWidget *>("stackedWidget")->setCurrentWidget(dialog.findChild<QWidget *>("Controls"));
    ASSERT_TRUE(QTest::qWaitForWindowActive(&dialog));
    const auto toggle = [table] {
        return qobject_cast<QPushButton *>(table->cellWidget(table->rowCount() - 1, 0));
    };
    const auto unassignedCount = [&] {
        static const QRegularExpression number(QStringLiteral("\\d+"));
        return number.match(toggle()->text()).captured().toInt();
    };
    EXPECT_EQ(rowFor(table, "lockZoom"), -1);
    ASSERT_NE(toggle(), nullptr);
    const int initialCount = unassignedCount();
    ASSERT_GT(initialCount, 0);
    table->scrollToBottom();
    QTest::mouseClick(toggle(), Qt::LeftButton);
    EXPECT_GE(rowFor(table, "lockZoom"), 0);
    ASSERT_NE(table->currentItem(), nullptr);
    EXPECT_TRUE(table->viewport()->rect().intersects(table->visualItemRect(table->currentItem())));
    search->setText("quickCopy");
    search->clear();
    EXPECT_GE(rowFor(table, "lockZoom"), 0);
    table->setFocus();
    table->setCurrentCell(table->rowCount() - 2, 0);
    QTest::keyClick(table, Qt::Key_Down);
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Space);
    EXPECT_EQ(rowFor(table, "lockZoom"), -1);
    search->setText(QStringLiteral("lockZoom"));
    EXPECT_EQ(toggle(), nullptr);
    const int row = rowFor(table, QStringLiteral("lockZoom"));
    ASSERT_GE(row, 0);
    EXPECT_FALSE(table->item(row, 1)->text().isEmpty());
    QTimer::singleShot(0, &dialog, [] {
        auto *editor = qobject_cast<ShortcutCreatorDialog *>(QApplication::activeModalWidget());
        ASSERT_NE(editor, nullptr);
        EXPECT_EQ(editor->selectedAction(), QStringLiteral("lockZoom"));
        editor->setShortcut(QStringLiteral("F8"));
        editor->accept();
    });
    ASSERT_TRUE(QMetaObject::invokeMethod(&dialog, "editShortcut", Q_ARG(int, row)));
    search->clear();
    const int assigned = rowFor(table, "lockZoom");
    ASSERT_GE(assigned, 0);
    EXPECT_EQ(rowFor(table, "lockView"), -1);
    ASSERT_NE(toggle(), nullptr);
    EXPECT_EQ(unassignedCount(), initialCount - 1);
    dialog.saveShortcuts();
    EXPECT_EQ(actionManager->tableForPublic(Scope::Document).value("F8"), QStringLiteral("lockZoom"));
    table->setCurrentCell(assigned, 0);
    ASSERT_TRUE(QMetaObject::invokeMethod(&dialog, "removeShortcut"));
    EXPECT_GE(rowFor(table, "lockZoom"), 0);
    ASSERT_TRUE(QMetaObject::invokeMethod(&dialog, "resetShortcuts"));
    EXPECT_EQ(rowFor(table, "lockZoom"), -1);
    dialog.reject();
    EXPECT_EQ(actionManager->tableForPublic(Scope::Document).value("F8"), QStringLiteral("lockZoom"));
    actionManager->applyKeymap(snapshot);
}

TEST_F(TestShortcutDialog, removeOneOfSeveralKeysKeepsOtherGestures) {
    const auto snapshot = actionManager->keymap();
    SettingsDialog dialog;
    auto *table = dialog.findChild<QTableWidget *>(QStringLiteral("shortcutsTableWidget"));
    ASSERT_NE(table, nullptr);
    const auto row = rowFor(table, QStringLiteral("toggleFullscreen"));
    ASSERT_GE(row, 0);
    table->setCurrentCell(row, 0);
    QTimer::singleShot(0, &dialog, [] {
        chooseBinding("F11");
    });
    ASSERT_TRUE(QMetaObject::invokeMethod(&dialog, "removeShortcut"));
    EXPECT_EQ(actionManager->keymap(), snapshot);
    dialog.saveShortcuts();
    auto expected = snapshot;
    expected[Scope::Global].remove(QStringLiteral("F11"));
    EXPECT_EQ(actionManager->keymap(), expected);
    actionManager->applyKeymap(snapshot);
}

TEST_F(TestShortcutDialog, captureDistinguishesReservedKeysFromModifiedReturns) {
    ShortcutCreatorDialog editor(actionManager->keymap(), scriptManager->allScripts(), nullptr);
    auto *actions = editor.findChild<QComboBox *>("actionsComboBox");
    auto *capture = editor.findChild<KeySequenceEdit *>();
    auto *warning = editor.findChild<QLabel *>("warningLabel");
    auto *ok = editor.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok);
    ASSERT_TRUE(actions && capture && warning && ok);
    for(const char *id : {"gridOpen", "gridSelectNext", "closeFullScreenOrExit"})
        EXPECT_EQ(actions->findData(QString::fromLatin1(id)), -1);
    editor.setAction("gridSelectAll");
    editor.setShortcut("WheelUp");
    EXPECT_FALSE(ok->isEnabled());
    editor.setAction("toggleFolderView");
    EXPECT_TRUE(ok->isEnabled());
    editor.show();
    editor.activateWindow();
    ASSERT_TRUE(QTest::qWaitForWindowActive(&editor));
    capture->setFocus();
    QTest::mouseDClick(capture, Qt::RightButton, Qt::AltModifier);
    QTest::mouseRelease(capture, Qt::RightButton, Qt::AltModifier);
    EXPECT_EQ(editor.selectedShortcut(), "Alt+RMB_DoubleClick");
    QTest::mouseClick(capture, Qt::MiddleButton, Qt::ControlModifier | Qt::ShiftModifier);
    EXPECT_EQ(editor.selectedShortcut(), "Ctrl+Shift+MiddleButton");
    ASSERT_TRUE(coretest::deliverWindowKey(capture, Qt::Key_Return));
    EXPECT_FALSE(ok->isEnabled());
    EXPECT_FALSE(warning->text().isEmpty());
    for(auto mod : {Qt::ControlModifier, Qt::AltModifier, Qt::ShiftModifier, Qt::MetaModifier}) {
        ASSERT_TRUE(coretest::deliverWindowKey(capture, Qt::Key_Return, mod));
        const auto token = editor.selectedShortcut();
        EXPECT_TRUE(ok->isEnabled());
        EXPECT_EQ(token, QKeySequence(mod | Qt::Key_Enter).toString());
        ASSERT_TRUE(coretest::deliverWindowKey(capture, Qt::Key_Enter, mod | Qt::KeypadModifier));
        EXPECT_EQ(editor.selectedShortcut(), token);
    }
    ASSERT_TRUE(coretest::deliverWindowKey(capture, Qt::Key_Tab));
    EXPECT_FALSE(capture->hasFocus());
    capture->setFocus();
    ASSERT_TRUE(coretest::deliverWindowKey(capture, Qt::Key_Escape));
    EXPECT_FALSE(editor.isVisible());
    EXPECT_EQ(editor.result(), QDialog::Rejected);
}

TEST_F(TestShortcutDialog, decliningProtectedRemovalOrDisplacementKeepsOriginalKeys) {
    FreshSettings fresh;
    SettingsDialog dialog;
    auto *table = dialog.findChild<QTableWidget *>("shortcutsTableWidget");
    ASSERT_NE(table, nullptr);
    int confirmations = 0;
    const auto decline = [&] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        ASSERT_NE(box, nullptr);
        ++confirmations;
        box->button(QMessageBox::No)->click();
    };
    table->setCurrentCell(rowFor(table, "moveToTrash"), 0);
    QTimer::singleShot(0, &dialog, decline);
    ASSERT_TRUE(QMetaObject::invokeMethod(&dialog, "removeShortcut"));
    ASSERT_EQ(confirmations, 1);
    table->setCurrentCell(rowFor(table, "quickCopy"), 0);
    QTimer::singleShot(0, &dialog, [&] {
        auto *editor = qobject_cast<ShortcutCreatorDialog *>(QApplication::activeModalWidget());
        ASSERT_NE(editor, nullptr);
        editor->setShortcut("Del");
        editor->accept();
        QTimer::singleShot(0, &dialog, decline);
    });
    ASSERT_TRUE(QMetaObject::invokeMethod(&dialog, "addShortcut"));
    EXPECT_EQ(confirmations, 2);
    dialog.saveShortcuts();
    EXPECT_EQ(actionManager->keymap(), actionManager->defaultKeymap());
}
