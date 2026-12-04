#pragma once

#include "animation/animationtypes.h"
#include <QString>
#include <functional>
#include <memory>
#include <optional>

struct AnimationDecodeResult {
    std::optional<AnimationFrame> frame;
    bool endOfStream = false;
    QString error;
};

// Synchronous, single-caller decoder over a byte-array value snapshot. Construct,
// use and destroy it on the same thread. Construction performs no codec calls;
// reading, seeking or querying metadata initializes it on demand. Cancellation is
// observed between codec calls, including initialization; a codec call itself
// cannot be preempted. An interrupted operation returns an empty result (no frame,
// EOF or error), and may have advanced the cursor. A later read or seek can resume.
class AnimationDecoder final {
  public:
    // Negative is unlimited. A finite limit preflights every frame, including
    // seek replay, from codec metadata and GIF's logical screen header. Unknown
    // formats use the largest QImage depth, which can reject frames whose actual
    // output would fit. Unavailable dimensions fail. Codec-private scratch and
    // backing stores are not counted.
    // Called with a conservative byte bound before every possible output read,
    // including replay. It may wait for capacity, and returns false to reject
    // allocation. The interruption callback is checked again after it returns.
    using ReserveOutput = std::function<bool(qsizetype)>;
    explicit AnimationDecoder(const AnimationSource &source, qsizetype maxFrameBytes = -1,
                              ReserveOutput reserveOutput = {});
    ~AnimationDecoder();
    AnimationDecoder(const AnimationDecoder &) = delete;
    AnimationDecoder &operator=(const AnimationDecoder &) = delete;

    AnimationDecodeResult readNext(const std::function<bool()> &interrupted = {});
    AnimationDecodeResult seek(int index, const std::function<bool()> &interrupted = {});
    // Explicit metadata demand is synchronous and has no cancellation callback.
    int frameCount() const;
    int loopCount() const;

  private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
