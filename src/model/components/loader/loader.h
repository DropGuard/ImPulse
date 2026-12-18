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
    // tier-1: decode at screen resolution for instant display
    void loadAsyncPriority(const QString &path, const LoadPolicy &policy);
    void loadAsync(const QString &path, const LoadPolicy &policy);
    // tier-2: full-resolution re-decode (upgrade)
    void loadAsyncFull(const QString &path, const LoadPolicy &policy);
    // a fresh decode of a file whose finished frame turned out stale. A new
    // generation keeps the stale job's pool record from deduplicating its retry.
    using Completion = std::function<void(std::optional<std::shared_ptr<Image>>, const QString &, bool)>;
    // A request-bound continuation receives only this request's result, rather
    // than sharing the path-only broadcast with older decodes. Loader owns these
    // SaveReload jobs and their worker shutdown barrier; their completion is not
    // invalidated by navigation's ordinary-load pruning.
    void reloadAsync(const QString &path, bool scaled, const LoadPolicy &policy, Completion completion = {});
    // The flight window over the Loader's queue. `target` is the file on
    // screen: its queued job (if any) is re-submitted at priority 2 so it
    // never rides behind stale work, jobs whose path is in `window` are
    // re-submitted as they were (tier included), and everything else queued
    // dies — a queued job has not started, so dropping it costs nothing that
    // was decoded. Jobs already inside run() are not drained and keep their
    // place in the pool's records, but only their current generation can
    // deduplicate another request or deliver an ordinary result.
    //
    // `decodeTarget` is the caller's answer to "does the target still need a
    // decode": when it holds the target's pixels already (a cache revisit),
    // no fresh tier-1 job is submitted for it — its delivery would replace
    // the held pixels with scaled ones. The drain, the promote and the window
    // keeps run either way.
    void loadWindow(const QString &target, const QSet<QString> &window, const LoadPolicy &policy, bool decodeTarget);

    // UI-thread result invalidation only: neither overload waits for a decode
    // or discards a request-bound completion. The whole-loader form also drops
    // ordinary queued work and releases the previous directory's path table.
    // Returns whether this generation still owns an ordinary result, including
    // one already posted for delivery. Callers may replace invalidated work.
    bool invalidate(const QString &path);
    void invalidate();
    void clearTasks();
    bool isBusy() const;
    bool isLoading(const QString &path) const;

  private:
    WorkerPool &m_pool;
    // UI-thread only. Every invalidation takes a globally fresh token, so a
    // cleared table's default can never match an older path-specific generation.
    quint64 m_nextGeneration = 0;
    quint64 m_baseGeneration = 0;
    QHash<QString, quint64> m_generations;
    // The queued connection owns its token until delivery or queue pruning.
    // Weak observation distinguishes outstanding work from an evicted cache.
    QHash<QString, std::weak_ptr<const quint64>> m_pendingResults;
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
