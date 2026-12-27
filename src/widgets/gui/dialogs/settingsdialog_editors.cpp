#include <span>
#include "components/scriptmanager/scriptmanager.h"
#include "settingsdialog.h"
#include "ui_settingsdialog.h"

#include <QMessageBox>
#include <QPushButton>
#include <algorithm>
#include <utility>

import impulse.actions;
import impulse.theme;

void SettingsDialog::setColorScheme(ColorScheme colors) {
    // A fresh theme has no stored ID, and older custom edits kept the
    // previous preset's ID. Match the actual persisted colors instead.
    auto *themes = m_ui->themeSelectorComboBox;
    themes->setCurrentIndex(-1);
    for(int i = 0; i < themes->count(); ++i) {
        const auto preset = ThemeStore::colorScheme(static_cast<ColorSchemes>(themes->itemData(i).toInt()));
        if(std::all_of(themeColors().begin(), themeColors().end(), [&](const auto &role) {
               return colors.*role.scheme == preset.*role.scheme;
           })) {
            themes->setCurrentIndex(i);
            break;
        }
    }
    m_ui->colorSelectorAccent->setColor(colors.accent);
    m_ui->colorSelectorBackground->setColor(colors.background);
    m_ui->colorSelectorFullscreen->setColor(colors.background_fullscreen);
    m_ui->colorSelectorFolderview->setColor(colors.folderview);
    m_ui->colorSelectorFolderviewPanel->setColor(colors.folderview_topbar);
    m_ui->colorSelectorText->setColor(colors.text);
    m_ui->colorSelectorIcons->setColor(colors.icons);
    m_ui->colorSelectorWidget->setColor(colors.widget);
    m_ui->colorSelectorWidgetBorder->setColor(colors.widget_border);
    m_ui->colorSelectorOverlay->setColor(colors.overlay);
    m_ui->colorSelectorOverlayText->setColor(colors.overlay_text);
    m_ui->colorSelectorScrollbar->setColor(colors.scrollbar);
}

//------------------------------------------------------------------------------
void SettingsDialog::saveColorScheme() {
    if(m_ui->useSystemColorsCheckBox->isChecked()) {
        settings->setColorScheme(ThemeStore::colorScheme(COLORS_SYSTEM));
        return;
    }
    BaseColorScheme base;
    base.accent = m_ui->colorSelectorAccent->color();
    base.background = m_ui->colorSelectorBackground->color();
    base.background_fullscreen = m_ui->colorSelectorFullscreen->color();
    base.folderview = m_ui->colorSelectorFolderview->color();
    base.folderview_topbar = m_ui->colorSelectorFolderviewPanel->color();
    base.text = m_ui->colorSelectorText->color();
    base.icons = m_ui->colorSelectorIcons->color();
    base.widget = m_ui->colorSelectorWidget->color();
    base.widget_border = m_ui->colorSelectorWidgetBorder->color();
    base.overlay = m_ui->colorSelectorOverlay->color();
    base.overlay_text = m_ui->colorSelectorOverlayText->color();
    base.scrollbar = m_ui->colorSelectorScrollbar->color();
    const auto *themes = m_ui->themeSelectorComboBox;
    base.tid = themes->currentIndex() < 0 ? COLORS_CUSTOMIZED : themes->currentData().toInt();
    settings->setColorScheme(ThemeStore::fromBase(base));
}
//------------------------------------------------------------------------------
namespace {
QString bindingText(const QString &action, const ShortcutBinding &binding) {
    if(binding.scope == ActionTable::preferredScope(action, binding.token))
        return binding.token;
    return SettingsDialog::tr("%1 (%2)").arg(binding.token, ShortcutCreatorDialog::situation(binding.scope));
}

QString shortcutText(const Keymap &map, const QString &action) {
    QStringList keys;
    const auto bindings = ActionTable::bindingsFor(map, action);
    for(const auto &binding : bindings)
        keys << bindingText(action, binding);
    return keys.join(QStringLiteral("  ·  "));
}
}

// A row represents an action. Keep the actual bindings in the draft so the
// displayed text (including punctuation keys and hints) never needs parsing.
void SettingsDialog::renderShortcuts(const QString &focusAction) {
    auto *table = m_ui->shortcutsTableWidget;
    const auto query = m_ui->shortcutFilter->text().trimmed();
    const auto &defaults = actionManager->defaultKeymap();
    QMap<QString, QStringList> groups;
    for(const auto &entry : ActionTable::actions()) {
        if(entry.policy != ActionDesc::Policy::Reserved)
            groups[ShortcutCreatorDialog::tr(entry.category)].append(QString::fromLatin1(entry.name));
    }
    for(auto it = m_commands.cbegin(); it != m_commands.cend(); ++it)
        groups[tr("External commands")].append(QStringLiteral("s:") + it.key());

    QStringList extra;
    QTableWidgetItem *selected = nullptr;
    table->clearSpans();
    table->setRowCount(0);
    for(auto group = groups.cbegin(); group != groups.cend(); ++group) {
        bool needHeader = true;
        for(const auto &action : group.value()) {
            const auto *desc = ActionTable::descFor(action);
            const auto display = desc ? tr(desc->display) : action.mid(2);
            const auto keys = shortcutText(m_shortcuts, action);
            const auto preset = shortcutText(defaults, action);
            // Keep the row being edited visible even after removing its last custom key.
            if(query.isEmpty() && desc && keys.isEmpty() && preset.isEmpty() &&
               (m_showUnassigned || action != focusAction)) {
                extra.append(action);
                if(!m_showUnassigned)
                    continue;
            }
            if(!display.contains(query, Qt::CaseInsensitive) && !keys.contains(query, Qt::CaseInsensitive) &&
               !action.contains(query, Qt::CaseInsensitive) && !group.key().contains(query, Qt::CaseInsensitive))
                continue;
            if(needHeader) {
                const int row = table->rowCount();
                table->insertRow(row);
                auto *header = new QTableWidgetItem(group.key());
                auto bold = header->font();
                bold.setBold(true);
                header->setFont(bold);
                table->setItem(row, 0, header);
                table->setSpan(row, 0, 1, 2);
                needHeader = false;
            }
            const int row = table->rowCount();
            table->insertRow(row);
            auto *name = new QTableWidgetItem(display);
            if(action == focusAction)
                selected = name;
            name->setData(Qt::UserRole, action);
            if(!desc)
                name->setIcon(QIcon(QStringLiteral(":/res/icons/common/menuitem/run16.png")));
            name->setToolTip(display + QLatin1Char('\n') + (desc ? action : m_commands.value(action.mid(2)).command));
            table->setItem(row, 0, name);
            auto *cell = new QTableWidgetItem(keys.isEmpty() ? tr("Unassigned") : keys);
            auto hint = preset.isEmpty() ? tr("No default shortcut") : tr("Default: %1").arg(preset);
            if(!keys.isEmpty() && keys != preset)
                hint.prepend(keys + QLatin1Char('\n'));
            cell->setToolTip(hint);
            if(keys.isEmpty()) {
                cell->setForeground(table->palette().brush(QPalette::PlaceholderText));
                if(!preset.isEmpty())
                    cell->setText(tr("Unassigned (default: %1)").arg(preset));
            }
            table->setItem(row, 1, cell);
        }
    }
    if(!extra.isEmpty()) {
        const int row = table->rowCount();
        table->insertRow(row);
        table->setSpan(row, 0, 1, 2);
        auto *toggle = new QPushButton(table);
        toggle->setFlat(true);
        toggle->setText(m_showUnassigned ? tr("Hide extra unassigned actions (%1)").arg(extra.size())
                                         : tr("Show more unassigned actions (%1)").arg(extra.size()));
        table->setCellWidget(row, 0, toggle);
        connect(toggle, &QPushButton::clicked, this, [this, table, first = extra.first()] {
            m_showUnassigned = !m_showUnassigned;
            renderShortcuts(m_showUnassigned ? first : QString());
            table->setFocus();
            if(!m_showUnassigned)
                table->setCurrentCell(table->rowCount() - 1, 0);
        });
    }
    if(selected) {
        table->setCurrentItem(selected);
        table->scrollToItem(selected);
    }
}

QString SettingsDialog::rowAction(int row) const {
    const auto *item = m_ui->shortcutsTableWidget->item(row, 0);
    return item ? item->data(Qt::UserRole).toString() : QString();
}

ShortcutBinding SettingsDialog::chooseShortcut(int row, bool removing) {
    const auto action = rowAction(row);
    const auto keys = ActionTable::bindingsFor(m_shortcuts, action);
    const bool canDelete = removing && action.startsWith(QLatin1String("s:"));
    if(keys.size() < 2 && !canDelete)
        return keys.value(0);
    QMenu menu;
    for(int i = 0; i < keys.size(); ++i) {
        const auto label = bindingText(action, keys.at(i));
        menu.addAction(canDelete ? tr("Remove shortcut %1").arg(label) : label)->setData(i);
    }
    if(canDelete)
        menu.addAction(tr("Delete command and all its shortcuts"), this, [this, action] {
            auto next = m_shortcuts;
            for(auto scope : kAllScopes)
                next[scope].removeIf([&](auto it) {
                    return it.value() == action;
                });
            if(stageShortcuts(std::move(next))) {
                m_commands.remove(action.mid(2));
                renderShortcuts();
            }
        });
    auto *table = m_ui->shortcutsTableWidget;
    const auto rect = table->visualItemRect(table->item(row, 1));
    const auto *choice = menu.exec(table->viewport()->mapToGlobal(rect.bottomLeft()));
    return choice && choice->data().isValid() ? keys.at(choice->data().toInt()) : ShortcutBinding{};
}

void SettingsDialog::updateCommand(const QString &previous, const QString &name, const QString &command) {
    m_commands.insert(name, Script(command));
    if(previous.isEmpty() || previous == name)
        return;
    // The name identifies the same command in every view.
    m_commands.remove(previous);
    const auto previousId = QStringLiteral("s:") + previous;
    const auto target = QStringLiteral("s:") + name;
    for(auto view : kAllScopes) {
        for(auto &binding : m_shortcuts[view]) {
            if(binding == previousId)
                binding = target;
        }
    }
}

// A local override can hide or restore a protected shortcut without changing
// its stored binding. Compare the outcome in each view as well as the entry.
bool SettingsDialog::stageShortcuts(Keymap next) {
    QStringList affected;
    for(const auto &row : ActionTable::actions()) {
        if(row.policy != ActionDesc::Policy::System)
            continue;
        const auto name = QString::fromLatin1(row.name);
        for(auto scope : kAllScopes) {
            if(m_shortcuts[scope].keys(name) != next[scope].keys(name) ||
               ActionTable::effective(m_shortcuts, scope).keys(name) !=
                   ActionTable::effective(next, scope).keys(name)) {
                affected << tr(row.display);
                break;
            }
        }
    }
    if(!affected.isEmpty() &&
       QMessageBox::question(this, tr("Rebind a protected action"),
                             tr("Change the shortcuts for %1?").arg(affected.join(QStringLiteral(", "))),
                             QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return false;
    m_shortcuts = std::move(next);
    return true;
}

void SettingsDialog::changeShortcut(int row, bool adding) {
    const auto action = rowAction(row);
    if(!adding && action.isEmpty())
        return;
    const auto old = adding ? ShortcutBinding{} : chooseShortcut(row);
    if(!adding && old.token.isEmpty() && !ActionTable::bindingsFor(m_shortcuts, action).isEmpty())
        return;
    ShortcutCreatorDialog editor(m_shortcuts, m_commands, this, old);
    editor.setWindowTitle(adding ? tr("Add shortcut") : tr("Edit shortcut"));
    if(!action.isEmpty())
        editor.setAction(action);
    if(!editor.exec())
        return;
    const auto [scope, key] = editor.selectedBinding();
    const auto target = editor.selectedAction();
    const bool menuOnly = target.startsWith(QLatin1String("s:")) && editor.selectedShortcut().isEmpty();
    if(!menuOnly && !ActionTable::canAssign(scope, key, target))
        return;
    auto next = m_shortcuts;
    if(!old.token.isEmpty())
        next[old.scope].remove(old.token);
    if(!key.isEmpty())
        next[scope].insert(key, target);
    if(!stageShortcuts(std::move(next)))
        return;
    if(target.startsWith(QLatin1String("s:")))
        updateCommand(editor.originalCommandName(), target.mid(2), editor.command());
    renderShortcuts(target);
}

void SettingsDialog::addShortcut() {
    changeShortcut(m_ui->shortcutsTableWidget->currentRow(), true);
}

void SettingsDialog::editShortcut(int row) {
    changeShortcut(row, false);
}

void SettingsDialog::editShortcut() {
    editShortcut(m_ui->shortcutsTableWidget->currentRow());
}

void SettingsDialog::removeShortcut() {
    const int row = m_ui->shortcutsTableWidget->currentRow();
    const auto key = chooseShortcut(row, true);
    if(key.token.isEmpty())
        return;
    auto next = m_shortcuts;
    next[key.scope].remove(key.token);
    if(stageShortcuts(std::move(next)))
        renderShortcuts(rowAction(row));
}

void SettingsDialog::saveShortcuts() {
    scriptManager->applyScripts(m_commands);
    actionManager->applyKeymap(m_shortcuts);
}

void SettingsDialog::resetShortcuts() {
    if(stageShortcuts(actionManager->defaultKeymap()))
        renderShortcuts();
}
