#pragma once

#include <QStringList>
#include <algorithm>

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

    const Displacement *displacementFrom(const QString &path) const & {
        const auto it = std::ranges::find(displaced, path, &Displacement::oldPath);
        return it == displaced.cend() ? nullptr : &*it;
    }
    const Displacement *displacementFrom(const QString &) const && = delete;
};

struct ListingViewEntry {
    quint64 id = 0;
    QString name, path;
    quint64 contentRevision = 0;
    bool isDirectory = false;
};
