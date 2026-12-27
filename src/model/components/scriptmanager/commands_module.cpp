module;
#include <QtContainerFwd>

export module impulse.commands;

export {
    namespace Commands {
    QStringList splitCommandLine(const QString &cmdLine);
    void processArguments(QStringList &cmd, const QString &filePath);
    QPair<QString, QStringList> wallpaperCommand(const QString &session, const QString &path);
    }
}
