module;
#include "titles.h"
#include "appstate.h"
#include <QLocale>

module impulse.titles;

TitleSegments titleSegments(const CurrentInfo &info) {
    QString pos;
    if(info.fileCount)
        pos = "[ " + QString::number(info.index + 1) + "/" + QString::number(info.fileCount) + " ]";
    QString res;
    if(info.imageSize.width())
        res = QString::number(info.imageSize.width()) + " x " + QString::number(info.imageSize.height());
    QString size;
    if(info.fileSize)
        size = QLocale().formattedDataSize(info.fileSize, 1);
    return {pos, res, size};
}

QString titleStateSuffix(bool slideshow, bool shuffle, bool zoomLock, bool viewLock) {
    QString states;
    if(slideshow)
        states.append(" [slideshow]");
    if(shuffle)
        states.append(" [shuffle]");
    if(zoomLock)
        states.append(" [zoom lock]");
    if(viewLock)
        states.append(" [view lock]");
    return states;
}

QString assembleWindowTitle(bool folderView, const CurrentInfo &info, bool zoomLock, bool viewLock, bool extendedInfo,
                            bool appendStates, const QString &appName, const QString &folderViewTitle) {
    if(folderView)
        return folderViewTitle;
    if(info.fileName.isEmpty())
        return appName;
    QString title = info.fileName;
    if(extendedInfo) {
        const auto [pos, res, size] = titleSegments(info);
        if(!pos.isEmpty())
            title.prepend(pos + "  ");
        if(!res.isEmpty())
            title.append("  -  " + res);
        if(!size.isEmpty())
            title.append("  -  " + size);
    }
    QString states = titleStateSuffix(info.slideshow, info.shuffle, zoomLock, viewLock);
    if(appendStates && !states.isEmpty())
        title.append(" -" + states);
    if(info.edited)
        title.prepend("* ");
    return title;
}
