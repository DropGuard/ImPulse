#pragma once

#include "animationdecoder.h"
#include "components/animationruntime.h"
#include "components/workerpool/workerpool.h"

#include <QString>
#include <functional>
#include <memory>
#include <optional>

// Pool-lane worker for one AnimationSession. It owns the decoder, observes
// budget/revision/cancellation state and publishes one frame per demand.
class AnimationJob final : public PoolJob {
  public:
    explicit AnimationJob(std::shared_ptr<AnimationPlaybackState> state);

    void run() override;

  protected:
    void onCancelLocked() override;

  private:
    enum class PublishOutcome {
        Continue,
        Reposition,
        Stop
    };

    bool waitForWork(std::optional<int> &seek, quint64 &revision, quint64 &activeRevision);
    AnimationDecodeResult decodeRequest(AnimationDecoder &decoder, std::optional<int> seek, bool &positioned,
                                        const std::function<bool()> &isInterrupted);
    void accountFrame(AnimationDecodeResult &result, quint64 revision, bool &frameAccounted, QString &accountingError);
    PublishOutcome publishResult(AnimationDecodeResult &result, quint64 revision, bool frameAccounted,
                                 QString &accountingError, bool &positioned);

    std::shared_ptr<AnimationPlaybackState> m_state;
};
