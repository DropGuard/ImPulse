module;
#include <QtContainerFwd>
#include "titlefwd.h"
export module impulse.titles;

export {
    TitleSegments titleSegments(const CurrentInfo &info);
    QString titleStateSuffix(bool slideshow, bool shuffle, bool zoomLock, bool viewLock);
    QString assembleWindowTitle(bool folderView, const CurrentInfo &info, bool zoomLock, bool viewLock,
                                bool extendedInfo, bool appendStates, const QString &appName,
                                const QString &folderViewTitle);
}
