#include <span>
#include "shortcutcreatordialog.h"
#include "ui_shortcutcreatordialog.h"

#include <QStandardItemModel>
#include <utility>
#include <QFileDialog>
#include <QCoreApplication>

import impulse.commands;
import impulse.actions;
import impulse.input;

ShortcutCreatorDialog::ShortcutCreatorDialog(const Keymap &bindings, const QMap<QString, Script> &commands,
                                             QWidget *parent, ShortcutBinding original)
    : QDialog(parent), m_ui(new Ui::ShortcutCreatorDialog), m_bindings(bindings), m_original(std::move(original)),
      m_commands(commands) {
    m_ui->setupUi(this);
    setWindowTitle(tr("Add shortcut"));
    // Categories recur throughout the registry. Collect them before adding
    // their headings, so each appears once and names stay independent of IDs.
    QMap<QString, QList<const ActionDesc *>> categories;
    for(const auto &row : ActionTable::actions()) {
        if(row.policy != ActionDesc::Policy::Reserved)
            categories[tr(row.category)].append(&row);
    }
    auto *actions = m_ui->actionsComboBox;
    auto *model = qobject_cast<QStandardItemModel *>(actions->model());
    for(auto it = categories.cbegin(); it != categories.cend(); ++it) {
        actions->addItem(QStringLiteral("— %1 —").arg(it.key()));
        if(model)
            model->item(actions->count() - 1)->setFlags(Qt::NoItemFlags);
        for(const auto *entry : it.value())
            actions->addItem(QCoreApplication::translate("SettingsDialog", entry->display),
                             QString::fromLatin1(entry->name));
    }
    actions->setCurrentIndex(1);
    connect(actions, &QComboBox::currentIndexChanged, this, &ShortcutCreatorDialog::onShortcutEdited);
    auto *chooser = m_ui->commandsComboBox;
    chooser->addItem(tr("New command"));
    for(auto it = commands.cbegin(); it != commands.cend(); ++it)
        chooser->addItem(it.key(), it.key());
    chooser->setVisible(!commands.isEmpty());
    connect(chooser, &QComboBox::currentIndexChanged, this, [this] {
        const auto name = originalCommandName();
        m_ui->commandName->setText(name);
        m_ui->commandLine->setText(m_commands.value(name).command);
        onShortcutEdited();
    });
    m_ui->commandFields->hide();
    connect(m_ui->externalRadioButton, &QRadioButton::toggled, this, [this](bool external) {
        m_ui->actionsComboBox->setVisible(!external);
        m_ui->commandFields->setVisible(external);
        onShortcutEdited();
        adjustSize();
    });
    connect(m_ui->commandName, &QLineEdit::textChanged, this, &ShortcutCreatorDialog::onShortcutEdited);
    connect(m_ui->commandLine, &QLineEdit::textChanged, this, &ShortcutCreatorDialog::onShortcutEdited);
    connect(m_ui->browseCommand, &QPushButton::clicked, this, [this] {
        const auto file = QFileDialog::getOpenFileName(this, tr("Select a program or script"));
        if(!file.isEmpty()) {
            m_ui->commandLine->setText(QStringLiteral("\"%1\" %file%").arg(QDir::toNativeSeparators(file)));
            if(m_ui->commandName->text().isEmpty())
                m_ui->commandName->setText(QFileInfo(file).completeBaseName());
        }
    });
    setShortcut(m_original.token);
    onShortcutEdited();
}

ShortcutCreatorDialog::~ShortcutCreatorDialog() {
    delete m_ui;
}

QString ShortcutCreatorDialog::selectedAction() {
    if(m_ui->actionsRadioButton->isChecked()) {
        // the item DATA, never the visible text: the text is translated
        const QString name = m_ui->actionsComboBox->currentData(Qt::UserRole).toString();
        return name; // empty on a category header, which save treats as "no action"
    }
    return QStringLiteral("s:") + m_ui->commandName->text().trimmed();
}

QString ShortcutCreatorDialog::originalCommandName() const {
    return m_ui->commandsComboBox->currentData().toString();
}

QString ShortcutCreatorDialog::command() const {
    return m_ui->commandLine->text().trimmed();
}

QString ShortcutCreatorDialog::selectedShortcut() {
    return m_ui->sequenceEdit->sequence();
}

ShortcutBinding ShortcutCreatorDialog::selectedBinding() {
    const auto action = selectedAction();
    const auto token = canonicalToken(selectedShortcut());
    auto scope = ActionTable::preferredScope(action, token);
    // Keep the original placement when editing an existing custom binding,
    // including a command renamed in this dialog.
    const bool sameCommand =
        m_ui->externalRadioButton->isChecked() && m_originalAction == QStringLiteral("s:") + originalCommandName();
    if(!m_original.token.isEmpty() && (action == m_originalAction || sameCommand)) {
        // A custom placement survives an edit. For a shipped binding, choose
        // the placement of the new input just as Add would.
        if(m_original.scope != ActionTable::preferredScope(m_originalAction, m_original.token))
            scope = m_original.scope;
    } else if(token == m_original.token && m_original.scope != Scope::Global &&
              ActionTable::canAssign(m_original.scope, token, action))
        scope = m_original.scope;
    return {scope, token};
}

QString ShortcutCreatorDialog::situation(Scope scope) {
    switch(scope) {
    case Scope::Document: return tr("Viewing an image");
    case Scope::Grid: return tr("Browsing a folder");
    case Scope::Inspect: return tr("Original size or free zoom");
    case Scope::Global: return tr("Across views");
    }
    return {};
}

void ShortcutCreatorDialog::onShortcutEdited() {
    const auto action = selectedAction();
    const auto [scope, key] = selectedBinding();
    const bool external = m_ui->externalRadioButton->isChecked();
    const auto name = m_ui->commandName->text().trimmed();
    const bool duplicate = external && name != originalCommandName() && m_commands.contains(name);
    const bool validCommand = !name.isEmpty() && !duplicate && !Commands::splitCommandLine(command()).isEmpty();
    const bool menuOnly = external && selectedShortcut().isEmpty();
    const bool allowed = ActionTable::canAssign(scope, key, action);
    m_ui->buttonBox->button(QDialogButtonBox::Ok)->setEnabled((menuOnly || allowed) && (!external || validCommand));
    auto *warning = m_ui->warningLabel;
    warning->clear();
    if(duplicate)
        warning->setText(tr("A command with this name already exists."));
    else if(ActionTable::isReserved(scope, key))
        warning->setText(tr("This key is reserved for navigation or confirmation."));
    else if(scope == Scope::Grid && isPointerToken(key))
        warning->setText(tr("The folder grid handles mouse gestures itself. Choose a keyboard shortcut."));
    else if(!allowed && !selectedShortcut().isEmpty())
        warning->setText(tr("This input is unavailable for this action. Choose another shortcut."));
    else if(allowed) {
        const auto display = [](const QString &id) {
            const auto *row = ActionTable::descFor(id);
            return row ? QCoreApplication::translate("SettingsDialog", row->display) : id.mid(2);
        };
        QStringList messages;
        auto next = m_bindings;
        next[m_original.scope].remove(m_original.token);
        next[scope].insert(key, action);
        const auto previous = m_bindings[scope].value(key);
        if(!previous.isEmpty() && previous != action)
            messages << tr("Replaces %1").arg(display(previous));
        const auto doubleClick = QStringLiteral("_DoubleClick");
        QString related;
        if(isPointerToken(key) && !key.endsWith(QLatin1String("WheelUp")) && !key.endsWith(QLatin1String("WheelDown")))
            related = key.endsWith(doubleClick) ? key.chopped(doubleClick.size()) : key + doubleClick;
        for(auto view : {Scope::Document, Scope::Inspect, Scope::Grid}) {
            const auto before = ActionTable::effective(m_bindings, view).value(key);
            const auto bindings = ActionTable::effective(next, view);
            const auto after = bindings.value(key);
            if(!related.isEmpty() && after == action && bindings.contains(related)) {
                messages << tr("A double-click also sends the first click.");
                related.clear();
            }
            if(before.isEmpty() || before == action || before == previous || after.isEmpty())
                continue;
            if(view == Scope::Inspect && before == ActionTable::effective(m_bindings, Scope::Document).value(key) &&
               after == ActionTable::effective(next, Scope::Document).value(key))
                continue;
            messages << (after == action ? tr("%1: overrides %2").arg(situation(view), display(before))
                                         : tr("%1: keeps %2").arg(situation(view), display(after)));
        }
        warning->setText(messages.join(QStringLiteral("  ·  ")));
    }
}

void ShortcutCreatorDialog::setAction(const QString &action) {
    m_originalAction = action;
    if(action.startsWith(QLatin1String("s:"))) {
        m_ui->externalRadioButton->setChecked(true);
        auto *chooser = m_ui->commandsComboBox;
        chooser->setCurrentIndex(chooser->findData(action.mid(2)));
        return;
    }
    m_ui->actionsComboBox->setCurrentIndex(m_ui->actionsComboBox->findData(action));
    onShortcutEdited();
}

void ShortcutCreatorDialog::setShortcut(const QString &shortcut) {
    if(!shortcut.isEmpty()) {
        m_ui->sequenceEdit->setText(shortcut);
        onShortcutEdited();
    }
}
