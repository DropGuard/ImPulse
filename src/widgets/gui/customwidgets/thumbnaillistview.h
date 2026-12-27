#pragma once

/* The thumbnail views' common base: a QListView over a ThumbnailModel, every
 * cell drawn by one ThumbnailDelegate. Qt lays the cells out, paints only what
 * is visible, and owns selection, hover and the drag gesture. This class adds
 * the listing protocol (IDirectoryView), the thumbnail requests for the rows
 * near the viewport, and animated wheel scrolling.
 *
 * Subclasses choose the layout direction and the cell look, and implement
 * focusOn.
 */

#include <QListView>
#include <QPropertyAnimation>
#include <QTimer>

#include "gui/customwidgets/thumbnaildelegate.h"
#include "gui/customwidgets/thumbnailmodel.h"
#include "gui/idirectoryview.h"

class ThumbnailListView : public QListView, public IDirectoryView {
    Q_OBJECT
    Q_INTERFACES(IDirectoryView)
  public:
    explicit ThumbnailListView(QWidget *parent = nullptr);
    // stops the feeds that could re-enter this class while it is torn down
    ~ThumbnailListView() override;

    void populate(int count) override;
    void applyRows(const QList<DirectoryViewRow> &rows) override;
    void setThumbnail(int pos, std::shared_ptr<Thumbnail> thumb) override;
    void select(QList<int> rows) override;
    void select(int row) override;
    int currentRow() const override;
    QList<int> selectedRows() const override;
    void setDirectoryPath(QString path) override;
    void setDragHover(int row) override;
    // a scroll asked for ends any running wheel animation first
    void scrollTo(const QModelIndex &index, ScrollHint hint = EnsureVisible) override;

    int itemCount() const;
    int thumbnailSize() const;
    // Opening a row can be unavailable while scrolling, selection and
    // dragging remain useful.
    void setActivationEnabled(bool enabled);

  public slots:
    void loadVisibleThumbnails();
    void loadVisibleThumbnailsDelayed();

  signals:
    void itemActivated(int);
    void thumbnailsRequested(QList<int>, int, bool, bool);
    void draggedOut();
    void draggedOver(int);
    void droppedInto(const QMimeData *, QObject *, int);

  protected:
    static constexpr int IndicatorSize = 2;

    // a strip is one line scrolling along its orientation; a grid scrolls
    // vertically and wraps its rows
    void setScrollOrientation(Qt::Orientation orientation, bool wrap);
    void setCellConfig(const CellConfig &config);
    void setCropThumbnails(bool mode);
    void setPreloadBand(int pixels);
    // a plain left press on a row activates it (the strip), unless several
    // rows are selected: that press may start dragging them out
    void setActivateOnPress(bool mode);
    void activateRow(int row);
    void setDrawScrollbarIndicator(bool mode);
    // forget every delivered thumbnail and ask again for the visible rows: the
    // cell size or the crop changed
    void reloadThumbnails();
    QScrollBar *scrollBar() const;
    bool checkRange(int row) const;
    // scroll the least distance that shows the row with `margin` pixels to spare
    void scrollRowIntoView(int row, int margin);
    virtual void updateScrollbarIndicator();

    void showEvent(QShowEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void startDrag(Qt::DropActions supportedActions) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

    ThumbnailModel *m_model;
    ThumbnailDelegate *m_delegate;
    QRect m_indicator;

  private:
    QList<int> selectedRowsSorted() const;
    int rowsPerLine() const;
    void visibleRange(int &first, int &last) const;
    void scrollAnimated(int distance);

    QPropertyAnimation *m_scrollAnimation;
    QTimer m_loadTimer;
    Qt::Orientation m_orientation = Qt::Horizontal;
    int m_preloadBand = 3000;
    bool m_cropThumbnails = false;
    bool m_activateOnPress = false;
    bool m_activationEnabled = true;
    bool m_drawScrollbarIndicator = true;
};
