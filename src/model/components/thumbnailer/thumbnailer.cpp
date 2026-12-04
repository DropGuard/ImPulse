#include "thumbnailer.h"

#include <atomic>
#include <utility>

#include <QTimer>

namespace {

// Maintenance owns its store until the job is retired. Thumbnailer teardown
// therefore need not wait for unrelated maintenance or leave this job a dangling
// pointer. ThumbnailCache is a plain C++ value, so its last owner may be a worker.
class CacheSweepJob : public PoolJob {
  public:
    CacheSweepJob(std::shared_ptr<ThumbnailCache> cache, int idleDays, qint64 byteCap,
                  Thumbnailer::SweepObserver beforePurge)
        : m_cache(std::move(cache)), m_idleDays(idleDays), m_byteCap(byteCap), m_beforePurge(std::move(beforePurge)) {
    }
    void run() override {
        if(m_beforePurge)
            m_beforePurge(m_cache);
        if(!cancelRequested())
            m_cache->purgeOlderThan(m_idleDays, m_byteCap);
    }

  private:
    std::shared_ptr<ThumbnailCache> m_cache;
    int m_idleDays;
    qint64 m_byteCap;
    Thumbnailer::SweepObserver m_beforePurge;
};

} // namespace

// The process has one Thumbnailer, and Core owns it. The grid and the strip
// each constructing their own made every broadcast thumbnail request run the
// same decode twice, handed two mpv writers one frame file, and doubled every
// report path; everything else takes Core's by reference. Counted here rather
// than scanned for as text (it was R9 in architecture_rules.py), so a second
// instance fails however it is spelled: a member, new, make_unique. The gtest
// suites run each case in its own process, and none builds two.
static std::atomic<int> s_liveThumbnailers{0};

Thumbnailer::Thumbnailer(WorkerPool &_pool, const QString &cacheRoot) : m_pool(_pool) {
    if(s_liveThumbnailers.fetch_add(1) != 0)
        qFatal("Thumbnailer: a second instance while one is alive; the process has one, "
               "Core's, and everything else takes it by reference");
    // the shared freedesktop store, not an app-private directory: this is the
    // whole point of the format — a thumbnail Dolphin already made is a hit
    m_cache = std::make_shared<ThumbnailCache>(cacheRoot);
    // startup sweep, after the first frames have settled. On a pool worker, not
    // the UI thread: telling our entries from another program's means reading
    // each PNG's text chunks, measured at ~40x the cost of the stat walk.
    QTimer::singleShot(3000, this, [this]() {
        scheduleSweep(ThumbnailCache::cacheMaxIdleDays, ThumbnailCache::cacheMaxBytes);
    });
}

void Thumbnailer::scheduleSweep(int idleDays, qint64 byteCap, SweepObserver beforePurge) {
    m_pool.submit(PoolOwner::Maintenance, 0,
                  std::make_unique<CacheSweepJob>(m_cache, idleDays, byteCap, std::move(beforePurge)));
}

Thumbnailer::~Thumbnailer() {
    s_liveThumbnailers.fetch_sub(1);
    m_pool.drain(PoolOwner::Thumbnailer); // the queued jobs die with the returned vector
    // A frame extraction in progress would otherwise be waited out for its whole
    // 8 s timeout while the app sits in a destructor. Marking it frees the worker
    // within a poll slice, and no picture is delivered to a view that is going
    // away anyway — there is no report to settle, because the pool's own
    // queued/running record is the only accounting.
    m_pool.cancel(PoolOwner::Thumbnailer);
    m_pool.waitForOwner(PoolOwner::Thumbnailer);
    // Thumbnail decodes borrow the store, so they must finish above. Each sweep
    // owns the store independently and may finish after this instance is gone;
    // neither draining nor waiting for all Maintenance jobs is necessary here.
}

void Thumbnailer::clearTasks() {
    // Invalidate the batch: queued jobs are drained (destroyed without ever
    // running) and running ones are marked — those past their pop decode to
    // completion and deliver, and any not yet popped is discarded at the pop
    // checkpoint instead of decoding. Nothing else is bookkeeping —
    // the pool is the only record of what is pending, so there is no index
    // here that a later report could corrupt.
    m_pool.drain(PoolOwner::Thumbnailer); // the queued jobs die with the returned vector
    m_pool.cancel(PoolOwner::Thumbnailer);
}

void Thumbnailer::getThumbnailAsync(const QString &path, int size, bool crop, bool force) {
    // Dedup asked of the pool, not of an index beside it: the pool already
    // tracks both states a request can be in (queued, inside run()), and a
    // caller-side copy has to be corrected on every exit — completion, drain,
    // cancel, and a report arriving after the next wave already re-requested.
    // Each missed exit was a duplicate decode or a file that could never be
    // requested again (2026-11-19).
    if(m_pool.hasQueuedOrRunning<ThumbnailerRunnable>(PoolOwner::Thumbnailer, [&](const ThumbnailerRunnable &job) {
           return job.requestedPath() == path && job.requestedSize() == size && job.requestedCrop() == crop;
       }))
        return;
    startThumbnailerThread(path, size, crop, force);
}

void Thumbnailer::startThumbnailerThread(QString filePath, int size, bool crop, bool force) {
    auto job =
        std::make_unique<ThumbnailerRunnable>(settings->useThumbnailCache() ? m_cache.get() : nullptr,
                                              std::move(filePath), size, crop, force, LoadPolicy::fromSettings());
    connect(job.get(), &ThumbnailerRunnable::taskEnd, this, &Thumbnailer::onTaskEnd);
    m_pool.submit(PoolOwner::Thumbnailer, 0, std::move(job));
}

void Thumbnailer::onTaskEnd(const std::shared_ptr<Thumbnail> &thumbnail, const QString &filePath) {
    emit thumbnailReady(thumbnail, filePath);
}
