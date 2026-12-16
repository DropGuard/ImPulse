#pragma once

#include "components/thumbnailer/thumbnailerrunnable.h"
#include "components/cache/thumbnailcache.h"
#include "components/workerpool/workerpool.h"
#include "settings.h"

#include <QElapsedTimer>
#include <functional>
#include <memory>

class Thumbnailer : public QObject {
    Q_OBJECT
  public:
    // The pool is required, not defaulted: production names the shared pool at
    // the construction site, tests name their isolated ones. A default lets
    // every call site keep the hidden choice (00cf517e's rule).
    explicit Thumbnailer(WorkerPool &_pool, const QString &cacheRoot = ThumbnailCache::rootDir());
    ~Thumbnailer() override;
    void clearTasks();
    quint64 batch() const {
        return m_batch;
    }
    // Optional observation at entry to the real sweep, without sharing ownership
    // with the observer. Tests can hold that job while checking the store's lifetime.
    using SweepObserver = std::function<void(std::weak_ptr<const ThumbnailCache>)>;

  public slots:
    void getThumbnailAsync(const QString &path, int size, bool crop, bool force);
    // The store's sweep, on a pool worker. It reads every entry's PNG text
    // chunks (to tell ours from another program's), which measured 40x the cost
    // of the bare stat walk it replaced — so it cannot run on the UI thread.
    // Public so a test can run one without waiting out the startup delay.
    void scheduleSweep(int idleDays, qint64 byteCap, Thumbnailer::SweepObserver beforePurge = {});

  private:
    // Fixtures inject a gated runnable through the production delivery connection.
    friend class TestThumbnailer;
    friend class TestPresenter;
    void submitThumbnailJob(std::unique_ptr<ThumbnailerRunnable> job);
    // Accessed only on this QObject's thread, including queued result delivery.
    quint64 m_batch = 0;
    QElapsedTimer m_firstResultTimer;
    WorkerPool &m_pool;
    std::shared_ptr<ThumbnailCache> m_cache;
    void startThumbnailerThread(QString filePath, int size, bool crop, bool force);

  signals:
    void thumbnailReady(std::shared_ptr<Thumbnail> thumbnail, QString filePath);
};
