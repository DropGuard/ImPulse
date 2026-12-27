module;
#include "selectioncontext.h"
#include "appstate.h"
#include "components/directorypresenter.h"
#include <QDir>
#include <QFileInfo>
#include <QUrl>

module impulse.selection;

QString Selection::path(const SelectionContext &context) {
    if(!context.folder)
        return "";
    if(context.state.viewMode.value() == MODE_FOLDERVIEW)
        return context.folder->currentPath();
    return context.state.currentFilePath;
}

QString Selection::entryPath(const SelectionContext &context, const DirectoryManager &listing) {
    if(context.state.viewMode.value() != MODE_FOLDERVIEW && listing.isEmpty())
        return {};
    return path(context);
}

QList<QString> Selection::paths(const SelectionContext &context) {
    if(!context.folder)
        return {};
    if(context.state.viewMode.value() == MODE_FOLDERVIEW)
        return context.folder->selectedPaths();
    return {context.state.currentFilePath};
}

QList<QString> Selection::pasteSources(const QList<QUrl> &urls, const QString &destination) {
    QList<QString> paths;
    const auto directory = QDir(destination).absolutePath();
    for(const auto &url : urls) {
        const auto path = url.toLocalFile();
        if(!path.isEmpty() && QFileInfo(path).absolutePath() != directory)
            paths.append(path);
    }
    return paths;
}
