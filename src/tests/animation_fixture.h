#pragma once

#include <QByteArray>

namespace testimage {

// Two opaque 2x2 frames, red then blue, each lasting 100 ms.
inline QByteArray twoFrameGif() {
    return QByteArray::fromBase64("R0lGODlhAgACAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQACgAAACw"
                                  "AAAAAAgACAAAIBgABCAQQEAAh+QQBCgABACwAAAAAAgACAIEAAP8AAAAAAAAAAAAIBgABCAQ"
                                  "QEAA7");
}

} // namespace testimage
