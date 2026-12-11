#pragma once

#include <QWidget>
#include <QStyleOption>
#include <QPainter>
#include <QDebug>
#include <QMouseEvent>
#include "settings.h"
#include "gui/pixmaputils.h"

enum IconColorMode {
    ICON_COLOR_CUSTOM,
    ICON_COLOR_THEME,
    ICON_COLOR_SOURCE
};

class IconWidget : public QWidget {
  public:
    explicit IconWidget(QWidget *parent = nullptr);
    ~IconWidget() override;
    void setIconPath(const QString &path);
    void setIconOffset(int x, int y);
    void setColorMode(IconColorMode _mode);
    void setColor(QColor _color);
    QSize minimumSizeHint() const override;

  protected:
    void paintEvent(QPaintEvent *event) override;

  private slots:
    void onSettingsChanged();

  private:
    void loadIcon();
    void applyColor();

    QString m_iconPath;
    QColor m_color;
    IconColorMode m_colorMode = ICON_COLOR_THEME;
    bool m_hiResPixmap;
    QPoint m_iconOffset;
    QPixmap *m_pixmap;
    qreal m_dpr, m_pixmapDrawScale;
};
