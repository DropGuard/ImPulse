#pragma once

#include "sourcecontainers/thumbnail.h"
#include "components/workerpool/workerpool.h"
#include "sourcecontainers/loadpolicy.h"
#include <memory>
#include <atomic>

struct ThumbnailCache;

class ThumbnailerRunnable : public QObject, public PoolJob {
    Q_OBJECT
  public:
    ThumbnailerRunnable(const ThumbnailCache *_cache, QString _path, int _size, bool _crop, bool _force,
                        const LoadPolicy &_policy);
    // What this job was asked for. A drained job is destroyed without ever
    // reporting, so the owner has to be able to ask it what to forget.
    const QString &requestedPath() const {
        return m_path;
    }
    int requestedSize() const {
        return m_size;
    }
    bool requestedCrop() const {
        return m_crop;
    }
    // Test-only observation: how many runnables have been constructed. The
    // dedup contract is "one job per request triple", and the only honest way
    // to assert it from outside is to count the jobs — a delivered-thumbnail
    // count cannot tell one job from three racing on the same file.
    static std::atomic_int &constructionCount() {
        static std::atomic_int count{0};
        return count;
    }
    void run() override;

  private:
    QString m_path;
    int m_size;
    bool m_crop, m_force;
    // the environment, carried from the dispatch site: the pool thread never
    // reads the settings global
    const LoadPolicy m_policy;
    const ThumbnailCache *m_cache = nullptr;

  signals:
    void taskEnd(std::shared_ptr<Thumbnail>, QString, bool crop);
};
