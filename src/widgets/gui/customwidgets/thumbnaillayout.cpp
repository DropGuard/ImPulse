module;
#include "cellconfig.h"
#include <QRect>

module impulse.painting;

namespace ThumbnailLayout {
QSize cellSize(const CellConfig &c, int textHeight) {
    int height = c.thumbnailSize + (c.padding + c.marginY) * 2;
    if(c.style != CellStyle::Simple)
        height += LabelSpacing + textHeight * 2;
    return QSize(c.thumbnailSize + (c.padding + c.marginX) * 2, height);
}

QRect drawRect(QSize size, const CellConfig &c, int textHeight, int w, int h) {
    const bool verticalFit = size.height() >= size.width();
    int top;
    if(c.style == CellStyle::Simple)
        top = (h - size.height()) / 2;
    else if(c.style == CellStyle::NormalCentered && !verticalFit)
        top = (h - size.height()) / 2 - textHeight;
    else
        top = c.padding + c.marginY + c.thumbnailSize - size.height();
    return QRect(QPoint((w - size.width()) / 2, top), size);
}

QRectF background(const CellConfig &c, int w, int h, bool hasPixels, const QRect &drawRect) {
    QRectF background = QRectF(0, 0, w, h).adjusted(c.marginX, c.marginY, -c.marginX, -c.marginY);
    // a wide thumbnail on its label: the background starts as far above the
    // thumbnail as it reaches beside it
    if(c.style == CellStyle::Normal && hasPixels && drawRect.height() < drawRect.width())
        background.setTop(qMax(drawRect.top() - drawRect.left() + c.marginX, c.marginY));
    return background;
}
} // namespace ThumbnailLayout
