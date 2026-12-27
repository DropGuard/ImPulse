#include "iconwidget.h"

import impulse.painting;

IconWidget::IconWidget(QWidget *parent) : QWidget(parent) {
    m_dpr = this->devicePixelRatioF();
    m_color = settings->colorScheme().icons;
    connect(settings, &Settings::settingsChanged, this, &IconWidget::onSettingsChanged);
}

void IconWidget::onSettingsChanged() {
    if(m_colorMode == ICON_COLOR_THEME && m_color != settings->colorScheme().icons) {
        m_color = settings->colorScheme().icons;
        applyColor();
    }
}

void IconWidget::setIconPath(const QString &path) {
    if(m_iconPath == path)
        return;
    m_iconPath = path;
    loadIcon();
}

void IconWidget::loadIcon() {
    m_pixmap = PixmapUtils::loadIcon(m_iconPath, m_dpr);
    applyColor();
    update();
}

QSize IconWidget::minimumSizeHint() const {
    if(!m_pixmap.isNull())
        return m_pixmap.size() / m_dpr;
    else
        return QWidget::minimumSizeHint();
}

void IconWidget::setIconOffset(int x, int y) {
    m_iconOffset.setX(x);
    m_iconOffset.setY(y);
    update();
}

void IconWidget::setColorMode(IconColorMode _mode) {
    if(m_colorMode != _mode && _mode == ICON_COLOR_SOURCE) {
        m_colorMode = _mode;
        // reload uncolored
        loadIcon();
    } else {
        m_colorMode = _mode;
        applyColor();
    }
}

void IconWidget::setColor(QColor _color) {
    m_colorMode = ICON_COLOR_CUSTOM;
    m_color = _color;
    applyColor();
}

void IconWidget::applyColor() {
    if(m_pixmap.isNull() || m_colorMode == ICON_COLOR_SOURCE)
        return;
    PixmapUtils::recolor(m_pixmap, m_color);
}

void IconWidget::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event)
    QPainter p(this);
    if(!this->isEnabled())
        p.setOpacity(0.5f);
    QStyleOption opt;
    opt.initFrom(this);
    style()->drawPrimitive(QStyle::PE_Widget, &opt, &p, this);
    if(!m_pixmap.isNull()) {
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawPixmap(PixmapUtils::centeredPosition(m_pixmap, rect()) + m_iconOffset, m_pixmap);
    }
}
