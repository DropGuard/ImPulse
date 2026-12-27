module;
#include "selectioncontext.h"
#include "qtvaluefwd.h"
#include <QtContainerFwd>

export module impulse.selection;

export {
    namespace Selection {
    // The current selected row in folder view, or the file on screen.
    QString path(const SelectionContext &context);
    // Folder commands can act on a selected directory even with no images.
    QString entryPath(const SelectionContext &context, const DirectoryManager &listing);
    // All selected paths in listing order.
    QList<QString> paths(const SelectionContext &context);
    // The local files from the clipboard that can be placed in destination.
    QList<QString> pasteSources(const QList<QUrl> &urls, const QString &destination);
    }
}
