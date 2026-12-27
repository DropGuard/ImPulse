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
    explicit AnimationOutputBudget(qsizetype limit) : byteLimit(qMax<qsizetype>(0, limit)) {
    }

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
