#pragma once

#include <QImage>
#include "imageartifact.h"

// Synchronous output primitives: no scheduling, Settings or draft-store owner.
class PngOutput final {
  public:
    using Artifact = ImageArtifactPtr;

    // Last consumer release removes the file, including unpublished outputs.
    static Artifact temporaryPng(const QImage &pixels, const QString &directory, int quality);
    // Refuse existing entries (including links), strip recovery Description,
    // and keep the published file after the last artifact release.
    // Draft replacement and recovery metadata remain EditDraftStore's job.
    static Artifact newPng(const QImage &pixels, const QString &destination);
};
