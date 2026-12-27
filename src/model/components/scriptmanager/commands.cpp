module;
#include <QDir>
#include <QProcess>

module impulse.commands;

namespace Commands {
void processArguments(QStringList &cmd, const QString &filePath) {
    const auto path = QDir::toNativeSeparators(filePath);
    for(auto &arg : cmd)
        arg.replace(QStringLiteral("%file%"), path);
}

QStringList splitCommandLine(const QString &cmdLine) {
    return QProcess::splitCommand(cmdLine);
}

// Pure dispatch: session -> program + arguments. An empty program means the
// session is unsupported. Arguments pass verbatim — QProcess takes them
// without a shell, so filenames with spaces or quotes survive intact.
QPair<QString, QStringList> wallpaperCommand(const QString &session, const QString &path) {
    if(session.contains("plasma"))
        return {"plasma-apply-wallpaperimage", {path}};
    if(session.contains("gnome"))
        return {"gsettings", {"set", "org.gnome.desktop.background", "picture-uri", path}};
    return {};
}
} // namespace Commands
