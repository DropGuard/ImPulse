module;
#include "animationruntime.h"
#include "animationsession.h"
#include <QColorSpace>
#include <QMetaObject>
#include <algorithm>
#include <utility>

module impulse.playback;

namespace Playback {
struct FrameDeliveryGuard {
    explicit FrameDeliveryGuard(std::shared_ptr<AnimationPlaybackState> owner);
    ~FrameDeliveryGuard();

    std::shared_ptr<AnimationPlaybackState> state;
};

struct BudgetCredit {
    explicit BudgetCredit(std::shared_ptr<AnimationOutputBudget> owner, bool isDisplay = false);
    ~BudgetCredit();

    std::shared_ptr<AnimationOutputBudget> budget;
    qsizetype bytes = 0; // Zero until a reservation is committed.
    bool display = false;
};

enum class CommitResult {
    committed,
    interrupted,
    invalid
};

std::shared_ptr<void> reserveDisplayOutput(const std::shared_ptr<AnimationOutputBudget> &budget, qsizetype bytes) {
    if(bytes <= 0 || budget->stopped.load(std::memory_order_acquire))
        return {};
    auto credit = std::make_shared<BudgetCredit>(budget, true);
    {
        std::lock_guard<std::mutex> lock(budget->mutex);
        if(budget->stopped.load(std::memory_order_acquire) || bytes > budget->byteLimit ||
           budget->liveBytes > budget->byteLimit || budget->reservedBytes > budget->byteLimit - budget->liveBytes ||
           bytes > budget->byteLimit - budget->liveBytes - budget->reservedBytes)
            return {};
        budget->liveBytes += bytes;
        budget->displayBytes += bytes;
        credit->bytes = bytes;
        // A display lease can make an unreserved decode permanently impossible.
        budget->changed.notify_all();
    }
    return std::static_pointer_cast<void>(std::move(credit));
}

FrameDeliveryGuard::FrameDeliveryGuard(std::shared_ptr<AnimationPlaybackState> owner) : state(std::move(owner)) {
}

FrameDeliveryGuard::~FrameDeliveryGuard() {
    std::lock_guard<std::mutex> lock(state->mutex);
    Q_ASSERT(state->deliveryHolds > 0);
    --state->deliveryHolds;
    state->changed.notify_all();
}

BudgetCredit::BudgetCredit(std::shared_ptr<AnimationOutputBudget> owner, bool isDisplay)
    : budget(std::move(owner)), display(isDisplay) {
}

BudgetCredit::~BudgetCredit() {
    if(bytes <= 0)
        return;
    std::lock_guard<std::mutex> lock(budget->mutex);
    Q_ASSERT(budget->liveBytes >= bytes);
    budget->liveBytes -= bytes;
    if(display) {
        Q_ASSERT(budget->displayBytes >= bytes);
        budget->displayBytes -= bytes;
    }
    // Notify under the same mutex used by waiters. This closes the gap
    // between a predicate check and entering condition_variable::wait.
    budget->changed.notify_all();
}

struct ImageBufferOwner {
    std::shared_ptr<BudgetCredit> credit;
    std::shared_ptr<const QImage> original;

    ~ImageBufferOwner() {
        // Release the pixels before their capacity credit becomes available.
        original.reset();
        credit.reset();
    }
};

void releaseImageBuffer(void *info) {
    delete static_cast<ImageBufferOwner *>(info);
}

std::shared_ptr<const QImage> trackedImage(const std::shared_ptr<const QImage> &image,
                                           const std::shared_ptr<BudgetCredit> &credit) {
    if(!image || image->isNull() || !image->constBits() || image->bytesPerLine() <= 0)
        return {};

    auto *owner = new ImageBufferOwner{credit, image};
    // This wrapper uses the original pixels as external storage. The mutable
    // overload is needed so copying metadata does not detach/clone the pixel
    // buffer. Only const QImage access is published: a mutable shallow copy can
    // write through this external storage if it becomes the last QImage handle,
    // so consumers must treat frame images (and their copies) as immutable.
    QImage view(const_cast<uchar *>(image->constBits()), image->width(), image->height(), image->bytesPerLine(),
                image->format(), releaseImageBuffer, owner);
    if(view.isNull()) {
        delete owner;
        return {};
    }

    view.setDevicePixelRatio(image->devicePixelRatio());
    view.setDotsPerMeterX(image->dotsPerMeterX());
    view.setDotsPerMeterY(image->dotsPerMeterY());
    view.setOffset(image->offset());
    view.setColorSpace(image->colorSpace());
    view.setColorTable(image->colorTable());
    const QStringList textKeys = image->textKeys();
    for(const QString &key : textKeys)
        view.setText(key, image->text(key));

    // All metadata setters above must retain the borrowed pixels. Refuse to
    // publish if a Qt implementation ever detaches while applying metadata.
    if(view.constBits() != image->constBits())
        return {};
    return std::make_shared<const QImage>(std::move(view));
}

bool interrupted(const std::shared_ptr<AnimationOutputBudget> &budget, quint64 revision) {
    return budget->stopped.load(std::memory_order_acquire) ||
           budget->revision.load(std::memory_order_acquire) != revision;
}

bool canFit(const AnimationOutputBudget &budget, qsizetype bytes) {
    return bytes >= 0 && bytes <= budget.byteLimit && budget.liveBytes <= budget.byteLimit - bytes;
}

bool reserveOutput(const std::shared_ptr<AnimationOutputBudget> &budget, qsizetype bytes, quint64 revision) {
    std::unique_lock<std::mutex> lock(budget->mutex);
    if(interrupted(budget, revision)) {
        budget->waitingForCapacity = false;
        return false;
    }
    if(bytes <= 0 || bytes > budget->byteLimit || budget->displayBytes > budget->byteLimit - bytes) {
        // Waiting cannot help if the current display alone consumes too much:
        // the GUI would be waiting for its own displayed pixels to disappear.
        budget->waitingForCapacity = false;
        return false;
    }

    // One decoder operation may replay many frames. Reuse its existing
    // reservation, growing only if a later frame has a larger bound.
    const qsizetype target = std::max(budget->reservedBytes, bytes);
    if(target > budget->byteLimit || budget->displayBytes > budget->byteLimit - target) {
        budget->waitingForCapacity = false;
        return false;
    }
    if(!canFit(*budget, target)) {
        budget->waitingForCapacity = true;
        budget->changed.wait(lock, [&] {
            return interrupted(budget, revision) || budget->displayBytes > budget->byteLimit - target ||
                   canFit(*budget, target);
        });
        budget->waitingForCapacity = false;
    }
    if(interrupted(budget, revision) || budget->displayBytes > budget->byteLimit - target)
        return false;

    budget->reservedBytes = target;
    return true;
}

void releaseReservation(const std::shared_ptr<AnimationOutputBudget> &budget) {
    std::lock_guard<std::mutex> lock(budget->mutex);
    budget->reservedBytes = 0;
    budget->waitingForCapacity = false;
    budget->changed.notify_all();
}

CommitResult commitReservation(const std::shared_ptr<AnimationOutputBudget> &budget, qsizetype actualBytes,
                               quint64 revision, const std::shared_ptr<BudgetCredit> &credit) {
    std::lock_guard<std::mutex> lock(budget->mutex);
    if(actualBytes <= 0 || actualBytes > budget->reservedBytes || actualBytes > budget->byteLimit ||
       budget->liveBytes > budget->byteLimit - actualBytes) {
        budget->reservedBytes = 0;
        budget->waitingForCapacity = false;
        budget->changed.notify_all();
        return CommitResult::invalid;
    }

    budget->liveBytes += actualBytes;
    credit->bytes = actualBytes;
    budget->reservedBytes = 0;
    budget->waitingForCapacity = false;
    budget->changed.notify_all();
    // Even a superseded decode must remain charged until its local output image
    // is destroyed below; otherwise display reservations could reuse its bytes.
    return interrupted(budget, revision) ? CommitResult::interrupted : CommitResult::committed;
}

void notifyBudget(const std::shared_ptr<AnimationOutputBudget> &budget) {
    std::lock_guard<std::mutex> lock(budget->mutex);
    budget->waitingForCapacity = false;
    budget->changed.notify_all();
}

// Called with state->mutex held. Posting while holding this lock pairs with
// stop(): the QObject remains alive until its destructor has cleared receiver.
// The event holds only a weak state and no image/source payload.
void wakeGuiLocked(const std::shared_ptr<AnimationPlaybackState> &state) {
    if(!state->receiver || state->stopped || state->notificationPending)
        return;
    state->notificationPending = true;
    ++state->notifications;
    AnimationSession *receiver = state->receiver;
    QMetaObject::invokeMethod(
        receiver,
        [weak = std::weak_ptr<AnimationPlaybackState>(state), receiver] {
            const auto live = weak.lock();
            if(!live)
                return;
            {
                std::lock_guard<std::mutex> lock(live->mutex);
                live->notificationPending = false;
                if(live->stopped)
                    return;
            }
            emit receiver->framesAvailable();
        },
        Qt::QueuedConnection);
}

bool accountPixels(const std::shared_ptr<AnimationOutputBudget> &budget, std::shared_ptr<const QImage> &image,
                   quint64 revision, QString &accountingError) {
    const qsizetype actualBytes = image->sizeInBytes();
    auto credit = std::make_shared<BudgetCredit>(budget);
    auto tracked = trackedImage(image, credit);
    if(!tracked) {
        releaseReservation(budget);
        accountingError = QStringLiteral("Cannot retain animation frame output buffer");
        return false;
    }
    image = std::move(tracked);
    const CommitResult committed = commitReservation(budget, actualBytes, revision, credit);
    if(committed == CommitResult::invalid)
        accountingError = QStringLiteral("Animation frame exceeds its reserved playback buffer budget");
    return committed == CommitResult::committed;
}

State create(AnimationSession &receiver, const std::shared_ptr<const AnimationSource> &source, qsizetype byteLimit) {
    static std::atomic<quint64> nextGeneration{0};
    auto state = std::make_shared<AnimationPlaybackState>();
    state->budget = std::make_shared<AnimationOutputBudget>(byteLimit);
    state->source = source;
    state->receiver = &receiver;
    state->generation = ++nextGeneration;
    state->ended = source && source->frameCount == 1;
    if(!source || !source->firstFrame || source->firstFrame->isNull()) {
        state->error = QStringLiteral("Animation source has no first frame");
        state->stopped = true;
        state->budget->stopped.store(true, std::memory_order_release);
    }
    return state;
}

quint64 generation(const State &state) {
    return state->generation;
}

quint64 revision(const State &state) {
    std::lock_guard<std::mutex> lock(state->mutex);
    return state->revision;
}

void requestNext(const State &state) {
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if(state->stopped)
            return;
        state->demand = true;
    }
    state->changed.notify_one();
}

bool seek(const State &state, int index, int frameCount) {
    std::optional<AnimationFrame> discardedFrame;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if(state->stopped || index < 0 || (frameCount > 0 && index >= frameCount))
            return false;
        ++state->revision;
        state->budget->revision.store(state->revision, std::memory_order_release);
        state->seekIndex = index;
        discardedFrame.swap(state->frame);
        state->ended = false;
        state->error.clear();
        state->demand = false;
    }
    discardedFrame.reset();
    notifyBudget(state->budget);
    state->changed.notify_one();
    return true;
}

std::optional<AnimationFrame> takeFrame(const State &state, std::shared_ptr<void> *deliveryGuard) {
    // Releasing a previous delivery may lock this state, so do it before locking.
    if(deliveryGuard)
        deliveryGuard->reset();
    std::optional<AnimationFrame> frame;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if(state->stopped || !state->frame)
            return std::nullopt;
        if(deliveryGuard) {
            *deliveryGuard = std::make_shared<FrameDeliveryGuard>(state);
            ++state->deliveryHolds;
        }
        frame = std::move(state->frame);
        state->frame.reset();
    }
    // Taking a frame creates no demand. Pending work resumes after display
    // admission when a delivery guard was requested, or immediately otherwise.
    state->changed.notify_one();
    return frame;
}

std::shared_ptr<void> reserveDisplay(const State &state, qsizetype bytes) {
    return reserveDisplayOutput(state->budget, bytes);
}

bool atEnd(const State &state) {
    std::lock_guard<std::mutex> lock(state->mutex);
    return state->ended;
}

QString error(const State &state) {
    std::lock_guard<std::mutex> lock(state->mutex);
    return state->error;
}

AnimationBufferStats bufferStats(const State &state, const std::shared_ptr<const AnimationSource> &source) {
    std::lock_guard<std::mutex> stateLock(state->mutex);
    std::lock_guard<std::mutex> budgetLock(state->budget->mutex);
    AnimationBufferStats stats;
    stats.inputBytes = source ? source->bytes.size() : 0;
    stats.firstFrameBytes = source && source->firstFrame ? source->firstFrame->sizeInBytes() : 0;
    stats.queuedBytes = state->frame && state->frame->image ? state->frame->image->sizeInBytes() : 0;
    stats.reservedBytes = state->budget->reservedBytes;
    stats.liveBytes = state->budget->liveBytes;
    stats.displayBytes = state->budget->displayBytes;
    stats.byteLimit = state->budget->byteLimit;
    stats.waitingForCapacity = state->budget->waitingForCapacity;
    stats.queuedFrames = state->frame ? 1 : 0;
    stats.notifications = state->notifications;
    stats.decoding = state->decoding;
    return stats;
}

void stop(const State &state) {
    std::optional<AnimationFrame> discardedFrame;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->receiver = nullptr;
        state->stopped = true;
        state->budget->stopped.store(true, std::memory_order_release);
        discardedFrame.swap(state->frame);
        state->source.reset();
        state->seekIndex.reset();
        state->demand = false;
    }
    discardedFrame.reset();
    releaseReservation(state->budget);
    state->changed.notify_all();
}
} // namespace Playback
