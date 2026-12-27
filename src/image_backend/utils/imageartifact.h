#pragma once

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

using ImageArtifactPtr = std::shared_ptr<const ImageArtifact>;
