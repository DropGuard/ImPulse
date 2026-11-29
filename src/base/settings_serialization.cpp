// The serialization half of Settings: the shortcut codec shared by every
// scope's table, and the scripts store with its pre-@Variant migration. The
// rest of the class is the typed accessor facade over settings_table.h; the
// QSettings gate and the write-if-changed discipline are the private statics
// declared in settings.h, one spelling shared by both halves.

#include "settings.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSet>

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
} // namespace

// the shortcut codec is shared by every scope's table: one "action=key"
// list format per named value under Controls/, the trailing-= escape (a
// shortcut can literally be "=") folded into "eq". `key` selects the
// value: "shortcuts" is the global table, "gridShortcuts" the folder
// grid's, and the same escape rules apply to each.
void Settings::readShortcuts(QMap<QString, QString> &shortcuts, const QString &key) {
    uiThreadOnly(m_settingsConf, __func__)->beginGroup("Controls");
    QStringList in, pair;
    in = uiThreadOnly(m_settingsConf, __func__)->value(key).toStringList();
    QStringList unbound;
    for(int i = 0; i < in.count(); i++) {
        pair = in[i].split("=");
        // a tombstone is "-action": the user removed the binding a default
        // gave this action, and the codec carries the removal. Read AFTER
        // the inserts below (the list is one pass, and a `-x` may sit before
        // the default it was meant to kill), which is why the tokens are
        // collected here and applied at the end. A live entry's left side is
        // an action name — a script is "s:<name>" — so a leading '-' cannot
        // be one.
        if(pair[0].startsWith(QLatin1Char('-')))
            unbound << pair[0].mid(1);
        else if(!pair[0].isEmpty() && !pair[1].isEmpty()) {
            if(pair[1].endsWith("eq"))
                pair[1] = pair[1].chopped(2) + "=";
            shortcuts.insert(pair[1], pair[0]);
        }
    }
    uiThreadOnly(m_settingsConf, __func__)->endGroup();
    for(const QString &action : std::as_const(unbound))
        for(auto i = shortcuts.begin(); i != shortcuts.end();) {
            if(i.value() == action)
                i = shortcuts.erase(i);
            else
                ++i;
        }
}

void Settings::saveShortcutsWithTombstones(const QMap<QString, QString> &shortcuts,
                                           const QMap<QString, QString> &defaults, const QString &key) {
    saveShortcuts(shortcuts, key);
    uiThreadOnly(m_settingsConf, __func__)->beginGroup("Controls");
    QStringList out = uiThreadOnly(m_settingsConf, __func__)->value(key).toStringList();
    // every default whose action the table no longer holds gets a tombstone.
    // Scoped per action, not per token: the editor deletes a ROW, and an
    // action may hold several keys, so "this action is unbound" is the fact
    // that survives. An action still bound elsewhere keeps its live rows and
    // needs no marker.
    QSet<QString> live;
    for(auto it = shortcuts.constBegin(); it != shortcuts.constEnd(); ++it)
        live.insert(it.value());
    QSet<QString> marked;
    for(auto it = defaults.constBegin(); it != defaults.constEnd(); ++it) {
        if(live.contains(it.value()) || marked.contains(it.value()))
            continue;
        marked.insert(it.value());
        out << QLatin1String("-") + it.value();
    }
    writeIfChanged(uiThreadOnly(m_settingsConf, __func__), key, out);
    uiThreadOnly(m_settingsConf, __func__)->endGroup();
}

void Settings::saveShortcuts(const QMap<QString, QString> &shortcuts, const QString &key) {
    uiThreadOnly(m_settingsConf, __func__)->beginGroup("Controls");
    QMapIterator<QString, QString> i(shortcuts);
    QStringList out;
    while(i.hasNext()) {
        i.next();
        if(i.key().endsWith("="))
            out << i.value() + "=" + i.key().chopped(1) + "eq";
        else
            out << i.value() + "=" + i.key();
    }
    writeIfChanged(uiThreadOnly(m_settingsConf, __func__), key, out);
    uiThreadOnly(m_settingsConf, __func__)->endGroup();
}
//------------------------------------------------------------------------------
void Settings::readScripts(QMap<QString, Script> &scripts) {
    scripts.clear();
    uiThreadOnly(m_settingsConf, __func__)->beginGroup("Scripts");

    // pre-@Variant generation layout: <n>/name and <n>/command sit directly
    // under the group; collect them so the array pass can fall back to real
    // data when the value slot holds a Qt6-dead shell
    QMap<int, Script> legacy;
    const QStringList groupKeys = uiThreadOnly(m_settingsConf, __func__)->allKeys();
    for(const QString &k : groupKeys) {
        const QStringList parts = k.split('/');
        if(parts.size() != 2 || parts.at(1) != QStringLiteral("command"))
            continue;
        bool isIndex = false;
        const int idx = parts.at(0).toInt(&isIndex);
        if(!isIndex)
            continue;
        Script s;
        s.command = uiThreadOnly(m_settingsConf, __func__)->value(k).toString();
        legacy.insert(idx, s);
    }

    int size = uiThreadOnly(m_settingsConf, __func__)->beginReadArray("script");
    for(int i = 0; i < size; i++) {
        uiThreadOnly(m_settingsConf, __func__)->setArrayIndex(i);
        QString name = uiThreadOnly(m_settingsConf, __func__)->value("name").toString();
        Script scr = scriptFromStoredValue(uiThreadOnly(m_settingsConf, __func__)->value("value"));
        if(scr.command.isEmpty() && legacy.contains(i + 1))
            scr = legacy.value(i + 1);
        if(!name.isEmpty())
            scripts.insert(name, scr);
    }
    uiThreadOnly(m_settingsConf, __func__)->endArray();

    // legacy-only configs: group keys without any array at all
    if(size == 0) {
        for(auto it = legacy.constBegin(); it != legacy.constEnd(); ++it) {
            const QString name =
                uiThreadOnly(m_settingsConf, __func__)->value(QString::number(it.key()) + "/name").toString();
            if(!name.isEmpty())
                scripts.insert(name, it.value());
        }
    }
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
