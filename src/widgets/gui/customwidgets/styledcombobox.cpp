#include "styledcombobox.h"

#include <utility>

import impulse.painting;

StyledComboBox::StyledComboBox(QWidget *parent) : QComboBox(parent) {
    m_dpr = this->devicePixelRatioF();
    // `settings` outlives every widget, so the connection has to be bound to
    // this widget: the four-argument form disconnects it when `this` dies.
    connect(settings, &Settings::settingsChanged, this, [this]() {
        PixmapUtils::recolor(this->m_downArrow, settings->colorScheme().icons);
    });
}

void StyledComboBox::setIconPath(QString path) {
    m_downArrow = PixmapUtils::loadIcon(std::move(path), m_dpr);
    PixmapUtils::recolor(m_downArrow, settings->colorScheme().icons);
    update();
}

void StyledComboBox::paintEvent(QPaintEvent *e) {
    QComboBox::paintEvent(e);
    QPainter p(this);
    QPointF pos(0, 0);

    const qreal ratio = m_downArrow.devicePixelRatioF();
    if(ratio != 1.0) {
        pos = QPointF(width() - 8 - m_downArrow.width() / ratio, height() / 2 - m_downArrow.height() / (2 * ratio));
    } else {
        pos = QPointF(width() - m_downArrow.width() - 8, (height() - m_downArrow.height()) / 2);
    }
    p.drawPixmap(pos, m_downArrow);
}

// The input-routing combo gives up every key with ignore() and lets the
// parent chain answer (in the crop panel that ends at the crop workflow).
// For that contract to survive QShortcutMap, every override must be claimed —
// an unclaimed key would fire its global action and never reach the chain.
bool StyledComboBox::event(QEvent *event) {
    if(event->type() == QEvent::ShortcutOverride)
        event->accept();
    return QComboBox::event(event);
}

void StyledComboBox::keyPressEvent(QKeyEvent *event) {
    event->ignore();
}
