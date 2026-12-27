module;
#include <QtContainerFwd>
#include "pngfwd.h"
#include <optional>

export module impulse.pngoutput;

export {
    namespace PngEncoding {
    bool temporary(QTemporaryFile &output, const QImage &pixels, const QString &directory, int quality);
    bool publish(const QImage &pixels, const QString &destination);
    bool writeDraft(QIODevice &output, const QString &sourcePath, const QImage &pixels);
    std::optional<QString> draftSource(QByteArray bytes);
    }
}
