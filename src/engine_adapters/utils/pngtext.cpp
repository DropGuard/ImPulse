#include "pngtext.h"

#include "qimgv_engine.h"

namespace {
extern "C" void collectPngText(void *opaque, const uint8_t *key, size_t keyLength, const uint8_t *value,
                               size_t valueLength) {
    auto *values = static_cast<QHash<QString, QString> *>(opaque);
    values->insert(QString::fromLatin1(reinterpret_cast<const char *>(key), int(keyLength)),
                   QString::fromUtf8(reinterpret_cast<const char *>(value), int(valueLength)));
}

} // namespace

QHash<QString, QString> pngTextKeys(const QString &path) {
    QHash<QString, QString> keys;
    const QByteArray encoded = path.toUtf8();
    // Rust owns chunk framing and decompression. The callback is synchronous;
    // its borrowed spans never escape this call, so the C++ store owns only the
    // converted QString values.
    (void)qimgv_png_text_keys(encoded.constData(), &collectPngText, &keys);
    return keys;
}
