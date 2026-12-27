module;
#include "actiontypes.h"
#include <QtContainerFwd>
#include <span>

export module impulse.actions;

export {
    // The QObject declarations and module consumers use the same enum types.
    using ::ActionRequirement;
    using ::NavigationRequirement;
    using ::Scope;

    // Categories organize Controls. The preferred scope places new bindings,
    // while availability says whether a command can also act on a folder selection.
    struct ActionDesc {
        const char *name = nullptr;     // the registry name: stable, never translated
        const char *display = nullptr;  // what the UI shows (translated at use)
        const char *category = nullptr; // grouping for the shortcut chooser
        Scope home = Scope::Document;   // preferred scope for a new binding
        enum class Policy : unsigned char {
            User,    // the editor may rebind it freely
            System,  // destructive / the way out: visible, rebind needs a confirm
            Reserved // internal action, invoked by the UI and fixed keys only
        } policy = Policy::User;
        bool subjectChanging = false; // a walk here swaps the file under a surface
        ActionRequirement requirement = ActionRequirement::Unrestricted;
        NavigationRequirement navigation = NavigationRequirement::None;

        // Grid commands act on the folder selection, even when a document is open.
        constexpr bool bindableIn(Scope scope) const {
            if(policy == Policy::Reserved || (home == Scope::Grid && scope != Scope::Grid))
                return false;
            return scope != Scope::Grid || requirement == ActionRequirement::Unrestricted;
        }
    };

    struct DefaultBinding {
        const char *action = nullptr;
        Scope scope = Scope::Global;
        const char *token = nullptr;
    };

    namespace ActionTable {
    QMap<QString, QString> local(const Keymap &map, Scope scope);
    QMap<QString, QString> globalsFor(const Keymap &map, bool folder);
    QMap<QString, QString> effective(const Keymap &map, Scope scope);
    QList<ShortcutBinding> bindingsFor(const Keymap &map, const QString &action);
    InspectKeys inspectKeys(QMap<QString, QString> bindings);
    std::span<const ActionDesc> actions();
    std::span<const DefaultBinding> defaults();
    std::span<const DefaultBinding> fixed();
    const ActionDesc *descFor(const QString &name);
    bool isReserved(Scope scope, const QString &token);
    bool canAssign(Scope scope, const QString &token, const QString &action);
    Scope preferredScope(const QString &action, const QString &token);
    }

    QString scopeTag(Scope scope);
    // Panels claim commands that would change the file underneath them.
    bool isSubjectChangingAction(const QString &actionName);
}
