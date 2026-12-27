module;
#include "qtvaluefwd.h"
#include "playbackfwd.h"
#include <QtContainerFwd>
#include <memory>
#include <optional>

export module impulse.playback;

export {
    namespace Playback {
    using State = std::shared_ptr<AnimationPlaybackState>;
    State create(AnimationSession &receiver, const std::shared_ptr<const AnimationSource> &source, qsizetype byteLimit);
    std::unique_ptr<PoolJob> makeJob(const State &state);
    quint64 generation(const State &state);
    quint64 revision(const State &state);
    void requestNext(const State &state);
    bool seek(const State &state, int index, int frameCount);
    std::optional<AnimationFrame> takeFrame(const State &state, std::shared_ptr<void> *deliveryGuard);
    std::shared_ptr<void> reserveDisplay(const State &state, qsizetype bytes);
    bool atEnd(const State &state);
    QString error(const State &state);
    AnimationBufferStats bufferStats(const State &state, const std::shared_ptr<const AnimationSource> &source);
    void stop(const State &state);
    }
}

// Shared by the serial job and mailbox implementation only.
namespace Playback {
bool interrupted(const std::shared_ptr<AnimationOutputBudget> &budget, quint64 revision);
bool reserveOutput(const std::shared_ptr<AnimationOutputBudget> &budget, qsizetype bytes, quint64 revision);
void releaseReservation(const std::shared_ptr<AnimationOutputBudget> &budget);
bool accountPixels(const std::shared_ptr<AnimationOutputBudget> &budget, std::shared_ptr<const QImage> &image,
                   quint64 revision, QString &error);
void wakeGuiLocked(const State &state);
}
