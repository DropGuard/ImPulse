#pragma once

#include <QImage>
#include "imageartifact.h"

// Synchronous PNG output primitives.
class PngOutput final {
  public:
    using Artifact = ImageArtifactPtr;

    // Last consumer release removes the file, including unpublished outputs.
    static Artifact temporaryPng(const QImage &pixels, const QString &directory, int quality);
    // Refuse existing entries (including links), clear the Description field,
    // and keep the published file after the last artifact release.
    static Artifact newPng(const QImage &pixels, const QString &destination);
};
