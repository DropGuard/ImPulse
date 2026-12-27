#pragma once
#include <QString>

// Jobs and the maintenance observer share this root until the last job retires.
struct ThumbnailCache {
    explicit ThumbnailCache(const QString &root) : rootPath(root) {
    }
    const QString rootPath;
};
