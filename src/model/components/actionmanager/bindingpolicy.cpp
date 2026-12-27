module;
#include "keymap.h"
#include <QKeySequence>
#include <span>

module impulse.actions;
import impulse.input;

namespace ActionTable {
Keymap::Table local(const Keymap &map, Scope scope) {
    auto result = map[scope];
    for(const auto &binding : ActionTable::fixed()) {
        if(binding.scope == scope)
            result.insert(QString::fromLatin1(binding.token), QString::fromLatin1(binding.action));
    }
    return result;
}

Keymap::Table globalsFor(const Keymap &map, bool folder) {
    auto result = local(map, Scope::Global);
    if(folder) {
        result.removeIf([](auto it) {
            const auto *row = ActionTable::descFor(it.value());
            return row && row->requirement != ActionRequirement::Unrestricted;
        });
    }
    return result;
}

Keymap::Table effective(const Keymap &map, Scope scope) {
    auto result = globalsFor(map, scope == Scope::Grid);
    if(scope == Scope::Inspect)
        result.insert(local(map, Scope::Document));
    if(scope != Scope::Global)
        result.insert(local(map, scope));
    return result;
}

QList<ShortcutBinding> bindingsFor(const Keymap &map, const QString &action) {
    QList<ShortcutBinding> result;
    for(auto scope : kAllScopes) {
        const auto &table = map[scope];
        for(auto it = table.cbegin(); it != table.cend(); ++it) {
            if(it.value() == action)
                result.append({scope, it.key()});
        }
    }
    return result;
}

InspectKeys inspectKeys(QMap<QString, QString> bindings) {
    bindings.removeIf([](auto it) {
        return isPointerToken(it.key());
    });

    const bool arrows = bindings.value("Left") == "scrollLeft" && bindings.value("Right") == "scrollRight" &&
                        bindings.value("Up") == "scrollOrVolumeUp" && bindings.value("Down") == "scrollOrVolumeDown";
    // Keep Page Up/Down together and show at most one other pair.
    const bool pages = bindings.value("PgUp") == "prevImage" && bindings.value("PgDown") == "nextImage";
    if(pages) {
        bindings.remove("PgUp");
        bindings.remove("PgDown");
    }
    return {arrows,
            pages,
            bindings.key("scrollLeft"),
            bindings.key("scrollRight"),
            bindings.key("nextImage"),
            bindings.key("prevImage")};
}

bool isReserved(Scope scope, const QString &token) {
    if(token.isEmpty() || isPointerToken(token))
        return false;
    const auto seq = QKeySequence::fromString(token);
    for(int i = 0; i < seq.count(); ++i) {
        const auto key = normalizedKey(seq[i]);
        if(key.keyboardModifiers() & ~Qt::KeypadModifier)
            continue;
        const auto bare = QKeySequence(key.key()).toString(QKeySequence::PortableText);
        for(const auto &binding : fixed()) {
            if(bare == QLatin1String(binding.token) &&
               (scope == Scope::Global || binding.scope == Scope::Global || binding.scope == scope ||
                (scope == Scope::Inspect && binding.scope == Scope::Document)))
                return true;
        }
    }
    return false;
}

Scope preferredScope(const QString &action, const QString &token) {
    // Restore a shipped binding in its original place (e.g. Menu and RMB).
    for(const auto &binding : defaults()) {
        if(action == QLatin1String(binding.action) && token == QLatin1String(binding.token))
            return binding.scope;
    }
    if(const auto *row = descFor(action))
        return row->home;
    return Scope::Global; // external commands use the current image or folder selection
}

bool canAssign(Scope scope, const QString &token, const QString &action) {
    if(canonicalToken(token).isEmpty() || isReserved(scope, token))
        return false;
    if(scope == Scope::Grid && isPointerToken(token))
        return false; // the grid owns its mouse, wheel and drag interactions
    if(const auto *row = descFor(action))
        return row->bindableIn(scope);
    return action.startsWith(QLatin1String("s:")) && action.size() > 2;
}

} // namespace ActionTable

QString scopeTag(Scope scope) {
    switch(scope) {
    case Scope::Global: return QStringLiteral("all");
    case Scope::Document: return QStringLiteral("document");
    case Scope::Grid: return QStringLiteral("grid");
    case Scope::Inspect: return QStringLiteral("inspect");
    }
    return QString();
}

bool isSubjectChangingAction(const QString &actionName) {
    const auto *row = ActionTable::descFor(actionName);
    return row && row->subjectChanging;
}
