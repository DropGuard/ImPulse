module;
#include "qtvaluefwd.h"
#include "customwidgets/cellconfig.h"
#include <QtContainerFwd>

export module impulse.painting;

export {
    // Paint-device operations belong to the GUI thread and widgets layer.
    namespace PixmapUtils {
    QString iconPath(QString path, qreal deviceRatio);
    QPixmap loadIcon(QString path, qreal deviceRatio);
    QPointF centeredPosition(const QPixmap &pixmap, const QRect &area);
    void recolor(QPixmap &pixmap, QColor color);
    qsizetype displayPixelBytes(int width, int height, int sourceDepth, int deviceDepth);
    }

    namespace ThumbnailLayout {
    inline constexpr int LabelSpacing = 9;
    QSize cellSize(const CellConfig &config, int textHeight);
    QRect drawRect(QSize size, const CellConfig &config, int textHeight, int width, int height);
    QRectF background(const CellConfig &config, int width, int height, bool hasPixels, const QRect &drawRect);
    }
}
