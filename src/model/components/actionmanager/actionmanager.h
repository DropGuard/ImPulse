#pragma once

#include <QObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QMap>
#include <QSet>
#include <QDebug>
#include <QStringList>
#include <QAction>
#include <QPointer>
#include <array>
#include <functional>
#include <memory>
#include "shortcutbuilder.h"
#include "components/scriptmanager/scriptmanager.h"
#include "settings.h"

class QWidget;
class ShortcutProjection;

enum ActionType {
    ACTION_INVALID,
    ACTION_NORMAL,
    ACTION_SCRIPT
};

// Panels claim their own keys and commands that would change the file
// underneath them before Qt's shortcut map dispatches the event.
bool isSubjectChangingAction(const QString &actionName);

// Document and Grid inherit Global. Inspect overrides Document while zoomed.
enum class Scope {
    Global,
    Document,
    Grid,
    Inspect
};
constexpr Scope kAllScopes[] = {Scope::Global, Scope::Document, Scope::Grid, Scope::Inspect};
struct ShortcutBinding {
    Scope scope = Scope::Document;
    QString token;
};

// A dialog edits a copy, including reset and conflict resolution. Only Apply
// publishes all scopes together to the live keyboard projection.
class Keymap {
  public:
    using Table = QMap<QString, QString>; // token -> action
    Table &operator[](Scope scope) {
        return m_tables[static_cast<size_t>(scope)];
    }
    const Table &operator[](Scope scope) const {
        return m_tables[static_cast<size_t>(scope)];
    }
    static QString canonicalToken(const QString &token);
    static bool isReserved(Scope scope, const QString &token);
    static bool canAssign(Scope scope, const QString &token, const QString &action);
    static Scope preferredScope(const QString &action, const QString &token);
    QList<ShortcutBinding> bindingsFor(const QString &action) const;
    Table local(Scope scope) const;
    Table globalsFor(bool folder) const;
    Table effective(Scope scope) const;
    bool operator==(const Keymap &) const = default;

  private:
    std::array<Table, std::size(kAllScopes)> m_tables;
};

QString scopeTag(Scope scope);

enum class ActionRequirement {
    Unrestricted,
    ImageView,
    DocumentEdit
};

class RegisteredAction final : public QAction {
    Q_OBJECT
  public:
    RegisteredAction(ActionRequirement requirement, QObject *parent) : QAction(parent), m_requirement(requirement) {
    }

  private:
    friend class ActionManager;
    const ActionRequirement m_requirement;
    // Only ActionManager can relay a trigger after checking its requirement.
    Q_SIGNAL void invoked(bool checked);
};

class ActionManager : public QObject {
    Q_OBJECT
  public:
    static ActionManager *getInstance();
    ~ActionManager() override;
    bool processEvent(QInputEvent *);
    // The one token->QKeySequence expansion, shared by the projection, the
    // veto predicates and every surface that reads sequences from tokens.
    // "Enter" claims both Returns (Qt reads the main-row Enter as Return and
    // keeps Enter for the keypad); a token that is not a Qt name expands to
    // nothing — the vocabulary sweep keeps that branch empty.
    static QList<QKeySequence> sequencesForToken(const QString &token);
    bool invokeActionForShortcut(const QString &shortcut);
    // In original size or free zoom, inspect keys override document keys.
    void setInspectMode(bool inspect);
    // The document view is on screen. The same switch decides whether that
    // table's QShortcuts are live AND whether the resolver sees them — one
    // condition, so the two cannot disagree. (The surface's own visibility is
    // not the authority: a headless Core has a document view and no window.)
    void setDocumentActive(bool active);
    void addShortcut(const QString &keys, const QString &action);
    void resetDefaults();
    const Keymap &keymap() const {
        return m_keymap;
    }
    const Keymap &defaultKeymap() const {
        return m_defaults;
    }
    void applyKeymap(Keymap bindings);
    void reloadShortcuts();
    // A focused panel keeps its answer keys and any action that would
    // change the file underneath it. Other shortcuts still reach Qt.
    bool panelOwnsKey(const QKeyEvent *event) const;
    // which action (if any) the sequence claims across the live tables —
    // grid, then the document view's (inspect variant folded in), then global
    QString actionForKeySequence(const QKeySequence &seq) const;
    QMap<QString, QString> documentShortcutView() const;
    // Keyboard tokens use the sequence resolver. Pointer gestures bypass
    // keyboard focus and fall back to the global table.
    QString actionForToken(const QString &token) const;
    const QString shortcutForAction(const QString &action);
    QStringList actionList();
    const QMap<QString, QString> &allShortcuts();
    void removeShortcut(const QString &keys);
    void removeAllShortcuts();
    void removeAllShortcuts(const QString &actionName);
    QString keyForNativeScancode(quint32 scanCode);
    const QMap<QString, QString> &tableForPublic(Scope scope) const;
    void insertShortcut(Scope scope, const QString &keys, const QString &action);
    void removeAllShortcuts(Scope scope);
    void removeAllShortcuts(Scope scope, const QString &actionName);
    void saveScope(Scope scope); // persists one table, tombstones included
    // ---- the registry ----------------------------------------------------
    //
    // Every action is a QAction owned by this object's parent tree: the
    // standard Qt shape for what the hand-declared signal block used to be.
    // The registry's actions are stateless trigger tokens — trigger() fires
    // a checked invocation into whatever Core connected. That is the whole
    // contract. QAction's stateful face (checkable, checked, enabled) is
    // deliberately unused: state lives with its owners (WindowShell,
    // ViewerWidget, NavigationController), and mirroring it here is how
    // state-sync hell starts — two truths, written into each other. If a UI
    // element ever needs to reflect state, the QAction becomes that state's
    // single source of truth, one owner, one direction, never two.
    //
    // name -> token. nullptr for an unknown name; dispatch only consults
    // this after validateAction, so the production paths never dereference
    // a miss. The tokens are also why every process that constructs this
    // singleton needs a live QApplication, not a bare QCoreApplication:
    // Qt's QAction constructor resolves its private-class factory through
    // QGuiApplicationPrivate::self, which a QCoreApplication leaves null —
    // the first registration would segfault there.
    QAction *action(const QString &name) const;
    // The predicate is a pure pull from the owning controller. Without a live
    // context, document edits fail closed; shortcut focus is not permission.
    void setDocumentEditGuard(QObject *context, std::function<bool()> allowed);
    // Registration lives in actionmanager.cpp (initActions), connection in
    // core.cpp — two files that must agree, and a name that reaches here
    // without a registration is a typo the compiler cannot see. The qFatal
    // is the census-in-ctor precedent, Release surviving: every windowed
    // suite's Core construction exercises every one of these connects.
    template <typename Receiver, typename Func>
    void connectAction(const QString &name, const Receiver *receiver, Func slot) {
        auto *a = m_actions.value(name, nullptr);
        if(!a)
            qFatal("connectAction: '%s' is not a registered action", qPrintable(name));
        if(!QObject::connect(a, &RegisteredAction::invoked, receiver, slot))
            qFatal("connectAction: '%s' could not be connected", qPrintable(name));
        m_connected.insert(name);
    }
    // Whether connectAction has wired this action. The registry's census asks
    // it of every row (core_nav_tests, everyRegisteredActionIsConnectedByCore):
    // a registered action nobody connected is bindable and does nothing.
    bool isConnected(const QString &name) const {
        return m_connected.contains(name);
    }
    void attachWindowSurface(QWidget *surface);   // the actions become live on this window
    void attachGridSurface(QWidget *surface);     // the grid scope's QShortcuts (null detaches)
    void attachDocumentSurface(QWidget *surface); // the document view's QShortcuts (null detaches)
  public slots:
    bool invokeAction(const QString &actionName);

  private:
    explicit ActionManager(QObject *parent = nullptr);

    using TableMutator = std::function<void(Keymap::Table &)>;
    void commit(Scope scope, const TableMutator &mutate);
    static void eraseAction(Keymap::Table &table, const QString &actionName);

    // the registry's single registration point: one parented QAction per
    // name, every one of them a row of actions_table.h.
    QAction *addAction(const QString &name, ActionRequirement requirement);
    void initActions();
    bool allowAction(const RegisteredAction *action);
    QMap<QString, RegisteredAction *> m_actions; // <name, trigger token>
    QSet<QString> m_connected;                   // the names connectAction has wired
    QPointer<QObject> m_documentEditContext;
    std::function<bool()> m_documentEditAllowed;

    // the keyboard projection's state and its one apply-everything entry
    // point, called from every table mutation
    QWidget *m_windowSurface = nullptr;   // where the QActions are registered
    QWidget *m_gridSurface = nullptr;     // where the grid scope's QShortcuts live
    QWidget *m_documentSurface = nullptr; // where the document view's QShortcuts live
    // The projected QShortcuts and the inspect hand-over live in the helper;
    // this object keeps the surfaces whose lifetime hooks drive rebuilds.
    std::unique_ptr<ShortcutProjection> m_projection;
    bool gridHasFocus() const;
    void applyKeyboardProjection();
    void refreshGlobalShortcuts();

    Keymap m_defaults, m_keymap;
    bool m_inspectMode = false;
    // true from construction: the app starts in the document view (State's own
    // default), and a headless Core may never see a mode change at all
    bool m_documentActive = true;
    void initDefaults();
    bool canBind(Scope scope, const QString &token, const QString &action);
    ActionType validateAction(const QString &actionName);

  signals:
    // the one carrier the registry keeps: script actions are dynamic (any
    // "s:<name>" a user can bind), so there is no QAction to trigger for
    // them — invokeAction strips the prefix and fires this instead. R12
    // documents it as the expected connected-but-unregistered exception.
    void runScript(const QString &);
    void documentEditRefused();
};

extern ActionManager *actionManager;
