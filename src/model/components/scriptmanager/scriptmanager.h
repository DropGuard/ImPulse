#pragma once

#include <QObject>
#include <QMap>
#include "utils/script.h"

class ScriptManager : public QObject {
    Q_OBJECT
  public:
    static ScriptManager *getInstance();
    ~ScriptManager() override;
    void runScript(const QString &scriptName, const QString &filePath);
    bool scriptExists(const QString &scriptName);
    void readScripts();
    void applyScripts(const QMap<QString, Script> &commands);
    void removeScript(const QString &scriptName);
    const QMap<QString, Script> &allScripts();
    void addScript(const QString &scriptName, const Script &script);

  signals:
    void error(QString);

  private:
    explicit ScriptManager(QObject *parent = nullptr);
    QMap<QString, Script> m_scripts; // <name, script>
};

extern ScriptManager *scriptManager;
