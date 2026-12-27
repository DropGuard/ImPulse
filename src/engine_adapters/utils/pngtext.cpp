module;
#include "callbackboundary.h"
#include <QHash>
#include <QString>
#include "engineoperations.h"

module impulse.media;

namespace {
void collectPngText(void *opaque, EngineSeam::Bytes key, EngineSeam::Bytes value) noexcept {
    CallbackBoundary::invoke([&] {
        auto *values = static_cast<QHash<QString, QString> *>(opaque);
        values->insert(QString::fromLatin1(reinterpret_cast<const char *>(key.data), qsizetype(key.size)),
                       QString::fromUtf8(reinterpret_cast<const char *>(value.data), qsizetype(value.size)));
    });
}
}

QHash<QString, QString> pngTextKeys(const QString &path) noexcept try {
    QHash<QString, QString> keys;
    const QByteArray encoded = path.toUtf8();
    // The seam never retains borrowed spans or the sink. All allocating value
    // conversion and cleanup stays on this EH-enabled side of the call.
    const auto status = EngineSeam::pngText(encoded.constData(), {&collectPngText, &keys});
    if(!status.ok())
        qWarning("PNG text read failed: %s", status.detail ? status.detail : "unknown engine error");
    return keys;
} catch(...) {
    qFatal("PNG text value conversion failed");
}
