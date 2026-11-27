#pragma once

/* The thumbnail panel beside the document view: one line of thumbnails along
 * the panel, a press opens the file. Settings decide the side, the cell size
 * and style, and the crop.
 */

#include "gui/customwidgets/thumbnaillistview.h"

class ThumbnailStrip : public ThumbnailListView {
    Q_OBJECT
  public:
    explicit ThumbnailStrip(QWidget *parent = nullptr);
    // one cell: the panel sizes itself around it
    QSize itemSize();
    void readSettings();

  public slots:
    void focusOn(int index) override;
    void focusOnSelection() override;

  protected:
    void updateScrollbarIndicator() override;
};
