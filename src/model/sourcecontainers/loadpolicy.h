#pragma once

#include <QMultiMap>
#include <QString>
#include <QSize>

// The environment a decode or classification runs in, captured on the UI
// thread at the moment the request was made and carried to the worker.
// Replaces off-thread reads of the settings global (R4): pool threads receive
// values, they do not reach for ambient state. This header exposes only the
// value; settings/display capture belongs to the request dispatch layer.
struct LoadPolicy {
    bool jxlAnimation = false;
    bool videoPlayback = false;
    QMultiMap<QByteArray, QByteArray> videoFormats;
    QString mpvBinary;
    QString tmpDir;
    qreal devicePixelRatio = 1.0;
    QSize scaledDecodeSize;
};
