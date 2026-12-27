#include "scriptmanager.h"

#include "settings.h"
#include <QProcess>

import impulse.commands;

ScriptManager *scriptManager = nullptr;

ScriptManager::ScriptManager(QObject *parent) : QObject(parent) {
}

ScriptManager::~ScriptManager() = default;
// Scripts are persisted by the settings dialog (see settingsdialog.cpp), not
// by destruction.

ScriptManager *ScriptManager::getInstance() {
    if(!scriptManager) {
        scriptManager = new ScriptManager();
        scriptManager->readScripts();
    }
    return scriptManager;
}

// Scripts start detached; file changes reach the view through the engine's
// watcher without waiting for the process to exit.
void ScriptManager::runScript(const QString &scriptName, const QString &filePath) {
    auto arguments = Commands::splitCommandLine(m_scripts.value(scriptName).command);
    if(arguments.isEmpty())
        return;
    Commands::processArguments(arguments, filePath);
    const QString program = arguments.takeFirst();
    if(!QProcess::startDetached(program, arguments)) {
        const auto message = tr("Could not start %1. Check the command in Controls.").arg(program);
        emit error(message);
        qWarning() << message;
    }
}

bool ScriptManager::scriptExists(const QString &scriptName) {
    return m_scripts.contains(scriptName);
}

void ScriptManager::readScripts() {
    settings->readScripts(m_scripts);
}

void ScriptManager::applyScripts(const QMap<QString, Script> &commands) {
    m_scripts = commands;
    settings->saveScripts(m_scripts);
}

// replaces if it already exists
void ScriptManager::addScript(const QString &scriptName, const Script &script) {
    m_scripts.insert(scriptName, script);
}

void ScriptManager::removeScript(const QString &scriptName) {
    m_scripts.remove(scriptName);
}

const QMap<QString, Script> &ScriptManager::allScripts() {
    return m_scripts;
}
