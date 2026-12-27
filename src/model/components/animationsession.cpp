#include "animationsession.h"
#include "components/workerpool/workerpool.h"
#include <utility>

import impulse.playback;

AnimationSession::AnimationSession(WorkerPool &pool, std::shared_ptr<const AnimationSource> source, qsizetype byteLimit)
    : m_source(std::move(source)) {
    // One visible playback owns the serial lane. Unstarted superseded sessions
    // are returned before submitting the replacement, keeping the queue bounded.
    pool.cancel(PoolOwner::Animation);
    const auto abandoned = pool.drain(PoolOwner::Animation);
    Q_UNUSED(abandoned);
    m_state = Playback::create(*this, m_source, byteLimit);
    if(auto job = Playback::makeJob(m_state))
        pool.submitSerial(PoolOwner::Animation, std::move(job));
}

AnimationSession::~AnimationSession() {
    stop();
}

const std::shared_ptr<const AnimationSource> &AnimationSession::source() const {
    return m_source;
}

quint64 AnimationSession::generation() const {
    return Playback::generation(m_state);
}

quint64 AnimationSession::revision() const {
    return Playback::revision(m_state);
}

int AnimationSession::frameCount() const {
    return m_source ? m_source->frameCount : 0;
}

void AnimationSession::requestNext() {
    Playback::requestNext(m_state);
}

bool AnimationSession::seek(int index) {
    return Playback::seek(m_state, index, frameCount());
}

std::optional<AnimationFrame> AnimationSession::takeFrame(std::shared_ptr<void> *deliveryGuard) {
    return Playback::takeFrame(m_state, deliveryGuard);
}

std::shared_ptr<void> AnimationSession::reserveDisplay(qsizetype bytes) {
    return Playback::reserveDisplay(m_state, bytes);
}

bool AnimationSession::atEnd() const {
    return Playback::atEnd(m_state);
}

QString AnimationSession::error() const {
    return Playback::error(m_state);
}

AnimationSession::BufferStats AnimationSession::bufferStats() const {
    return Playback::bufferStats(m_state, m_source);
}

void AnimationSession::stop() {
    Playback::stop(m_state);
}
