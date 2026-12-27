#pragma once
#include <QImage>

// What a cache hit yields. The image is the stored bucket thumbnail — aspect
// preserved, never cropped — because a cropped thumbnail is not shareable: the
// freedesktop store is read by file managers that would display a square crop
// as if it were the whole picture. Cropping is a display decision and happens
// after the read.
struct CachedThumbnail {
    QImage image;
    QSize originalSize; // Thumb::Image::Width/Height; empty when the writer did not record them
    bool animated = false;
    bool video = false;
};
