#include "settings.h"

import impulse.preferences;

void Settings::readShortcuts(QMap<QString, QString> &shortcuts, const QString &key,
                             const std::function<bool(const QString &, const QString &)> &accept) {
    const auto entries =
        uiThreadOnly(m_settingsConf, __func__)->value(QStringLiteral("Controls/") + key).toStringList();
    PreferenceCodec::applyShortcuts(shortcuts, entries, accept);
}

void Settings::saveShortcuts(const QMap<QString, QString> &shortcuts, const QString &key,
                             const QMap<QString, QString> &defaults) {
    const auto out = PreferenceCodec::shortcutDelta(shortcuts, defaults);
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
        Script scr = PreferenceCodec::scriptFromStoredValue(uiThreadOnly(m_settingsConf, __func__)->value("value"));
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
        uiThreadOnly(m_settingsConf, __func__)->setValue("value", PreferenceCodec::scriptToJson(i.value()));
        counter++;
    }
    uiThreadOnly(m_settingsConf, __func__)->endArray();
    uiThreadOnly(m_settingsConf, __func__)->endGroup();
}
