#pragma once

#include <QByteArray>
#include <QImage>
#include <QtGlobal>
#include <memory>

// Shared across layers as immutable snapshots. A decoder owns its own cursor;
// neither the source nor a delivered frame carries a live codec or file handle.
struct AnimationSource {
    QByteArray bytes;
    QByteArray format;
    std::shared_ptr<const QImage> firstFrame;
    int firstDelayMs = 100;
    int frameCount = 0;
    int loopCount = 0;
};

struct AnimationFrame {
    std::shared_ptr<const QImage> image;
    int index = 0;
    int delayMs = 100;
    quint64 generation = 0;
    quint64 revision = 0;
    bool terminal = false;
};
