module;
#include "qtvaluefwd.h"
#include <QtContainerFwd>

export module impulse.input;

export {
    // Panels own both forms of Return and Escape, including modified chords.
    // Only the bare keys confirm or cancel. Qt marks keypad Enter as modified.
    enum class DialogKey {
        Other,
        Confirm,
        Cancel,
        Modified
    };
    DialogKey dialogKey(const QKeyEvent *event);
    bool isTouchpadScroll(const QWheelEvent &event);
    QKeyCombination normalizedKey(QKeyCombination key);

    namespace ShortcutBuilder {
    QString fromEvent(QInputEvent *event);
    }

    const QMap<quint32, QString> &nativeKeyNames();
    bool isPointerToken(const QString &token);
    QString canonicalToken(const QString &token);
    // Both main-row Return and keypad Enter claim the same binding.
    QList<QKeySequence> sequencesForToken(const QString &token);
}

// Capture and parsing must use exactly the same ordered modifier vocabulary.
const QMap<QString, Qt::KeyboardModifier> &modifierNames();
