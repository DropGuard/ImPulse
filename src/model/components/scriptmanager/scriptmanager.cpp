#include "scriptmanager.h"

#include <utility>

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
    if(m_scripts.contains(scriptName)) {
        Script script = m_scripts.value(scriptName);
        if(script.command.isEmpty())
            return;

        auto arguments = splitCommandLine(script.command);
        processArguments(arguments, filePath);
        QString program = arguments.takeAt(0);

        if(!QProcess::startDetached(program, arguments)) {
            QFileInfo fi(program);
            QString errorString;
            if(fi.isFile() && !fi.isExecutable())
                errorString = "Error: " + program + " is not an executable.";
            else
                errorString =
                    "Error: unable to run application/script: " + program + ". See README for working examples.";
            emit error(errorString);
            qWarning() << errorString;
        }
    } else {
        qDebug() << "[ScriptManager] File " << scriptName << " does not exist.";
    }
}

// TODO: what if filename contains one of the tags?
void ScriptManager::processArguments(QStringList &cmd, const QString &filePath) {
    for(auto &i : cmd) {
        if(i.contains("%file%"))
            i.replace("%file%", filePath);
#ifdef _WIN32
        // force "\" as a directory separator
        i.replace("/", "\\");
        i.replace("\\\\", "\\");
#endif
    }
}

// Splits on unquoted whitespace; double quotes group text. Empty quoted
// arguments are not emitted.
QStringList ScriptManager::splitCommandLine(const QString &cmdLine) {
    QStringList list;
    QString arg;
    bool quoted = false;
    bool started = false;
    const auto flush = [&] {
        if(started) {
            list << arg;
            arg.clear();
            started = false;
        }
    };
    for(const QChar c : cmdLine) {
        if(quoted) {
            if(c == '"')
                quoted = false;
            else {
                arg += c;
                started = true;
            }
        } else if(c == '"') {
            quoted = true;
        } else if(c.isSpace()) {
            flush();
        } else {
            arg += c;
            started = true;
        }
    }
    flush();
    return list;
}

bool ScriptManager::scriptExists(const QString &scriptName) {
    return m_scripts.contains(scriptName);
}

void ScriptManager::readScripts() {
    settings->readScripts(m_scripts);
}

void ScriptManager::saveScripts() {
    settings->saveScripts(m_scripts);
}

// replaces if it already exists
void ScriptManager::addScript(const QString &scriptName, const Script &script) {
    if(m_scripts.contains(scriptName)) {
        qDebug() << "[ScriptManager] Replacing script" << scriptName;
        m_scripts.remove(scriptName);
    }
    m_scripts.insert(scriptName, script);
}

void ScriptManager::removeScript(const QString &scriptName) {
    m_scripts.remove(scriptName);
}

const QMap<QString, Script> &ScriptManager::allScripts() {
    return scriptManager->m_scripts;
}

QList<QString> ScriptManager::scriptNames() {
    return scriptManager->m_scripts.keys();
}

Script ScriptManager::getScript(const QString &scriptName) {
    return m_scripts.value(scriptName);
}
