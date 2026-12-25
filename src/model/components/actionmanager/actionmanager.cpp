#include "actionmanager.h"

#include "actions_table.h"
#include "shortcutprojection.h"

#include <functional>
#include <utility>
#include <QApplication>
#include <QWidget>

ActionManager *actionManager = nullptr;

ActionManager::ActionManager(QObject *parent)
    : QObject(parent), m_projection(std::make_unique<ShortcutProjection>(this, [this](const QString &action) {
          invokeAction(action);
      })) {
    connect(qApp, &QApplication::focusChanged, this, &ActionManager::refreshGlobalShortcuts);
}
//------------------------------------------------------------------------------
ActionManager::~ActionManager() = default;
//------------------------------------------------------------------------------
ActionManager *ActionManager::getInstance() {
    if(!actionManager) {
        actionManager = new ActionManager();
        actionManager->initActions();
        actionManager->initDefaults();
        actionManager->reloadShortcuts();
    }
    return actionManager;
}
//------------------------------------------------------------------------------
// The registry, from the table: one stateless QAction per row, in the table's
// order (which is the order the old hand-written list kept). A row without a
// connectAction in core.cpp is an action the keymap can bind and invoke that
// does nothing — exactly the silence R12 reads the table against the connects.
void ActionManager::initActions() {
    for(const ActionDesc &row : ActionTable::kActions)
        addAction(QString::fromLatin1(row.name), row.requirement);
}

QAction *ActionManager::addAction(const QString &name, ActionRequirement requirement) {
    if(m_actions.contains(name))
        qFatal("addAction: '%s' is already registered", qPrintable(name));
    auto *a = new RegisteredAction(requirement, this);
    a->setObjectName(name);
    // every projected shortcut is application-wide: the actions live on
    // ActionManager, not in any window's subtree, so a WindowShortcut context
    // could never resolve
    a->setShortcutContext(Qt::ApplicationShortcut);
    m_actions.insert(name, a);
    connect(a, &QAction::triggered, this, [this, a](bool checked) {
        if(allowAction(a))
            emit a->invoked(checked);
    });
    return a;
}

void ActionManager::setDocumentEditGuard(QObject *context, std::function<bool()> allowed) {
    m_documentEditContext = context;
    m_documentEditAllowed = std::move(allowed);
}

bool ActionManager::allowAction(const RegisteredAction *a) {
    if(a->m_requirement != ActionRequirement::DocumentEdit)
        return true;
    if(m_documentEditContext && m_documentEditAllowed && m_documentEditAllowed())
        return true;
    emit documentEditRefused();
    return false;
}
//------------------------------------------------------------------------------
// Rebuild the Qt claim sets when a surface or the stored bindings change.
void ActionManager::attachWindowSurface(QWidget *surface) {
    // a QAction's shortcuts are inert until the action is added to a widget
    // (pinned in dispatch_probe_tests) — the window is that widget
    if(m_windowSurface == surface)
        return;
    // detach: take the actions back off the old window before the pointer is
    // replaced. A QAction's shortcut is live exactly while it is added to a
    // widget, so leaving them on a still-alive surface would keep them firing
    // after the new window attached — the same one-owner rule as everything
    // else in this tree.
    if(m_windowSurface) {
        for(QAction *a : std::as_const(m_actions))
            m_windowSurface->removeAction(a);
    }
    m_windowSurface = surface;
    if(!m_windowSurface) {
        applyKeyboardProjection();
        return;
    }
    for(QAction *a : std::as_const(m_actions))
        m_windowSurface->addAction(a);
    // The same destroyed hook the grid and document surfaces carry. It is
    // not a crash fix today — ActionManager is a never-destructed singleton,
    // so the dangling pointer is only ever compared, never dereferenced, and
    // ASan has nothing to report. It is the implicit context removed: the
    // safety of this pointer rested on two unstated assumptions, "the
    // singleton outlives every window" and "the next Core re-attaches before
    // anyone reads it". The guard makes it explicit, and the guard matters:
    // an unconditional clear would erase a NEWER surface's pointer when an
    // OLDER window dies late.
    connect(m_windowSurface, &QObject::destroyed, this, [this](QObject *dead) {
        if(m_windowSurface != dead)
            return; // a newer surface already replaced this one
        m_windowSurface = nullptr;
        m_projection->forgetWindow();
        applyKeyboardProjection();
    });
    applyKeyboardProjection();
}
//------------------------------------------------------------------------------
void ActionManager::attachGridSurface(QWidget *surface) {
    if(m_gridSurface == surface)
        return;
    m_gridSurface = surface;
    if(m_gridSurface) {
        // the surface dies with the window it belongs to; its QShortcuts are
        // its children, so the projections die with it and the stale pointer
        // is cleaned up here rather than in a destructor nobody owns
        connect(m_gridSurface, &QObject::destroyed, this, [this](QObject *dead) {
            if(m_gridSurface != dead)
                return; // a newer surface already replaced this one
            m_gridSurface = nullptr;
            m_projection->forgetGrid();
            applyKeyboardProjection();
        });
    }
    applyKeyboardProjection();
}
//------------------------------------------------------------------------------
void ActionManager::attachDocumentSurface(QWidget *surface) {
    if(m_documentSurface == surface)
        return;
    m_documentSurface = surface;
    if(m_documentSurface) {
        connect(m_documentSurface, &QObject::destroyed, this, [this](QObject *dead) {
            if(m_documentSurface != dead)
                return; // a newer surface already replaced this one
            m_documentSurface = nullptr;
            m_projection->forgetDocument();
            applyKeyboardProjection();
        });
    }
    applyKeyboardProjection();
}

bool ActionManager::gridHasFocus() const {
    const auto *focus = QApplication::focusWidget();
    return m_gridSurface && focus && (focus == m_gridSurface || m_gridSurface->isAncestorOf(focus));
}
//------------------------------------------------------------------------------
void ActionManager::eraseAction(Keymap::Table &table, const QString &actionName) {
    table.removeIf([&](auto it) {
        return it.value() == actionName;
    });
}

void ActionManager::commit(Scope scope, const TableMutator &mutate) {
    auto next = m_keymap;
    mutate(next[scope]);
    applyKeymap(std::move(next));
}

// Canonicalize before storing or comparing. Qt accepts alternate modifier
// orders and key names, and Return and keypad Enter share one binding.
QString Keymap::canonicalToken(const QString &token) {
    if(isPointerToken(token)) {
        auto parts = token.split(QLatin1Char('+'));
        const auto button = parts.takeLast();
        for(const auto &part : std::as_const(parts)) {
            if(!inputMap->modifiers().contains(part))
                return {};
        }
        parts.removeDuplicates();
        parts.sort(); // same order as ShortcutBuilder::modifierKeys
        parts.append(button);
        return parts.join(QLatin1Char('+'));
    }
    const auto seq = QKeySequence::fromString(token);
    if(seq.isEmpty() || seq[0].key() == Qt::Key_unknown)
        return {};
    if(seq.count() == 1)
        return QKeySequence(normalizedKey(seq[0])).toString(QKeySequence::PortableText);
    return seq.toString(QKeySequence::PortableText);
}

bool Keymap::isReserved(Scope scope, const QString &token) {
    if(token.isEmpty() || isPointerToken(token))
        return false;
    const auto seq = QKeySequence::fromString(token);
    for(int i = 0; i < seq.count(); ++i) {
        const auto key = normalizedKey(seq[i]);
        if(key.keyboardModifiers() & ~Qt::KeypadModifier)
            continue;
        const auto bare = QKeySequence(key.key()).toString(QKeySequence::PortableText);
        for(const auto &binding : ActionTable::kFixedBindings) {
            if(bare == QLatin1String(binding.token) &&
               (scope == Scope::Global || binding.scope == Scope::Global || binding.scope == scope ||
                (scope == Scope::Inspect && binding.scope == Scope::Document)))
                return true;
        }
    }
    return false;
}

Keymap::Table Keymap::local(Scope scope) const {
    auto result = (*this)[scope];
    for(const auto &binding : ActionTable::kFixedBindings) {
        if(binding.scope == scope)
            result.insert(QString::fromLatin1(binding.token), QString::fromLatin1(binding.action));
    }
    return result;
}

Keymap::Table Keymap::globalsFor(bool folder) const {
    auto result = local(Scope::Global);
    if(folder) {
        result.removeIf([](auto it) {
            const auto *row = ActionTable::descFor(it.value());
            return row && row->requirement != ActionRequirement::Unrestricted;
        });
    }
    return result;
}

Keymap::Table Keymap::effective(Scope scope) const {
    auto result = globalsFor(scope == Scope::Grid);
    if(scope == Scope::Inspect)
        result.insert(local(Scope::Document));
    if(scope != Scope::Global)
        result.insert(local(scope));
    return result;
}

QList<ShortcutBinding> Keymap::bindingsFor(const QString &action) const {
    QList<ShortcutBinding> result;
    for(auto scope : kAllScopes) {
        const auto &table = (*this)[scope];
        for(auto it = table.cbegin(); it != table.cend(); ++it) {
            if(it.value() == action)
                result.append({scope, it.key()});
        }
    }
    return result;
}

Scope Keymap::preferredScope(const QString &action, const QString &token) {
    // Restore a shipped binding in its original place (e.g. Menu and RMB).
    for(const auto &binding : ActionTable::kDefaultBindings) {
        if(action == QLatin1String(binding.action) && token == QLatin1String(binding.token))
            return binding.scope;
    }
    if(const auto *row = ActionTable::descFor(action))
        return row->home;
    return Scope::Global; // external commands use the current image or folder selection
}

bool Keymap::canAssign(Scope scope, const QString &token, const QString &action) {
    if(canonicalToken(token).isEmpty() || isReserved(scope, token))
        return false;
    if(scope == Scope::Grid && isPointerToken(token))
        return false; // the grid owns its mouse, wheel and drag interactions
    if(const auto *row = ActionTable::descFor(action))
        return row->bindableIn(scope);
    return action.startsWith(QLatin1String("s:")) && action.size() > 2;
}

bool ActionManager::canBind(Scope scope, const QString &token, const QString &action) {
    return Keymap::canAssign(scope, token, action) && validateAction(action) != ACTION_INVALID;
}

void ActionManager::applyKeymap(Keymap bindings) {
    for(Scope scope : kAllScopes) {
        auto &table = bindings[scope];
        const auto entries = std::exchange(table, {});
        for(auto it = entries.cbegin(); it != entries.cend(); ++it) {
            if(canBind(scope, it.key(), it.value()))
                table.insert(Keymap::canonicalToken(it.key()), it.value());
        }
    }
    if(m_keymap == bindings)
        return;
    m_keymap = std::move(bindings);
    applyKeyboardProjection();
}

QList<QKeySequence> ActionManager::sequencesForToken(const QString &token) {
    const auto seq = QKeySequence::fromString(token);
    if(seq.isEmpty())
        return {};
    if(seq.count() == 1) {
        const auto key = normalizedKey(seq[0]);
        if(key.key() == Qt::Key_Enter)
            return {QKeySequence(key.keyboardModifiers() | Qt::Key_Return), QKeySequence(key)};
        if(key.key() == Qt::Key_Escape)
            return {QKeySequence(key)};
    }
    return {seq};
}

QString scopeTag(Scope scope) {
    switch(scope) {
    case Scope::Global: return QStringLiteral("all");
    case Scope::Document: return QStringLiteral("document");
    case Scope::Grid: return QStringLiteral("grid");
    case Scope::Inspect: return QStringLiteral("inspect");
    }
    return QString();
}

void ActionManager::applyKeyboardProjection() {
    m_projection->rebuildGrid(m_gridSurface, m_keymap.local(Scope::Grid));
    m_projection->rebuildDocument(m_documentSurface, m_keymap.local(Scope::Document), m_keymap[Scope::Inspect],
                                  m_inspectMode);
    refreshGlobalShortcuts();
}

// Qt sees two live shortcuts for one sequence as ambiguous. Withdraw only
// the inherited claims shadowed by the current view. Keep them withdrawn
// when focus moves from the canvas to its side panel (e.g. a remapped Del
// must not revert to trash while the crop editor owns the keyboard).
void ActionManager::refreshGlobalShortcuts() {
    const bool grid = gridHasFocus();
    auto globals = m_keymap.globalsFor(!m_documentActive || grid);
    const bool document = m_documentActive && m_documentSurface && !grid;
    globals.removeIf([&](auto it) {
        return (grid && m_keymap[Scope::Grid].contains(it.key())) ||
               (document && (m_keymap[Scope::Document].contains(it.key()) ||
                             (m_inspectMode && m_keymap[Scope::Inspect].contains(it.key()))));
    });
    QMap<QString, QAction *> actions;
    for(auto it = m_actions.constBegin(); it != m_actions.constEnd(); ++it)
        actions.insert(it.key(), it.value());
    m_projection->reproject(m_windowSurface, globals, actions);
}

//------------------------------------------------------------------------------
void ActionManager::initDefaults() {
    for(const DefaultBinding &binding : ActionTable::kDefaultBindings)
        m_defaults[binding.scope].insert(QString::fromLatin1(binding.token), QString::fromLatin1(binding.action));
}

//------------------------------------------------------------------------------
void ActionManager::addShortcut(const QString &keys, const QString &action) {
    insertShortcut(Scope::Global, keys, action);
}
//------------------------------------------------------------------------------
void ActionManager::removeShortcut(const QString &keys) {
    commit(Scope::Global, [&](QMap<QString, QString> &t) {
        t.remove(Keymap::canonicalToken(keys));
    });
}
//------------------------------------------------------------------------------
QStringList ActionManager::actionList() {
    return m_actions.keys();
}

QAction *ActionManager::action(const QString &name) const {
    return m_actions.value(name, nullptr);
}
//------------------------------------------------------------------------------
const QMap<QString, QString> &ActionManager::allShortcuts() {
    return m_keymap[Scope::Global];
}
//------------------------------------------------------------------------------
void ActionManager::removeAllShortcuts() {
    commit(Scope::Global, [](QMap<QString, QString> &t) {
        t.clear();
    });
}
//------------------------------------------------------------------------------
// Removes all shortcuts for specified action. Slow (reverse map lookup).
void ActionManager::removeAllShortcuts(const QString &actionName) {
    if(validateAction(actionName) == ActionType::ACTION_INVALID)
        return;
    commit(Scope::Global, [&](QMap<QString, QString> &t) {
        eraseAction(t, actionName);
    });
}
//------------------------------------------------------------------------------
QString ActionManager::keyForNativeScancode(quint32 scanCode) {
    if(inputMap->keys().contains(scanCode)) {
        return inputMap->keys()[scanCode];
    }
    return "";
}
//------------------------------------------------------------------------------
void ActionManager::resetDefaults() {
    applyKeymap(m_defaults);
}

void ActionManager::setDocumentActive(bool active) {
    if(m_documentActive == active)
        return;
    m_documentActive = active;
    refreshGlobalShortcuts();
}
//------------------------------------------------------------------------------
void ActionManager::setInspectMode(bool inspect) {
    if(m_inspectMode == inspect)
        return;
    m_inspectMode = inspect;
    m_projection->applyInspect(m_inspectMode);
    refreshGlobalShortcuts();
}
//------------------------------------------------------------------------------
//------------------------------------------------------------------------------
const QMap<QString, QString> &ActionManager::tableForPublic(Scope scope) const {
    return m_keymap[scope];
}

void ActionManager::insertShortcut(Scope scope, const QString &keys, const QString &action) {
    if(!canBind(scope, keys, action))
        return;
    commit(scope, [&](QMap<QString, QString> &t) {
        t.insert(Keymap::canonicalToken(keys), action);
    });
}

void ActionManager::removeAllShortcuts(Scope scope) {
    commit(scope, [](QMap<QString, QString> &t) {
        t.clear();
    });
}

void ActionManager::removeAllShortcuts(Scope scope, const QString &actionName) {
    if(validateAction(actionName) == ActionType::ACTION_INVALID)
        return;
    commit(scope, [&](QMap<QString, QString> &t) {
        eraseAction(t, actionName);
    });
}

void ActionManager::saveScope(Scope scope) {
    settings->saveShortcuts(m_keymap[scope], scopeTag(scope), m_defaults[scope]);
}

//------------------------------------------------------------------------------
//------------------------------------------------------------------------------
//------------------------------------------------------------------------------
//------------------------------------------------------------------------------
bool isSubjectChangingAction(const QString &actionName) {
    // everything whose effect is "the file under the user's attention is now a
    // different one". A floating surface that yields these to the action system
    // stops being able to say what it is acting on. The list is a property of
    // what each action DOES, so it lives on the action's row (actions_table.h)
    // next to its name — one place an action is described, not four.
    for(const ActionDesc &row : ActionTable::kActions)
        if(actionName == QLatin1String(row.name))
            return row.subjectChanging;
    return false;
}
//------------------------------------------------------------------------------
QMap<QString, QString> ActionManager::documentShortcutView() const {
    return m_keymap.effective(m_inspectMode ? Scope::Inspect : Scope::Document);
}

QString ActionManager::actionForKeySequence(const QKeySequence &sequence) const {
    return actionForToken(sequence.toString(QKeySequence::PortableText));
}

QString ActionManager::actionForToken(const QString &token) const {
    const auto key = Keymap::canonicalToken(token);
    if(gridHasFocus() && !isPointerToken(key))
        return m_keymap.effective(Scope::Grid).value(key);
    if(m_documentActive)
        return documentShortcutView().value(key);
    return m_keymap.globalsFor(true).value(key);
}

bool ActionManager::panelOwnsKey(const QKeyEvent *event) const {
    return dialogKey(event) != DialogKey::Other ||
           isSubjectChangingAction(actionForKeySequence(QKeySequence(event->keyCombination())));
}

const QString ActionManager::shortcutForAction(const QString &action) {
    return documentShortcutView().key(action);
}

bool ActionManager::invokeAction(const QString &actionName) {
    ActionType type = validateAction(actionName);
    if(type == ActionType::ACTION_NORMAL) {
        auto *a = m_actions.value(actionName);
        if(!allowAction(a))
            return false;
        // Keep QAction observers and native keyboard delivery on the same
        // trigger path. The relay rechecks the same pure predicate.
        a->trigger();
        return true;
    } else if(type == ActionType::ACTION_SCRIPT) {
        QString scriptName = actionName;
        scriptName.remove(0, 2); // remove the "s:" prefix
        emit runScript(scriptName);
        return true;
    }
    return false;
}
//------------------------------------------------------------------------------
bool ActionManager::invokeActionForShortcut(const QString &shortcut) {
    if(shortcut.isEmpty())
        return false;
    const QString action = actionForToken(shortcut);
    if(action.isEmpty())
        return false;
    return invokeAction(action);
}
//------------------------------------------------------------------------------
inline ActionType ActionManager::validateAction(const QString &actionName) {
    if(m_actions.contains(actionName))
        return ActionType::ACTION_NORMAL;
    if(actionName.startsWith("s:")) {
        QString scriptName = actionName;
        scriptName.remove(0, 2);
        if(scriptManager->scriptExists(scriptName))
            return ActionType::ACTION_SCRIPT;
    }
    return ActionType::ACTION_INVALID;
}
//------------------------------------------------------------------------------
void ActionManager::reloadShortcuts() {
    auto bindings = m_defaults;
    for(Scope scope : kAllScopes) {
        // Retired actions and missing scripts must not mask current defaults.
        settings->readShortcuts(bindings[scope], scopeTag(scope), [this, scope](const auto &token, const auto &action) {
            return canBind(scope, token, action);
        });
    }
    applyKeymap(std::move(bindings));
}

bool ActionManager::processEvent(QInputEvent *event) {
    return invokeActionForShortcut(ShortcutBuilder::fromEvent(event));
}
//------------------------------------------------------------------------------
