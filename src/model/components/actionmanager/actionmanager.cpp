#include <span>
#include "components/scriptmanager/scriptmanager.h"
#include "actionmanager.h"

#include "shortcutprojection.h"

#include <functional>
#include <utility>
#include <QApplication>
#include <QWidget>

import impulse.actions;
import impulse.input;

ActionManager *actionManager = nullptr;

ActionManager::ActionManager(QObject *parent)
    : QObject(parent), m_navigationContext(this), m_canNavigate([] {
          return true;
      }),
      m_projection(std::make_unique<ShortcutProjection>(
          this,
          [this](const QString &name) {
              invokeAction(name);
          },
          [this](const QString &name) {
              return shortcutEnabled(name);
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
// The registry, from the table: one QAction per row, in the table's
// order (which is the order the old hand-written list kept). A row without a
// connectAction in core.cpp is an action the keymap can bind and invoke that
// does nothing — exactly the silence R12 reads the table against the connects.
void ActionManager::initActions() {
    for(const ActionDesc &row : ActionTable::actions())
        addAction(QString::fromLatin1(row.name), row.requirement, row.navigation);
}

void ActionManager::addAction(const QString &name, ActionRequirement requirement, NavigationRequirement navigation) {
    if(m_actions.contains(name))
        qFatal("addAction: '%s' is already registered", qPrintable(name));
    auto *a = new RegisteredAction(requirement, navigation, this);
    if(navigation != NavigationRequirement::None)
        m_navigationActions.append(a);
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
}

void ActionManager::setDocumentEditGuard(QObject *context, std::function<bool()> allowed) {
    m_documentEditContext = context;
    m_documentEditAllowed = std::move(allowed);
}

void ActionManager::setNavigationGuard(QObject *context, std::function<bool()> canNavigate,
                                       std::function<bool()> slideshowActive) {
    disconnect(m_navigationDestroyed);
    m_navigationContext = context;
    m_canNavigate = std::move(canNavigate);
    m_slideshowActive = std::move(slideshowActive);
    if(context)
        m_navigationDestroyed =
            connect(context, &QObject::destroyed, this, &ActionManager::refreshNavigationAvailability);
    refreshNavigationAvailability();
}

ActionManager::NavigationAvailability ActionManager::navigationAvailability() const {
    // Both predicates borrow the same owner. Once installed, an expired
    // guard cannot fall back to the standalone registry's initial permission.
    const bool allowed = m_navigationContext && m_canNavigate && m_canNavigate();
    return {allowed, m_documentActive, !allowed && slideshowActive()};
}

bool ActionManager::slideshowActive() const {
    return m_navigationContext && m_slideshowActive && m_slideshowActive();
}

bool ActionManager::NavigationAvailability::allows(const RegisteredAction *action) const {
    if(action->m_requirement == ActionRequirement::ImageView && !documentActive)
        return false;
    return canNavigate || (action->m_navigation == NavigationRequirement::StartSlideshow && canStopSlideshow);
}

void ActionManager::refreshNavigationAvailability() {
    // QAction::changed can synchronously replace the owner or change the
    // document. Discard the old snapshot before publishing to the surfaces.
    if(m_refreshingNavigation) {
        m_navigationRefreshRequested = true;
        return;
    }
    m_refreshingNavigation = true;
    bool changed = false;
    do {
        m_navigationRefreshRequested = false;
        const auto availability = navigationAvailability();
        for(auto *a : std::as_const(m_navigationActions)) {
            const bool enabled = availability.allows(a);
            if(a->isEnabled() == enabled)
                continue;
            a->setEnabled(enabled);
            changed = true;
            if(m_navigationRefreshRequested)
                break;
        }
    } while(m_navigationRefreshRequested);
    m_refreshingNavigation = false;
    if(changed) {
        m_projection->applyAvailability(m_inspectMode);
        emit navigationAvailabilityChanged();
    }
}

bool ActionManager::allowAction(const RegisteredAction *a) {
    if(a->m_navigation != NavigationRequirement::None && !navigationAvailability().allows(a))
        return false;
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

bool ActionManager::canBind(Scope scope, const QString &token, const QString &action) {
    return ActionTable::canAssign(scope, token, action) && validateAction(action) != ACTION_INVALID;
}

void ActionManager::applyKeymap(Keymap bindings) {
    for(Scope scope : kAllScopes) {
        auto &table = bindings[scope];
        const auto entries = std::exchange(table, {});
        for(auto it = entries.cbegin(); it != entries.cend(); ++it) {
            if(canBind(scope, it.key(), it.value()))
                table.insert(canonicalToken(it.key()), it.value());
        }
    }
    if(m_keymap == bindings)
        return;
    m_keymap = std::move(bindings);
    applyKeyboardProjection();
    emit keymapChanged();
}

void ActionManager::applyKeyboardProjection() {
    m_projection->rebuildGrid(m_gridSurface, ActionTable::local(m_keymap, Scope::Grid));
    m_projection->rebuildDocument(m_documentSurface, ActionTable::local(m_keymap, Scope::Document),
                                  m_keymap[Scope::Inspect]);
    m_projection->applyAvailability(m_inspectMode);
    refreshGlobalShortcuts();
}

// Qt sees two live shortcuts for one sequence as ambiguous. Withdraw only
// the inherited claims shadowed by the current view. Keep them withdrawn
// when focus moves from the canvas to its side panel (e.g. a remapped Del
// must not revert to trash while the crop editor owns the keyboard).
void ActionManager::refreshGlobalShortcuts() {
    const bool grid = gridHasFocus();
    auto globals = ActionTable::globalsFor(m_keymap, !m_documentActive || grid);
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
    for(const DefaultBinding &binding : ActionTable::defaults())
        m_defaults[binding.scope].insert(QString::fromLatin1(binding.token), QString::fromLatin1(binding.action));
}

//------------------------------------------------------------------------------
void ActionManager::addShortcut(const QString &keys, const QString &action) {
    insertShortcut(Scope::Global, keys, action);
}
//------------------------------------------------------------------------------
void ActionManager::removeShortcut(const QString &keys) {
    commit(Scope::Global, [&](QMap<QString, QString> &t) {
        t.remove(canonicalToken(keys));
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
void ActionManager::resetDefaults() {
    applyKeymap(m_defaults);
}

void ActionManager::setDocumentActive(bool active) {
    if(m_documentActive == active)
        return;
    m_documentActive = active;
    refreshGlobalShortcuts();
    refreshNavigationAvailability();
}
//------------------------------------------------------------------------------
void ActionManager::setInspectMode(bool inspect) {
    if(m_inspectMode == inspect)
        return;
    m_inspectMode = inspect;
    m_projection->applyAvailability(m_inspectMode);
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
        t.insert(canonicalToken(keys), action);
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
QMap<QString, QString> ActionManager::documentShortcutView() const {
    return ActionTable::effective(m_keymap, m_inspectMode ? Scope::Inspect : Scope::Document);
}

bool ActionManager::shortcutEnabled(const QString &name) const {
    const auto *a = action(name);
    return a ? a->isEnabled() : name.startsWith(QLatin1String("s:"));
}

QMap<QString, QString> ActionManager::availableDocumentShortcuts() const {
    auto bindings = documentShortcutView();
    bindings.removeIf([this](auto it) {
        return !shortcutEnabled(it.value());
    });
    return bindings;
}

QString ActionManager::actionForKeySequence(const QKeySequence &sequence) const {
    return actionForToken(sequence.toString(QKeySequence::PortableText));
}

QString ActionManager::actionForToken(const QString &token) const {
    const auto key = canonicalToken(token);
    if(gridHasFocus() && !isPointerToken(key))
        return ActionTable::effective(m_keymap, Scope::Grid).value(key);
    if(m_documentActive)
        return documentShortcutView().value(key);
    return ActionTable::globalsFor(m_keymap, true).value(key);
}

bool ActionManager::panelOwnsKey(const QKeyEvent *event) const {
    if(dialogKey(event) != DialogKey::Other)
        return true;
    const auto name = actionForKeySequence(QKeySequence(event->keyCombination()));
    const auto *a = m_actions.value(name);
    // Stopping playback leaves the panel's subject in place.
    if(a && a->m_navigation == NavigationRequirement::StartSlideshow && slideshowActive())
        return false;
    return isSubjectChangingAction(name);
}

const QString ActionManager::shortcutForAction(const QString &action) {
    return documentShortcutView().key(action);
}

bool ActionManager::invokeAction(const QString &actionName) {
    ActionType type = validateAction(actionName);
    if(type == ActionType::ACTION_NORMAL) {
        auto *a = m_actions.value(actionName);
        if(!a->isEnabled() || !allowAction(a))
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
