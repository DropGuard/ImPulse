#pragma once
#include "image.h"

class ImageStatic : public Image {
  public:
    static std::shared_ptr<ImageStatic> create(DocumentInfo info, std::shared_ptr<const QImage> pixels,
                                               QSize originalSize, bool scaled);
    bool isScaledResult() const override {
        return m_scaledApplied;
    }

    std::shared_ptr<const QImage> getSourceImage();
    std::shared_ptr<const QImage> getImage() override;
    // what the view paints: the decoded pixels in a format QPixmap::fromImage
    // takes without converting (RGB32, or ARGB32_Premultiplied with alpha).
    // Prepared once at the end of the decode, so on the worker; the SAME
    // pointer as getImage() when the decode already produced such a format.
    // getImage() keeps the file's own format: Save As re-encodes from it, and
    // a palette PNG must not come back out as 32-bit color. An edited image
    // answers with its edited pixels, as before (computed on the pool: EditJob).
    std::shared_ptr<const QImage> displayImage();

    int height() override;
    int width() override;
    QSize size() override;
    QSize originalSize() override;

    std::shared_ptr<ImageStatic> editedCopy(const QString &path, std::shared_ptr<const QImage> pixels) const;
    bool setEditedImage(std::unique_ptr<const QImage> imageEditedNew);
    bool discardEditedImage();

    bool save(const QString &destPath, int jpegQuality);

  private:
    ImageStatic(DocumentInfo info, std::shared_ptr<const QImage> pixels, QSize originalSize, bool scaled);
    ImageStatic(const ImageStatic &source, const QString &path, std::shared_ptr<const QImage> pixels);
    bool m_scaledApplied = false;
    QSize m_originalSize;
    std::shared_ptr<const QImage> m_image, m_imageEdited;
    std::shared_ptr<const QImage> m_display; // displayImage() of m_image
};
