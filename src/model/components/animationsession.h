#pragma once

#include "animation/animationtypes.h"
#include <QObject>
#include <memory>
#include <optional>

class WorkerPool;
struct AnimationPlaybackState;

// GUI-side handle to one playback generation. No codec or thread crosses this
// boundary. stop() closes the mailbox and wakes the pool lane without waiting.
class AnimationSession final : public QObject {
    Q_OBJECT
  public:
    struct BufferStats {
        qsizetype inputBytes = 0;
        qsizetype firstFrameBytes = 0;
        qsizetype queuedBytes = 0;
        qsizetype reservedBytes = 0;
        // Retained output pixels, including consumer-held images and displays.
        // queuedBytes and displayBytes are subsets of liveBytes.
        qsizetype liveBytes = 0;
        qsizetype displayBytes = 0;
        qsizetype byteLimit = 0;
        bool waitingForCapacity = false;
        int queuedFrames = 0;
        quint64 notifications = 0;
        bool decoding = false;
    };

    explicit AnimationSession(WorkerPool &pool, std::shared_ptr<const AnimationSource> source,
                              qsizetype byteLimit = 64 * 1024 * 1024);
    ~AnimationSession() override;
    const std::shared_ptr<const AnimationSource> &source() const;
    quint64 generation() const;
    quint64 revision() const;
    int frameCount() const;
    void requestNext();
    // Accepted asynchronously. Only the newest request may publish; false
    // means an invalid index or a session which has already been stopped.
    bool seek(int index);
    // Published frame pixels are externally backed; treat QImage values and
    // shallow copies as immutable, even though takeFrame() returns ownership.
    // A delivery guard defers further decoding until its final release, so a
    // display consumer can reserve its pixels before pending prefetch starts.
    // Release the frame's local pixels before releasing this guard.
    std::optional<AnimationFrame> takeFrame(std::shared_ptr<void> *deliveryGuard = nullptr);
    bool atEnd() const;
    QString error() const;
    BufferStats bufferStats() const;
    // Non-blocking display-capacity lease. bytes is the caller's conservative
    // pixel-buffer allocation estimate; an empty lease means the budget is full.
    std::shared_ptr<void> reserveDisplay(qsizetype bytes);
    void stop();

  signals:
    // One coalesced wake, carrying no pixels. The consumer pulls the mailbox.
    void framesAvailable();

  private:
    std::shared_ptr<AnimationPlaybackState> m_state;
    std::shared_ptr<const AnimationSource> m_source;
};
