#include "threadcontracts.h"
#include "loader.h"
#include "utils/diagnostics.h"
#include "utils/schedlog.h"

#include <vector>
#include <utility>

Loader::Loader(WorkerPool &_pool) : m_pool(_pool) {
}

Loader::~Loader() {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    // submitted jobs are the pool's to destroy: the unstarted ones come back
    // from drain() and die here, running ones the pool destroys on the worker
    // thread when run() returns
    m_pool.drain(PoolOwner::Loader); // the queued jobs die with the returned vector
    m_pool.cancel(PoolOwner::Loader);
    m_pool.waitForOwner(PoolOwner::Loader);
    // Request-bound refreshes belong to Loader, including their worker barrier;
    // DocumentOperations may wait for the callback while the model is alive.
    m_pool.waitForOwner(PoolOwner::SaveReload);
}

quint64 Loader::currentGeneration(const QString &path) const {
    return m_generations.value(path, m_baseGeneration);
}

bool Loader::invalidate(const QString &path) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    const auto pending = m_pendingResults.value(path).lock();
    const bool outstanding = pending && *pending == currentGeneration(path);
    m_generations.insert(path, ++m_nextGeneration);
    return outstanding;
}

void Loader::invalidate() {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    clearPool();
    m_baseGeneration = ++m_nextGeneration;
    m_generations.clear();
    m_pendingResults.clear();
}

void Loader::clearTasks() {
    invalidate();
    // Preserve the cancellation/wait protocol for callers that need the work
    // retired. Invalidation also rejects reports already queued for UI delivery.
    m_pool.cancel(PoolOwner::Loader);
    m_pool.waitForOwner(PoolOwner::Loader);
}

bool Loader::isBusy() const {
    // Barrier semantics, not dedup semantics: a decode whose run() returned
    // but whose queued delivery has not executed yet still holds this —
    // worker idle is not UI completion, and a barrier that cleared here could
    // act on a frame that is not on screen. isLoading() below deliberately
    // keeps the narrower question, so a fresh request inside that delivery
    // window is deduplicated against real work only, never swallowed by a
    // report that is already in flight.
    return m_pool.hasOutstandingWork(PoolOwner::Loader) || m_pool.hasOutstandingWork(PoolOwner::SaveReload);
}

bool Loader::isLoading(const QString &path) const {
    const auto generation = currentGeneration(path);
    const auto match = [&path, generation](const LoaderRunnable &job) {
        return job.loadPath() == path && job.generation() == generation;
    };
    return m_pool.hasQueuedOrRunning<LoaderRunnable>(PoolOwner::Loader, match) ||
           m_pool.hasQueuedOrRunning<LoaderRunnable>(PoolOwner::SaveReload, match);
}

// clears all buffered tasks before loading
void Loader::loadAsyncPriority(const QString &path, const LoadPolicy &policy) {
    clearPool();
    doLoadAsync(path, 2, true, policy); // tier-1 scaled for instant display
}

void Loader::loadAsync(const QString &path, const LoadPolicy &policy) {
    doLoadAsync(path, 0, true, policy);
}

void Loader::loadAsyncFull(const QString &path, const LoadPolicy &policy) {
    doLoadAsync(path, 0, false, policy); // tier-2 full-res upgrade
}

void Loader::reloadAsync(const QString &path, bool scaled, const LoadPolicy &policy, Completion completion) {
    invalidate(path);
    if(!completion) {
        doLoadAsync(path, 2, scaled, policy);
        return;
    }
    auto job = std::make_unique<LoaderRunnable>(path, scaled, policy, currentGeneration(path));
    // This continuation belongs to the request, even after a later invalidation.
    connect(
        job.get(), &LoaderRunnable::finished, this,
        [this, path, completion = std::move(completion), result = job->result()]() mutable {
            ThreadContract::requireOwner(this, "Loader continuation");
            auto loaded = result.get();
            if(loaded.completedUs)
                Diagnostics::record(Diagnostics::Metric::LoaderDelivery, loaded.completedUs,
                                    loaded.image ? (*loaded.image)->decodeJobId : 0);
            completion(std::move(loaded.image), path, loaded.scaled);
        },
        Qt::QueuedConnection);
    m_pool.submit(PoolOwner::SaveReload, 2, std::move(job));
}

void Loader::loadWindow(const QString &target, const QSet<QString> &window, const LoadPolicy &policy,
                        bool decodeTarget) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    auto dropped = m_pool.drain(PoolOwner::Loader);
    std::unique_ptr<LoaderRunnable> promote;
    std::vector<std::unique_ptr<LoaderRunnable>> kept;
    for(auto &job : dropped) {
        auto *runnable = static_cast<LoaderRunnable *>(job.get());
        if(runnable->generation() != currentGeneration(runnable->loadPath()))
            continue;
        if(runnable->loadPath() == target)
            promote.reset(static_cast<LoaderRunnable *>(job.release()));
        else if(window.contains(runnable->loadPath()))
            kept.emplace_back(static_cast<LoaderRunnable *>(job.release()));
        // else: outside the window, dies with the vector
    }
    qCDebug(lcSchedLoader) << "flip window" << target << "kept" << kept.size() << "promoted" << bool(promote)
                           << "dropped" << (dropped.size() - kept.size() - (promote ? 1 : 0));
    // the target goes last: its 2 outranks whatever the flight left queued,
    // and submission order cannot weaken that
    for(auto &job : kept)
        resubmit(std::move(job), 0);
    if(promote)
        resubmit(std::move(promote), 2);
    else if(decodeTarget)
        doLoadAsync(target, 2, true, policy);
}

void Loader::resubmit(std::unique_ptr<LoaderRunnable> job, int priority) {
    if(job->generation() != currentGeneration(job->loadPath()) || isLoading(job->loadPath()))
        return;
    m_pool.submit(PoolOwner::Loader, priority, std::move(job));
}

void Loader::doLoadAsync(const QString &path, int priority, bool scaled, const LoadPolicy &policy) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    if(isLoading(path)) {
        qCDebug(lcSchedLoader) << "already loading" << path << (scaled ? "tier-1" : "full");
        return;
    }

    const auto generation = currentGeneration(path);
    auto job = std::make_unique<LoaderRunnable>(path, scaled, policy, generation);
    auto token = m_pendingResults.value(path).lock();
    if(!token || *token != generation)
        token = std::make_shared<const quint64>(generation);
    m_pendingResults.insert(path, token);
    // The future outlives the sender, which the pool destroys on the worker.
    // Promotion retains this one connection and its original generation.
    connect(
        job.get(), &LoaderRunnable::finished, this,
        [this, path, token, result = job->result()]() mutable {
            ThreadContract::requireOwner(this, "Loader result");
            auto loaded = result.get();
            if(loaded.completedUs)
                Diagnostics::record(Diagnostics::Metric::LoaderDelivery, loaded.completedUs,
                                    loaded.image ? (*loaded.image)->decodeJobId : 0);
            if(*token == currentGeneration(path))
                onLoadFinished(std::move(loaded.image), path, loaded.scaled);
            else
                qCDebug(lcSchedLoader) << "stale result dropped" << path << "generation" << *token << "current"
                                       << currentGeneration(path);
        },
        Qt::QueuedConnection);
    resubmit(std::move(job), priority);
}

void Loader::onLoadFinished(std::optional<std::shared_ptr<Image>> image, const QString &path, bool scaled) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    // this is where absence stops travelling: loadFinished() only ever fires
    // with an image, and the caller that cannot show one gets loadFailed()
    if(!image)
        emit loadFailed(path);
    else
        emit loadFinished(*image, path, scaled);
}

void Loader::clearPool() {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    // drain() is tryTake() for the whole owner: everything still queued comes
    // back and dies with the vector; a job already inside run() stays out
    // there and reports through the queued onLoadFinished like any other
    m_pool.drain(PoolOwner::Loader);
}
