#include <QKeyEvent>
#include "keysequenceedit.h"

import impulse.input;

KeySequenceEdit::KeySequenceEdit(QWidget *parent) : QPushButton(parent), m_sequence("") {
    setFocusPolicy(Qt::StrongFocus); // the capture device must be focusable on every style
    QPushButton::setText(tr("[Enter sequence]"));
}

const QString &KeySequenceEdit::sequence() {
    return m_sequence;
}

void KeySequenceEdit::setText(const QString &text) {
    m_sequence = text;
    QPushButton::setText(m_sequence);
}

// The capture device: it must see every raw key, including the ones the
// global table binds (F, Ctrl+O, ...). Claiming every ShortcutOverride
// delivers them here instead of to QShortcutMap. StrongFocus, because the
// style-derived default for a QPushButton can be NoFocus.
bool KeySequenceEdit::event(QEvent *e) {
    if(e->type() == QEvent::ShortcutOverride)
        e->accept();
    return QPushButton::event(e);
}

void KeySequenceEdit::keyPressEvent(QKeyEvent *e) {
    if(dialogKey(e) == DialogKey::Cancel) {
        e->ignore(); // let QDialog cancel the edit
        return;
    }
    processEvent(e);
}

void KeySequenceEdit::mousePressEvent(QMouseEvent *e) {
    m_doubleClick = false;
    processEvent(e);
}

void KeySequenceEdit::mouseDoubleClickEvent(QMouseEvent *e) {
    m_doubleClick = true;
    processEvent(e);
}

void KeySequenceEdit::mouseReleaseEvent(QMouseEvent *e) {
    if(!m_doubleClick)
        processEvent(e);
}

void KeySequenceEdit::wheelEvent(QWheelEvent *e) {
    processEvent(e);
}

void KeySequenceEdit::processEvent(QEvent *e) {
    QInputEvent *inputEvent = dynamic_cast<QInputEvent *>(e);
    if(!inputEvent)
        return;
    QString tmp = ShortcutBuilder::fromEvent(inputEvent);
    if(!tmp.isEmpty()) {
        m_sequence = tmp;
        this->setText(m_sequence);
        emit edited();
    }
}
