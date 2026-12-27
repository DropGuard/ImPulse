#include "scaler.h"

import impulse.runtime;

/* What this should do in theory:
 * 1 request comes
 * 2 we run it
 * 3a if during scaling no new requests came, we return the result and forget about it. end.
 * 3b if some requests did come, by the end of current task we dispose of its result,
 *    start the last task that came and ignore the middle ones.
 */

Scaler::Scaler(Cache *_cache, WorkerPool &_pool, QObject *parent)
    : QObject(parent), m_pool(_pool), m_buffered(false), m_running(false), m_cache(_cache) {
    // Queued delivery carries `finished` from a pool thread to this object's
    // thread, keeping the state machine and cache access on their owner thread.
}

Scaler::~Scaler() {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    // Drain queued work and join running work before releasing owner-thread
    // leases. Their tokens never access the cache during destruction.
    m_pool.drain(PoolOwner::Scaler);
    m_pool.waitForOwner(PoolOwner::Scaler);
}

void Scaler::requestScaled(const ScalerRequest &req) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    if(!m_running) {
        m_bufferedRequest = req;
        m_bufferedLease = m_cache->lease(req.image->filePath());
        m_buffered = true;
        startRequest(req);
        return;
    }
    // Acquire before replacing the previous buffer, including for the same
    // image. The cache entry shares its live token with the in-flight request.
    auto lease = m_cache->lease(req.image->filePath());
    m_bufferedRequest = req;
    m_bufferedLease = std::move(lease);
    m_buffered = true;
}

void Scaler::onTaskFinish(const std::shared_ptr<const QImage> &scaled, const ScalerRequest &req) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    m_running = false;
    m_startedLease.reset();
    if(m_buffered) {
        //qDebug() << "onTaskFinish - startingBuffered: " << bufferedRequest.string;
        // the discarded result frees itself
        startRequest(m_bufferedRequest);
    } else {
        if(!scaled)
            return;
        // Delivered synchronously, on this thread, at a settled point in the
        // machine: running is false and the buffers are consumed by the time
        // this emit fires, so a consumer that re-requests from inside its
        // delivery lands on the clean !running path instead of racing a
        // half-updated state. QImage crosses the signal boundary — implicitly
        // shared, and the paint-device conversion is the view's job, on the
        // GUI thread.
        emit scalingFinished(scaled, req);
    }
}

void Scaler::startRequest(const ScalerRequest &req) {
    m_running = true;
    m_startedRequest = req;
    m_startedLease = m_bufferedLease;
    // clear the buffered flag if there were no requests after this one
    if(m_buffered && m_bufferedRequest == req) {
        m_buffered = false;
        m_bufferedLease.reset();
    }
    // Image is an owner-side model object; only immutable pixels and values
    // cross into the worker, never its virtual/lazy accessors.
    auto job = std::make_unique<ScalerRunnable>(req.image->getImage(), req.size, req.filter, req.smoothUpscaling);
    connect(
        job.get(), &ScalerRunnable::finished, this,
        [this, req, result = job->result()]() mutable {
            onTaskFinish(result.get(), req);
        },
        Qt::QueuedConnection);
    m_pool.submit(PoolOwner::Scaler, 1, std::move(job));
}
