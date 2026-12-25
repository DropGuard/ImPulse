#pragma once

#include "gui/customwidgets/floatingwidget.h"
#include <QDebug>
#include <QPainter>
#include <QPaintEvent>
#include <QColor>

enum CursorAction {
    NO_DRAG,         // 0
    SELECTION_START, // 1
    DRAG_SELECT,     // 2
    DRAG_MOVE,       // 3
    DRAG_LEFT,       // 4
    DRAG_RIGHT,      // 5
    DRAG_TOP,        // 6
    DRAG_BOTTOM,     // 7
    DRAG_TOPLEFT,    // 8
    DRAG_TOPRIGHT,   // 9
    DRAG_BOTTOMLEFT, // 10
    DRAG_BOTTOMRIGHT // 11
};

class ViewerWidget;

class CropOverlay : public FloatingWidget {
    Q_OBJECT
  public:
    // the overlay pulls its geometry live from the viewer (image rect,
    // scale, source size) — it stores nothing that the viewer owns, so a
    // zoom or image change mid-crop can never leave it stale
    explicit CropOverlay(ViewerWidget *viewer = nullptr);

    // observability: the scale the overlay draws with (live from the viewer)
    float imageScale() const;
    // a new image invalidates the selection in image coordinates
    void onImageChanged();
    void clearSelection();

  signals:
    void selectionChanged(QRect);
    void focusSelectionRequested();
    void escPressed();
    void cropApply();

  protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

    bool event(QEvent *event) override;
    bool focusNextPrevChild(bool next) override;
    void keyPressEvent(QKeyEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

  private:
    // selection state is the overlay's own; image geometry is pulled live
    ViewerWidget *m_viewer;
    QPoint m_startPos, m_endPos, m_moveStartPos, m_resizeAnchor;
    QRect m_selectionRect, m_selectionDrawRect, m_selectionDrawRectDpi, m_handles[8];
    bool m_lockAspectRatio;
    QBrush m_brushInactiveTint, m_brushDarkGray, m_brushGray, m_brushLightGray;
    QRectF m_handlesDpi[8];
    CursorAction m_cursorAction;
    QPen m_selectionOutlinePen;
    // both queried live: a window dragged across screens with different DPRs
    // must not keep converting coordinates with the construction-time ratio
    qreal dpr() const {
        return devicePixelRatioF();
    }
    int handleSize() const {
        return static_cast<int>(8 * dpr());
    }
    QPointF m_ar;

    QRect placeInside(QRect what, QRect where);
    void drawSelection(QPainter *);
    void drawHandles(QBrush &, QPainter *);
    void updateHandlePositions();
    void prepareDrawElements();
    CursorAction hoverTarget(QPoint pos);
    QRect imageRectLive() const;
    QRect imageDrawRectDevice() const;
    QRect imageDrawRectLogical() const;
    void resizeSelection(QPoint d);
    CursorAction selectionDragDirection(const QPoint &pos) const;
    void moveSelectionTo(const QPoint &pos, const QPointF &delta);
    void resizeSelectionAt(const QPoint &pos, const QPointF &delta);
    void updateHoverCursor(const QPoint &pos);
    void resizeSelectionAR(QPoint d);
    void resizeSelectionFree(QPoint d);
    // which corner of the selection an AR resize keeps in place: the corner
    // opposite the dragged edge, or none (the size grows from the top-left)
    enum class ArAnchor {
        None,
        BottomRight,
        BottomLeft,
        TopRight
    };
    // the ratio-apply, the scale and the size write every AR case shares:
    // fit the ratio-adjusted size into maxSz with the dragged dimension
    // (clamped by `sign` and the room it has), then hold the anchor corner
    void applyArSize(QSizeF maxSz, const QPoint &delta, bool drivesHeight, qreal sign, ArAnchor anchor);
    void recalculateGeometry() override;
    QPoint mapPointToImage(QPoint p);
    void updateSelectionDrawRect();
    void setCursorAction(CursorAction action);
    void setResizeAnchor(CursorAction action);
    bool hasSelection();
  public slots:
    // re-derive the screen-side mapping (selection draw rect, handles) from
    // the live geometry and repaint — the overlay's reaction to any viewer
    // scale change while surfaced
    void refreshMapping();
    void hide();
    void onSelectionOutsideChange(QRect selection);
    void selectAll();
    void setAspectRatio(QPointF);
    void setLockAspectRatio(bool mode);
};
