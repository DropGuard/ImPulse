#pragma once
#include <QWheelEvent>

// What sent a wheel event, read from what the event carries, the same way on
// every platform. A scroll phase (Wayland, macOS) means a touchpad. Without
// one, whole wheel notches (multiples of 120) are a mouse wheel and anything
// finer (precision touchpads on Windows, smooth scrolling on X11) a touchpad.
// The pixel delta decides only when there is no angle at all: a mouse wheel
// under libinput >= 1.19 carries a pixel delta too.
inline bool isTouchpadScroll(const QWheelEvent &event) {
    if(event.phase() != Qt::NoScrollPhase)
        return true;
    const QPoint angle = event.angleDelta();
    if(angle.isNull())
        return !event.pixelDelta().isNull();
    return angle.x() % 120 != 0 || angle.y() % 120 != 0;
}
