#pragma once
#include "documentsource.h"
#include "image.h"
#include <QByteArray>

class ImageStatic : public Image {
  public:
    static std::shared_ptr<ImageStatic> create(DocumentInfo info, const QByteArray &sourceBytes,
                                               std::shared_ptr<const QImage> pixels, QSize originalSize, bool scaled);
    // Identifies the encoded bytes behind the original pixels, including
    // scaled previews. Edited copies retain that same source version.
    const QByteArray &sourceDigest() const {
        return m_sourceDigest;
    }
    bool isScaledResult() const override {
        return !m_previewBytes.isEmpty();
    }
    // A preview cannot supply full-size pixels itself. Keep its encoded
    // input shared until the preview is replaced, including during an edit.
    DocumentSource previewSource() const {
        return {m_docInfo.fileInfo, m_previewBytes};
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

  private:
    ImageStatic(DocumentInfo info, const QByteArray &sourceBytes, std::shared_ptr<const QImage> pixels,
                QSize originalSize, bool scaled);
    ImageStatic(const ImageStatic &source, const QString &path, std::shared_ptr<const QImage> pixels);
    QByteArray m_sourceDigest;
    QByteArray m_previewBytes;
    QSize m_originalSize;
    std::shared_ptr<const QImage> m_image, m_imageEdited;
    std::shared_ptr<const QImage> m_display; // displayImage() of m_image
};
