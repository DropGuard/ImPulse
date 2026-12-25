#pragma once

#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QDebug>
#include "utils/inputmap.h"

// Panels own both forms of Return and Escape, including modified chords.
// Only the bare keys confirm or cancel. Qt marks keypad Enter as modified.
enum class DialogKey {
    Other,
    Confirm,
    Cancel,
    Modified
};
DialogKey dialogKey(const QKeyEvent *event);
QKeyCombination normalizedKey(QKeyCombination key);

class ShortcutBuilder {
  public:
    static QString fromEvent(QInputEvent *event);

  private:
    static QString processWheelEvent(QWheelEvent *event);
    static QString processMouseEvent(QMouseEvent *event);
    static QString processKeyEvent(QKeyEvent *event);
    static QString modifierKeys(QInputEvent *event);
    static bool isModifier(Qt::Key key);
    static QString fromEventText(QKeyEvent *event);
    static QString fromEventNativeScanCode(QKeyEvent *event);
};
