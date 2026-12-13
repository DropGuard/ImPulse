#pragma once
#include <QByteArray>
#include <QMap>
#include <QString>
#include <optional>

// Third-party objects never escape this API. Optional metadata failure keeps
// the original pixels/tags; recoverable codec errors retain their diagnostics.
namespace CodecAdapter {
[[nodiscard]] QMap<QString, QString> exifTags(const QByteArray &bytes) noexcept;
[[nodiscard]] std::optional<QByteArray> carryMetadata(const QByteArray &source, const QByteArray &pixels,
                                                      bool resetOrientation) noexcept;
}
