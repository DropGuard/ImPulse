#include "scriptmanager.h"

#include <utility>

ScriptManager *scriptManager = nullptr;

ScriptManager::ScriptManager(QObject *parent) : QObject(parent) {
}

ScriptManager::~ScriptManager() = default;
// The body used to call saveScripts() and then delete the global it is
// stored in. Saving is the settings dialog's job (see settingsdialog.cpp);
// the self-delete was unreachable recursion waiting to be triggered.

ScriptManager *ScriptManager::getInstance() {
    if(!scriptManager) {
        scriptManager = new ScriptManager();
        scriptManager->readScripts();
    }
    return scriptManager;
}

// A script is started and left to run: nothing here waits for it. The "Wait
// to finish" option used to hold the UI thread in waitForFinished for up to
// 10 s and then did nothing with the result; a file the script changes reaches
// the view through the engine's watcher, which needs no wait.
void ScriptManager::runScript(const QString &scriptName, std::shared_ptr<Image> img) {
    if(m_scripts.contains(scriptName)) {
        Script script = m_scripts.value(scriptName);
        if(script.command.isEmpty())
            return;

        auto arguments = splitCommandLine(script.command);
        processArguments(arguments, std::move(img));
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
void ScriptManager::processArguments(QStringList &cmd, const std::shared_ptr<Image> &img) {
    for(auto &i : cmd) {
        if(i.contains("%file%"))
            i.replace("%file%", img.get()->filePath());
#ifdef _WIN32
        // force "\" as a directory separator
        i.replace("/", "\\");
        i.replace("\\\\", "\\");
#endif
    }
}

// thanks stackoverflow
QStringList ScriptManager::splitCommandLine(const QString &cmdLine) {
    QStringList list;
    QString arg;
    bool escape = false;
    enum {
        Idle,
        Arg,
        QuotedArg
    } state = Idle;
    foreach(QChar const c, cmdLine) {
        //if(!escape && c == '\\') {
        //    escape = true;
        //    continue;
        //}
        switch(state) {
        case Idle:
            if(!escape && c == '"')
                state = QuotedArg;
            else if(escape || !c.isSpace()) {
                arg += c;
                state = Arg;
            }
            break;
        case Arg:
            if(!escape && c == '"')
                state = QuotedArg;
            else if(escape || !c.isSpace())
                arg += c;
            else {
                list << arg;
                arg.clear();
                state = Idle;
            }
            break;
        case QuotedArg:
            if(!escape && c == '"')
                state = arg.isEmpty() ? Idle : Arg;
            else
                arg += c;
            break;
        }
        escape = false;
    }
    if(!arg.isEmpty())
        list << arg;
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
