// The serialization half of Settings: the shortcut codec shared by every
// scope's table, and the JSON script store. The
// rest of the class is the typed accessor facade over settings_table.h; the
// QSettings gate and the write-if-changed discipline are the private statics
// declared in settings.h, one spelling shared by both halves.

#include "settings.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

namespace {
// Qt6 removed the QDataStream channel that let custom types ride in QSettings
// as @Variant(...): writes land as empty shells with a "QVariant::save"
// warning, reads land with "unable to load type". Scripts persist as a JSON
// string in the same value slot instead.
QString scriptToJson(const Script &s) {
    QJsonObject obj;
    obj.insert(QStringLiteral("command"), s.command);
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

Script scriptFromStoredValue(const QVariant &value) {
    Script s;
    if(value.typeId() != QMetaType::QString)
        return s;
    const QString raw = value.toString().trimmed();
    if(!raw.startsWith('{'))
        return s;
    QJsonParseError err;
    const QJsonObject obj = QJsonDocument::fromJson(raw.toUtf8(), &err).object();
    if(err.error != QJsonParseError::NoError)
        return s;
    s.command = obj.value(QStringLiteral("command")).toString();
    return s;
}

// Earlier ImPulse builds stored full scope tables. Carry renamed actions
// across both live bindings and the old action-wide removal records.
QString currentAction(const QString &action) {
    if(action == QLatin1String("folderView"))
        return QStringLiteral("toggleFolderView");
    if(action == QLatin1String("toggleFitMode"))
        return QStringLiteral("playPauseOrFit");
    if(action == QLatin1String("scrollUp"))
        return QStringLiteral("scrollOrVolumeUp");
    if(action == QLatin1String("scrollDown"))
        return QStringLiteral("scrollOrVolumeDown");
    if(action == QLatin1String("discardEdits"))
        return QStringLiteral("undoEdit");
    return action;
}
} // namespace

// Overlay only explicit edits on the scope's current defaults.
void Settings::readShortcuts(QMap<QString, QString> &shortcuts, const QString &key,
                             const std::function<bool(const QString &, const QString &)> &accept) {
    const auto entries =
        uiThreadOnly(m_settingsConf, __func__)->value(QStringLiteral("Controls/") + key).toStringList();
    // Apply legacy removals to defaults first, preserving any custom binding
    // that now shares a name with a renamed action.
    for(const QString &entry : entries) {
        if(entry.startsWith(QLatin1Char('-')) && !entry.contains(QLatin1Char('='))) {
            const auto removed = currentAction(entry.mid(1));
            shortcuts.removeIf([&removed](auto it) {
                return it.value() == removed;
            });
        }
    }
    for(const QString &entry : entries) {
        const auto split = entry.lastIndexOf(QLatin1Char('='));
        if(split <= 0 || split == entry.size() - 1)
            continue;
        const QString action = currentAction(entry.left(split));
        QString token = entry.mid(split + 1);
        if(token.endsWith(QLatin1String("eq")))
            token = token.chopped(2) + QLatin1Char('=');
        if(action.startsWith(QLatin1Char('-'))) {
            if(shortcuts.value(token) == action.mid(1))
                shortcuts.remove(token);
        } else if(!accept || accept(token, action)) {
            shortcuts.insert(token, action);
        }
    }
}

void Settings::saveShortcuts(const QMap<QString, QString> &shortcuts, const QString &key,
                             const QMap<QString, QString> &defaults) {
    QMap<QString, QString> entries;
    for(auto it = shortcuts.cbegin(); it != shortcuts.cend(); ++it) {
        if(defaults.value(it.key()) != it.value())
            entries.insert(it.key(), it.value());
    }
    // A reassigned key already overrides its default. For a missing key,
    // record both action and token so a future unrelated default survives.
    for(auto it = defaults.cbegin(); it != defaults.cend(); ++it) {
        if(!shortcuts.contains(it.key()))
            entries.insert(it.key(), QLatin1Char('-') + it.value());
    }
    QMapIterator<QString, QString> i(entries);
    QStringList out;
    while(i.hasNext()) {
        i.next();
        if(i.key().endsWith("="))
            out << i.value() + "=" + i.key().chopped(1) + "eq";
        else
            out << i.value() + "=" + i.key();
    }
    writeIfChanged(uiThreadOnly(m_settingsConf, __func__), QStringLiteral("Controls/") + key, out);
}
//------------------------------------------------------------------------------
void Settings::readScripts(QMap<QString, Script> &scripts) {
    scripts.clear();
    uiThreadOnly(m_settingsConf, __func__)->beginGroup("Scripts");

    int size = uiThreadOnly(m_settingsConf, __func__)->beginReadArray("script");
    for(int i = 0; i < size; i++) {
        uiThreadOnly(m_settingsConf, __func__)->setArrayIndex(i);
        QString name = uiThreadOnly(m_settingsConf, __func__)->value("name").toString();
        Script scr = scriptFromStoredValue(uiThreadOnly(m_settingsConf, __func__)->value("value"));
        if(!name.isEmpty() && !scr.command.isEmpty())
            scripts.insert(name, scr);
    }
    uiThreadOnly(m_settingsConf, __func__)->endArray();

    uiThreadOnly(m_settingsConf, __func__)->endGroup();
}

void Settings::saveScripts(const QMap<QString, Script> &scripts) {
    uiThreadOnly(m_settingsConf, __func__)->beginGroup("Scripts");
    uiThreadOnly(m_settingsConf, __func__)->beginWriteArray("script");
    QMapIterator<QString, Script> i(scripts);
    int counter = 0;
    while(i.hasNext()) {
        i.next();
        uiThreadOnly(m_settingsConf, __func__)->setArrayIndex(counter);
        uiThreadOnly(m_settingsConf, __func__)->setValue("name", i.key());
        uiThreadOnly(m_settingsConf, __func__)->setValue("value", scriptToJson(i.value()));
        counter++;
    }
    uiThreadOnly(m_settingsConf, __func__)->endArray();
    uiThreadOnly(m_settingsConf, __func__)->endGroup();
}
