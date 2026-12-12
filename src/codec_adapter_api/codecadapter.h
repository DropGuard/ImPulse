#pragma once
#include <QByteArray>
#include <QImage>
#include <QMap>
#include <QString>
#include <memory>
#include <optional>

// Third-party objects never escape this API. Optional metadata failure keeps
// the original pixels/tags; recoverable codec errors retain their diagnostics.
namespace CodecAdapter {
[[nodiscard]] bool supports(QImage::Format format) noexcept;
enum class Filter {
    Linear,
    Cubic
};
[[nodiscard]] QMap<QString, QString> exifTags(const QByteArray &bytes) noexcept;
[[nodiscard]] std::optional<QByteArray> carryMetadata(const QByteArray &source, const QByteArray &pixels,
                                                      bool resetOrientation) noexcept;
[[nodiscard]] std::unique_ptr<QImage> scaled(const std::shared_ptr<const QImage> &source, QSize size, Filter filter,
                                             int sharpen) noexcept;
}
