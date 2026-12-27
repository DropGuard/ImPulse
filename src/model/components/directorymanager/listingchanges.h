#pragma once

#include <QStringList>

struct ListingFileChanges {
    struct Displacement {
        quint64 id = 0;
        QString oldPath;
        QString newPath;
        int oldIndex = 0;
    };
    QList<Displacement> displaced;
    QStringList contentChanged;
    bool hasAdditions = false;
};

struct ListingViewEntry {
    quint64 id = 0;
    QString name, path;
    quint64 contentRevision = 0;
    bool isDirectory = false;
};
