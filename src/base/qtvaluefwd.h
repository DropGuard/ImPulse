#pragma once

#include <QtCore/qnamespace.h>

// Keep these declarations in Qt's global module, without serializing the
// event hierarchy and its container implementations into a BMI.
QT_BEGIN_NAMESPACE
class QVersionNumber;
class QColor;
class QPixmap;
class QImage;
class QSize;
class QFileInfo;
class QProcess;
class QUrl;
class QRect;
class QRectF;
class QPointF;
class QInputEvent;
class QKeyEvent;
class QWheelEvent;
class QKeySequence;
QT_END_NAMESPACE
