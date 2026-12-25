#pragma once

#include <QWidget>
#include <QScreen>
#include <QStyleOption>
#include <QStyledItemDelegate>
#include <QAbstractItemView>
#include <QPainter>
#include <QtGlobal>
#include "gui/customwidgets/sidepanelwidget.h"
#include "gui/customwidgets/iconwidget.h"
#include "gui/customwidgets/spinboxinputfix.h"
#include "gui/crop/cropoverlay.h"
#include <QDebug>

namespace Ui {
class CropPanel;
}

class CropPanel : public SidePanelWidget {
    Q_OBJECT

  public:
    explicit CropPanel(CropOverlay *_overlay, QWidget *parent = nullptr);
    ~CropPanel() override;
    void setImageRealSize(QSize);

  public slots:
    void onSelectionOutsideChange(QRect rect);
    void show() override;

  signals:
    void crop(QRect);
    void cancel();
    void selectionChanged(QRect);
    void selectAll();

  protected:
    bool event(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *) override;
    void keyPressEvent(QKeyEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

  private slots:
    void doCrop();
    void onSelectionChange();
    void onAspectRatioChange();   // the Custom fields, typed live
    void onAspectRatioSelected(); // via ComboBox

  private:
    Ui::CropPanel *m_ui;
    CropOverlay *m_overlay;
    QSize m_realSize;
};
