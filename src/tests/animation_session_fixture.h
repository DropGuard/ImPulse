#pragma once

#include "animation_fixture.h"
#include "components/animationsession.h"
#include <gtest/gtest.h>
#include <memory>
#include <utility>

namespace testimage {

inline std::shared_ptr<AnimationSource> twoFrameSource(int count = 2, int firstDelay = 100) {
    auto value = std::make_shared<AnimationSource>();
    value->bytes = twoFrameGif();
    value->format = "gif";
    auto first = std::make_shared<QImage>(2, 2, QImage::Format_ARGB32);
    first->fill(Qt::red);
    value->firstFrame = std::move(first);
    value->firstDelayMs = firstDelay;
    value->frameCount = count;
    return value;
}

inline void expectBudgetBound(const AnimationSession::BufferStats &stats) {
    EXPECT_GE(stats.liveBytes, 0);
    EXPECT_GE(stats.queuedBytes, 0);
    EXPECT_GE(stats.displayBytes, 0);
    EXPECT_GE(stats.reservedBytes, 0);
    EXPECT_LE(stats.queuedBytes, stats.liveBytes);
    EXPECT_LE(stats.displayBytes, stats.liveBytes);
    EXPECT_LE(stats.liveBytes + stats.reservedBytes, stats.byteLimit);
}

} // namespace testimage
