#pragma once

#include <QImage>
#include <QString>
#include <memory>

// A successful output owns its temporary file until its last consumer releases
// it. Permanent exports keep their file when the receipt is discarded.
class ImageArtifact final {
  public:
    ~ImageArtifact();
    ImageArtifact(const ImageArtifact &) = delete;
    ImageArtifact &operator=(const ImageArtifact &) = delete;
    const QString &path() const;

  private:
    friend class PngOutput;
    ImageArtifact(QString path, bool temporary);
    const QString m_path;
    const bool m_temporary;
};

// Synchronous output primitives: no scheduling, Settings or draft-store owner.
class PngOutput final {
  public:
    using Artifact = std::shared_ptr<const ImageArtifact>;

    // Last consumer release removes the file, including unpublished outputs.
    static Artifact temporaryPng(const QImage &pixels, const QString &directory, int quality);
    // Refuse existing entries (including links), strip recovery Description,
    // and keep the published file after the last artifact release.
    // Draft replacement and recovery metadata remain EditDraftStore's job.
    static Artifact newPng(const QImage &pixels, const QString &destination);
};
