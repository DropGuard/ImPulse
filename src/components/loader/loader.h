#pragma once

#include <functional>
#include <optional>
#include <QHash>
#include <QSet>
#include "components/cache/thumbnailcache.h"
#include "components/workerpool/workerpool.h"
#include "loaderrunnable.h"

class Loader : public QObject {
    Q_OBJECT
  public:
    // the pool is injected, not owned: Core's single WorkerPool outlives every
    // component that runs on it
    explicit Loader(WorkerPool &_pool);
    ~Loader() override;
    // nullopt when the file cannot be opened; the async path reports the same
    // case as loadFailed(), so loadFinished() never carries an absent image
    std::optional<std::shared_ptr<Image>> load(const QString &path, const LoadPolicy &policy);
    // tier-1: decode at screen resolution for instant display
    void loadAsyncPriority(const QString &path, const LoadPolicy &policy);
    void loadAsync(const QString &path, const LoadPolicy &policy);
    // tier-2: full-resolution re-decode (upgrade)
    void loadAsyncFull(const QString &path, const LoadPolicy &policy);
    // a fresh decode of a file whose finished frame turned out stale. A new
    // generation keeps the stale job's pool record from deduplicating its retry.
    using Completion = std::function<void(std::optional<std::shared_ptr<Image>>, const QString &, bool)>;
    // A request-bound continuation receives only this request's result, rather
    // than sharing the path-only broadcast with older decodes. Its SaveReload
    // owner survives navigation's pruning and its completion is never invalidated.
    void reloadAsync(const QString &path, bool scaled, const LoadPolicy &policy, Completion completion = {});
    // The flight window over the Loader's queue. `target` is the file on
    // screen: its queued job (if any) is re-submitted at priority 2 so it
    // never rides behind stale work, jobs whose path is in `window` are
    // re-submitted as they were (tier included), and everything else queued
    // dies — a queued job has not started, so dropping it costs nothing that
    // was decoded. Jobs already inside run() are not drained and keep their
    // place in the pool's records, but only their current generation can
    // deduplicate another request or deliver an ordinary result.
    void loadWindow(const QString &target, const QSet<QString> &window, const LoadPolicy &policy);

    // UI-thread result invalidation only: neither overload waits for a decode
    // or discards a request-bound completion. The whole-loader form also drops
    // ordinary queued work and releases the previous directory's path table.
    void invalidate(const QString &path);
    void invalidate();
    void clearTasks();
    bool isBusy() const;
    // how many times load() decoded on the calling thread: the synchronous
    // path is the UI thread's, so a test can see a foreground decode happen
    int syncLoads() const {
        return m_syncLoads;
    }
    bool isLoading(const QString &path) const;

  private:
    WorkerPool &m_pool;
    int m_syncLoads = 0;
    // UI-thread only. Every invalidation takes a globally fresh token, so a
    // cleared table's default can never match an older path-specific generation.
    quint64 m_nextGeneration = 0;
    quint64 m_baseGeneration = 0;
    QHash<QString, quint64> m_generations;
    quint64 currentGeneration(const QString &path) const;
    void clearPool();
    // Both fresh and drained ordinary jobs use current-generation pool records
    // for dedup. The completion is connected only at creation, not promotion.
    void resubmit(std::unique_ptr<LoaderRunnable> job, int priority);
    void doLoadAsync(const QString &path, int priority, bool scaled, const LoadPolicy &policy);

  signals:
    void loadFinished(std::shared_ptr<Image>, const QString &path, bool scaled);
    void loadFailed(const QString &path);

  private slots:
    void onLoadFinished(std::optional<std::shared_ptr<Image>>, const QString &, bool scaled);
};
