#pragma once

#include "animation/animationtypes.h"

#include <QImage>
#include <QString>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>

class AnimationSession;

struct AnimationOutputBudget {
    explicit AnimationOutputBudget(qsizetype limit);

    std::mutex mutex;
    std::condition_variable changed;
    const qsizetype byteLimit;
    qsizetype liveBytes = 0;
    qsizetype displayBytes = 0;
    qsizetype reservedBytes = 0;
    bool waitingForCapacity = false;
    // Mutated while the playback mutex is held. Waiters inspect them only while
    // holding mutex, and every change is paired with a notification under it.
    std::atomic<quint64> revision{0};
    std::atomic_bool stopped{false};
};

struct AnimationPlaybackState {
    // Stops publication and wakes both mailbox and capacity waiters. Frames
    // are released after unlocking because their cleanup takes the budget lock.
    void stop();

    std::mutex mutex;
    std::condition_variable changed;
    std::shared_ptr<const AnimationSource> source;
    std::shared_ptr<AnimationOutputBudget> budget;
    AnimationSession *receiver = nullptr; // protected by mutex; stop clears before QObject destruction
    std::optional<AnimationFrame> frame;
    std::optional<int> seekIndex;
    quint64 generation = 0;
    quint64 revision = 0;
    quint64 notifications = 0;
    qsizetype deliveryHolds = 0;
    bool demand = false;
    bool stopped = false;
    bool ended = false;
    bool decoding = false;
    bool notificationPending = false;
    QString error;
};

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

std::shared_ptr<const QImage> trackedImage(const std::shared_ptr<const QImage> &image,
                                           const std::shared_ptr<BudgetCredit> &credit);
bool interrupted(const std::shared_ptr<AnimationOutputBudget> &budget, quint64 revision);
bool reserveOutput(const std::shared_ptr<AnimationOutputBudget> &budget, qsizetype bytes, quint64 revision);
std::shared_ptr<void> reserveDisplayOutput(const std::shared_ptr<AnimationOutputBudget> &budget, qsizetype bytes);
void releaseReservation(const std::shared_ptr<AnimationOutputBudget> &budget);
CommitResult commitReservation(const std::shared_ptr<AnimationOutputBudget> &budget, qsizetype actualBytes,
                               quint64 revision, const std::shared_ptr<BudgetCredit> &credit);
void notifyBudget(const std::shared_ptr<AnimationOutputBudget> &budget);
void wakeGuiLocked(const std::shared_ptr<AnimationPlaybackState> &state);
