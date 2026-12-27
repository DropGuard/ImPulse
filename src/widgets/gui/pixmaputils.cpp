module;
#include <QPixmap>
#include <utility>
#include <limits>

#include <QPainter>

module impulse.painting;

QString PixmapUtils::iconPath(QString path, qreal deviceRatio) {
    if(deviceRatio >= 1.0 + 0.001)
        path.replace(".", "@2x.");
    return path;
}

QPixmap PixmapUtils::loadIcon(QString path, qreal deviceRatio) {
    QPixmap pixmap(iconPath(std::move(path), deviceRatio));
    if(deviceRatio < 1.0 + 0.001)
        return pixmap;
    pixmap.setDevicePixelRatio(deviceRatio >= 2.0 - 0.001 ? deviceRatio : 2.0);
    return pixmap;
}

QPointF PixmapUtils::centeredPosition(const QPixmap &pixmap, const QRect &area) {
    const QPoint center(area.left() + area.width() / 2, area.top() + area.height() / 2);
    const qreal ratio = pixmap.devicePixelRatioF();
    // Preserve integer placement at 1x and fractional offsets at high DPI.
    if(ratio == 1.0)
        return center - QPoint(pixmap.width() / 2, pixmap.height() / 2);
    return center - QPointF(pixmap.width() / (2 * ratio), pixmap.height() / (2 * ratio));
}

void PixmapUtils::recolor(QPixmap &pixmap, QColor color) {
    QPainter p(&pixmap);
    p.setCompositionMode(QPainter::CompositionMode_SourceIn);
    p.setBrush(color);
    p.setPen(color);
    p.drawRect(pixmap.rect());
}

qsizetype PixmapUtils::displayPixelBytes(int width, int height, int sourceDepth, int deviceDepth) {
    const qint64 depth = qMax(32, qMax(sourceDepth, deviceDepth));
    const qint64 stride = ((static_cast<qint64>(width) * depth + 31) / 32) * 4;
    if(width <= 0 || height <= 0 || stride > std::numeric_limits<qsizetype>::max() / height)
        return -1;
    return static_cast<qsizetype>(stride * height);
}
