#include "animationsession.h"
#include "animationdecoder.h"
#include "animationruntime.h"
#include "components/workerpool/workerpool.h"

#include <QMetaObject>
#include <atomic>
#include <utility>

namespace {
std::atomic<quint64> nextGeneration{0};

class AnimationJob final : public PoolJob {
  public:
    explicit AnimationJob(std::shared_ptr<AnimationPlaybackState> state) : m_state(std::move(state)) {
    }

    enum class PublishOutcome {
        Continue,
        Reposition,
        Stop
    };

    bool waitForWork(std::optional<int> &seek, quint64 &revision, quint64 &activeRevision) {
        std::unique_lock<std::mutex> lock(m_state->mutex);
        m_state->changed.wait(lock, [this] {
            return m_state->stopped || (m_state->deliveryHolds == 0 &&
                                        (m_state->seekIndex || (m_state->demand && !m_state->frame && !m_state->ended &&
                                                                m_state->error.isEmpty())));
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

    AnimationDecodeResult decodeRequest(AnimationDecoder &decoder, std::optional<int> seek, bool &positioned,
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

    void accountFrame(AnimationDecodeResult &result, quint64 revision, bool &frameAccounted, QString &accountingError) {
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

    PublishOutcome publishResult(AnimationDecodeResult &result, quint64 revision, bool frameAccounted,
                                 QString &accountingError, bool &positioned) {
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

    void run() override {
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

  protected:
    void onCancelLocked() override {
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

  private:
    std::shared_ptr<AnimationPlaybackState> m_state;
};
} // namespace

AnimationSession::AnimationSession(WorkerPool &pool, std::shared_ptr<const AnimationSource> source, qsizetype byteLimit)
    : m_state(std::make_shared<AnimationPlaybackState>()), m_source(std::move(source)) {
    // One visible playback owns the serial lane. Unstarted superseded sessions
    // are returned before submitting the replacement, keeping the queue bounded.
    pool.cancel(PoolOwner::Animation);
    const auto abandoned = pool.drain(PoolOwner::Animation);
    Q_UNUSED(abandoned);
    m_state->budget = std::make_shared<AnimationOutputBudget>(byteLimit);
    m_state->source = m_source;
    m_state->receiver = this;
    m_state->generation = ++nextGeneration;
    m_state->ended = m_source && m_source->frameCount == 1;
    if(!m_source || !m_source->firstFrame || m_source->firstFrame->isNull()) {
        m_state->error = QStringLiteral("Animation source has no first frame");
        m_state->stopped = true;
        m_state->budget->stopped.store(true, std::memory_order_release);
        return;
    }
    pool.submitSerial(PoolOwner::Animation, std::make_unique<AnimationJob>(m_state));
}

AnimationSession::~AnimationSession() {
    stop();
}

const std::shared_ptr<const AnimationSource> &AnimationSession::source() const {
    return m_source;
}

quint64 AnimationSession::generation() const {
    return m_state->generation;
}

quint64 AnimationSession::revision() const {
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return m_state->revision;
}

int AnimationSession::frameCount() const {
    return m_source ? m_source->frameCount : 0;
}

void AnimationSession::requestNext() {
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        if(m_state->stopped)
            return;
        m_state->demand = true;
    }
    m_state->changed.notify_one();
}

bool AnimationSession::seek(int index) {
    std::optional<AnimationFrame> discardedFrame;
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        if(m_state->stopped || index < 0 || (frameCount() > 0 && index >= frameCount()))
            return false;
        ++m_state->revision;
        m_state->budget->revision.store(m_state->revision, std::memory_order_release);
        m_state->seekIndex = index;
        discardedFrame.swap(m_state->frame);
        m_state->ended = false;
        m_state->error.clear();
        m_state->demand = false;
    }
    discardedFrame.reset();
    notifyBudget(m_state->budget);
    m_state->changed.notify_one();
    return true;
}

std::optional<AnimationFrame> AnimationSession::takeFrame(std::shared_ptr<void> *deliveryGuard) {
    // Releasing a previous delivery may lock this state, so do it before locking.
    if(deliveryGuard)
        deliveryGuard->reset();
    std::optional<AnimationFrame> frame;
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        if(m_state->stopped || !m_state->frame)
            return std::nullopt;
        if(deliveryGuard) {
            *deliveryGuard = std::make_shared<FrameDeliveryGuard>(m_state);
            ++m_state->deliveryHolds;
        }
        frame = std::move(m_state->frame);
        m_state->frame.reset();
    }
    // Taking a frame creates no demand. Pending work resumes after display
    // admission when a delivery guard was requested, or immediately otherwise.
    m_state->changed.notify_one();
    return frame;
}

std::shared_ptr<void> AnimationSession::reserveDisplay(qsizetype bytes) {
    if(bytes <= 0 || m_state->budget->stopped.load(std::memory_order_acquire))
        return {};
    auto credit = std::make_shared<BudgetCredit>(m_state->budget, true);
    const auto budget = m_state->budget;
    {
        std::lock_guard<std::mutex> lock(budget->mutex);
        if(budget->stopped.load(std::memory_order_acquire) || bytes > budget->byteLimit ||
           budget->liveBytes > budget->byteLimit || budget->reservedBytes > budget->byteLimit - budget->liveBytes ||
           bytes > budget->byteLimit - budget->liveBytes - budget->reservedBytes)
            return {};
        budget->liveBytes += bytes;
        budget->displayBytes += bytes;
        credit->bytes = bytes;
        // A display lease can make an in-flight, not-yet-reserved decode
        // permanently impossible. Wake it so the predicate can reject promptly.
        budget->changed.notify_all();
    }
    return std::static_pointer_cast<void>(std::move(credit));
}

bool AnimationSession::atEnd() const {
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return m_state->ended;
}

QString AnimationSession::error() const {
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return m_state->error;
}

AnimationSession::BufferStats AnimationSession::bufferStats() const {
    std::lock_guard<std::mutex> stateLock(m_state->mutex);
    std::lock_guard<std::mutex> budgetLock(m_state->budget->mutex);
    BufferStats stats;
    stats.inputBytes = m_source ? m_source->bytes.size() : 0;
    stats.firstFrameBytes = m_source && m_source->firstFrame ? m_source->firstFrame->sizeInBytes() : 0;
    stats.queuedBytes = m_state->frame && m_state->frame->image ? m_state->frame->image->sizeInBytes() : 0;
    stats.reservedBytes = m_state->budget->reservedBytes;
    stats.liveBytes = m_state->budget->liveBytes;
    stats.displayBytes = m_state->budget->displayBytes;
    stats.byteLimit = m_state->budget->byteLimit;
    stats.waitingForCapacity = m_state->budget->waitingForCapacity;
    stats.queuedFrames = m_state->frame ? 1 : 0;
    stats.notifications = m_state->notifications;
    stats.decoding = m_state->decoding;
    return stats;
}

void AnimationSession::stop() {
    std::optional<AnimationFrame> discardedFrame;
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        m_state->receiver = nullptr;
        m_state->stopped = true;
        m_state->budget->stopped.store(true, std::memory_order_release);
        discardedFrame.swap(m_state->frame);
        m_state->source.reset();
        m_state->seekIndex.reset();
        m_state->demand = false;
    }
    discardedFrame.reset();
    {
        std::lock_guard<std::mutex> lock(m_state->budget->mutex);
        m_state->budget->reservedBytes = 0;
        m_state->budget->waitingForCapacity = false;
        m_state->budget->changed.notify_all();
    }
    m_state->changed.notify_all();
}
