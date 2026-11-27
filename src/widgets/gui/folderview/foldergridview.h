#pragma once

/* The folder view's thumbnail grid: rows wrap into columns and scroll
 * vertically; a double click opens a file. Keyboard movement arrives through
 * the grid scope's actions (actions_table.h) and is Qt's own cursor movement;
 * Ctrl+wheel zooms.
 */

#include "gui/customwidgets/thumbnaillistview.h"

class FolderGridView : public ThumbnailListView {
    Q_OBJECT
  public:
    explicit FolderGridView(QWidget *parent = nullptr);

    const int THUMBNAIL_SIZE_MIN = 80;  // px
    const int THUMBNAIL_SIZE_MAX = 400; // these should be divisible by ZOOM_STEP
    const int ZOOM_STEP = 20;

  public slots:
    void show();
    void hide();
    void selectAll() override;
    void selectFirst();
    void selectLast();
    void pageUp();
    void pageDown();
    void selectAbove();
    void selectBelow();
    void selectNext();
    void selectPrev();
    // the gridOpen action's landing: opens the current row when it is selected
    void activateCurrent();
    void zoomIn();
    void zoomOut();
    void setThumbnailSize(int newSize);
    void setShowLabels(bool mode);
    void focusOn(int index) override;
    void focusOnSelection() override;

  signals:
    void thumbnailSizeChanged(int);

  protected:
    // consumes every key that reaches it: the grid's bindings ride its
    // QShortcuts, so what arrives here is unclaimed, and must neither move the
    // view natively nor wander off into the widget chain
    void keyPressEvent(QKeyEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dragMoveEvent(QDragMoveEvent *event) override;
    void dragLeaveEvent(QDragLeaveEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    // the grid scope is armed exactly while the grid holds keyboard focus
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    // Tab is a shortcut here, not focus traversal
    bool focusNextPrevChild(bool next) override;

  private:
    void moveTo(int row);
    void moveCursorBy(QAbstractItemView::CursorAction action);
    void applyCellConfig(int thumbnailSize);

    bool m_showLabels;
};
