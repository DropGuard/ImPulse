#include "thumbnailerrunnable.h"
#include <utility>

import impulse.thumbnails;

ThumbnailerRunnable::ThumbnailerRunnable(const ThumbnailCache *_cache, QString _path, int _size, bool _crop,
                                         bool _force, const LoadPolicy &_policy)
    : m_path(std::move(_path)), m_size(_size), m_crop(_crop), m_force(_force), m_policy(_policy), m_cache(_cache) {
    constructionCount().fetch_add(1);
}

void ThumbnailerRunnable::run() {
    // Running cancellations still produce a well-formed report. Thumbnailer
    // filters obsolete batches on its own thread before handing them to views.
    std::shared_ptr<Thumbnail> thumbnail =
        Thumbnails::generate(m_cache, m_path, m_size, m_crop, m_force, m_policy, &cancelToken());
    emit taskEnd(thumbnail, m_path, m_crop);
}
