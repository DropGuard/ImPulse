module;
#include <QtContainerFwd>
#include "pngfwd.h"

export module impulse.pngoutput;

export {
    namespace PngEncoding {
    bool temporary(QTemporaryFile &output, const QImage &pixels, const QString &directory, int quality);
    bool publish(const QImage &pixels, const QString &destination);
    }
}
