#include "components/animationjob.h"

#include "animationdecoder.h"

#include <QMetaObject>
#include <mutex>
#include <utility>

AnimationJob::AnimationJob(std::shared_ptr<AnimationPlaybackState> state) : m_state(std::move(state)) {
}

void AnimationJob::run() {
    // These are constructed and destroyed on the pool lane, including on
    // cancellation/error. The GUI handle never owns a codec QObject.
    std::shared_ptr<const AnimationSource> source;
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        if(m_state->stopped)
            return;
        source = m_state->source;
    }
    const auto budget = m_state->budget;
    quint64 activeRevision = 0;
    AnimationDecoder decoder(*source, budget->byteLimit, [budget, &activeRevision](qsizetype bytes) {
        return reserveOutput(budget, bytes, activeRevision);
    });
    bool positioned = false;
    for(;;) {
        quint64 revision = 0;
        std::optional<int> seek;
        if(!waitForWork(seek, revision, activeRevision))
            return;
        const auto isInterrupted = [budget, revision] {
            return interrupted(budget, revision);
        };
        AnimationDecodeResult result = decodeRequest(decoder, seek, positioned, isInterrupted);
        bool frameAccounted = false;
        QString accountingError;
        accountFrame(result, revision, frameAccounted, accountingError);
        // Any unconsumed tracked result is destroyed after state->mutex is
        // released; its cleanup only takes the independent budget mutex.
        const PublishOutcome outcome = publishResult(result, revision, frameAccounted, accountingError, positioned);
        if(outcome == PublishOutcome::Stop)
            return;
        if(outcome == PublishOutcome::Reposition)
            continue;
    }
}

void AnimationJob::onCancelLocked() {
    std::optional<AnimationFrame> discardedFrame;
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        m_state->stopped = true;
        m_state->budget->stopped.store(true, std::memory_order_release);
        discardedFrame.swap(m_state->frame);
        m_state->source.reset();
        m_state->seekIndex.reset();
        m_state->demand = false;
    }
    discardedFrame.reset();
    notifyBudget(m_state->budget);
    m_state->changed.notify_all();
}

bool AnimationJob::waitForWork(std::optional<int> &seek, quint64 &revision, quint64 &activeRevision) {
    std::unique_lock<std::mutex> lock(m_state->mutex);
    m_state->changed.wait(lock, [this] {
        return m_state->stopped ||
               (m_state->deliveryHolds == 0 && (m_state->seekIndex || (m_state->demand && !m_state->frame &&
                                                                       !m_state->ended && m_state->error.isEmpty())));
    });
    if(m_state->stopped)
        return false;
    revision = m_state->revision;
    activeRevision = revision;
    seek = m_state->seekIndex;
    m_state->seekIndex.reset();
    m_state->demand = false;
    // Only one decoded frame may be in flight or in the mailbox. Capacity
    // is reserved by the decoder before every possible output allocation,
    // including each frame of seek replay.
    m_state->decoding = true;
    return true;
}

AnimationDecodeResult AnimationJob::decodeRequest(AnimationDecoder &decoder, std::optional<int> seek, bool &positioned,
                                                  const std::function<bool()> &isInterrupted) {
    if(seek) {
        positioned = true;
        return decoder.seek(*seek, isInterrupted);
    }
    if(!positioned) {
        // Validate/replay frame zero, then decode its successor. For an
        // unknown single-frame stream this reports EOF, not a failed seek
        // to an index which never existed.
        AnimationDecodeResult result = decoder.seek(0, isInterrupted);
        if(result.frame && !isInterrupted()) {
            result.frame.reset();
            result = decoder.readNext(isInterrupted);
        }
        positioned = true;
        return result;
    }
    return decoder.readNext(isInterrupted);
}

void AnimationJob::accountFrame(AnimationDecodeResult &result, quint64 revision, bool &frameAccounted,
                                QString &accountingError) {
    const auto budget = m_state->budget;
    if(!result.frame || !result.frame->image) {
        releaseReservation(budget);
        return;
    }
    const qsizetype actualBytes = result.frame->image->sizeInBytes();
    auto credit = std::make_shared<BudgetCredit>(budget);
    auto tracked = trackedImage(result.frame->image, credit);
    if(!tracked) {
        releaseReservation(budget);
        accountingError = QStringLiteral("Cannot retain animation frame output buffer");
        return;
    }
    result.frame->image = std::move(tracked);
    const CommitResult committed = commitReservation(budget, actualBytes, revision, credit);
    frameAccounted = committed == CommitResult::committed;
    if(committed == CommitResult::invalid)
        accountingError = QStringLiteral("Animation frame exceeds its reserved playback buffer budget");
}

AnimationJob::PublishOutcome AnimationJob::publishResult(AnimationDecodeResult &result, quint64 revision,
                                                         bool frameAccounted, QString &accountingError,
                                                         bool &positioned) {
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->decoding = false;
    if(m_state->stopped)
        return PublishOutcome::Stop;
    if(m_state->revision != revision) {
        // A cancelled replay may have advanced the reader. The next command
        // always reopens, so an old cursor cannot leak.
        positioned = false;
        return PublishOutcome::Reposition;
    }
    if(result.frame) {
        if(frameAccounted) {
            result.frame->generation = m_state->generation;
            result.frame->revision = revision;
            m_state->ended = result.frame->terminal;
            m_state->frame = std::move(result.frame);
        } else if(!accountingError.isEmpty()) {
            m_state->error = std::move(accountingError);
        } else {
            m_state->error = QStringLiteral("Animation frame accounting was interrupted");
        }
    } else if(result.endOfStream) {
        m_state->ended = true;
    } else if(!result.error.isEmpty()) {
        m_state->error = std::move(result.error);
    } else {
        // Empty success is only cancellation. A newer command was checked
        // above; no command should silently consume demand.
        m_state->error = QStringLiteral("Animation decoder returned no frame");
    }
    wakeGuiLocked(m_state);
    return PublishOutcome::Continue;
}
