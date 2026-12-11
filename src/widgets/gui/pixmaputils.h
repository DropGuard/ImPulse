#pragma once

#include <QColor>
#include <QPixmap>

// Paint-device operations belong to the GUI thread and widgets layer.
namespace PixmapUtils {
void recolor(QPixmap &pixmap, QColor color);
}
