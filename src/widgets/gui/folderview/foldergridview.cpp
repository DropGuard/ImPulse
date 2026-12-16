#include "foldergridview.h"

#include <QDragEnterEvent>
#include <QDropEvent>
#include <QMimeData>
#include <QScrollBar>
#include <algorithm>

#include "components/actionmanager/actionmanager.h"
#include "settings.h"
#include "utils/directorytrace.h"

namespace {
constexpr int PreloadBand = 2300; // px above and below the viewport
} // namespace

FolderGridView::FolderGridView(QWidget *parent)
    : ThumbnailListView(parent), m_showLabels(settings->folderViewMode() != FV_SIMPLE) {
    setScrollOrientation(Qt::Vertical, true);
    setPreloadBand(PreloadBand);
    setDrawScrollbarIndicator(false);
    setAcceptDrops(true);
    viewport()->setAcceptDrops(true);
    applyCellConfig(120);
    connect(this, &QAbstractItemView::doubleClicked, this, [this](const QModelIndex &index) {
        if(index.isValid())
            emit itemActivated(index.row());
    });
}

void FolderGridView::applyCellConfig(int thumbnailSize) {
    CellConfig config;
    config.thumbnailSize = thumbnailSize;
    config.padding = 8;
    config.style = m_showLabels ? CellStyle::Normal : CellStyle::Simple;
    setCellConfig(config);
}

void FolderGridView::show() {
    ThumbnailListView::show();
    setFocus();
}

void FolderGridView::hide() {
    ThumbnailListView::hide();
    clearFocus();
}

//------------------------------------------------------------------------------ movement

// the current row becomes the selection, and stays in view
void FolderGridView::moveTo(int row) {
    if(DirectoryTrace::enabled())
        qDebug() << "[dir-trace] grid move rows" << itemCount() << "current" << currentRow() << "target" << row;
    if(!checkRange(row))
        return;
    const QModelIndex index = m_model->index(row, 0);
    selectionModel()->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect);
    scrollTo(index, QAbstractItemView::EnsureVisible);
    loadVisibleThumbnailsDelayed();
}

// Qt's own cursor movement over the laid-out cells: up and down by a line,
// page by a screenful, home and end. A move with nothing current does nothing.
void FolderGridView::moveCursorBy(QAbstractItemView::CursorAction action) {
    if(!itemCount() || !currentIndex().isValid()) {
        if(DirectoryTrace::enabled())
            qDebug() << "[dir-trace] grid move skipped rows" << itemCount() << "current" << currentRow();
        return;
    }
    const QModelIndex target = moveCursor(action, Qt::NoModifier);
    if(target.isValid())
        moveTo(target.row());
}

void FolderGridView::selectAbove() {
    moveCursorBy(MoveUp);
}

void FolderGridView::selectBelow() {
    moveCursorBy(MoveDown);
}

void FolderGridView::pageUp() {
    moveCursorBy(MovePageUp);
}

void FolderGridView::pageDown() {
    moveCursorBy(MovePageDown);
}

// next and previous are listing order, across line ends
void FolderGridView::selectNext() {
    const int current = currentIndex().row();
    moveTo(qMin(current + 1, itemCount() - 1));
}

void FolderGridView::selectPrev() {
    const int current = currentIndex().row();
    moveTo(qMax(current - 1, 0));
}

void FolderGridView::selectFirst() {
    moveTo(0);
}

void FolderGridView::selectLast() {
    moveTo(itemCount() - 1);
}

// everything, the current row kept
void FolderGridView::selectAll() {
    ThumbnailListView::selectAll();
}

void FolderGridView::activateCurrent() {
    const QModelIndex current = currentIndex();
    if(current.isValid() && selectionModel()->isSelected(current))
        emit itemActivated(current.row());
}

void FolderGridView::focusOn(int index) {
    if(!checkRange(index))
        return;
    scrollTo(m_model->index(index, 0), QAbstractItemView::EnsureVisible);
    loadVisibleThumbnailsDelayed();
}

void FolderGridView::focusOnSelection() {
    const int current = currentRow();
    if(current >= 0)
        focusOn(current);
}

//------------------------------------------------------------------------------ zoom and style

void FolderGridView::setThumbnailSize(int newSize) {
    newSize = std::clamp(newSize, THUMBNAIL_SIZE_MIN, THUMBNAIL_SIZE_MAX);
    const bool changed = newSize != thumbnailSize();
    applyCellConfig(newSize);
    if(currentIndex().isValid())
        scrollTo(currentIndex(), QAbstractItemView::EnsureVisible);
    emit thumbnailSizeChanged(newSize);
    // the delivered thumbnails were made for the old size
    if(changed)
        reloadThumbnails();
    else
        loadVisibleThumbnails();
}

void FolderGridView::setShowLabels(bool mode) {
    m_showLabels = mode;
    applyCellConfig(thumbnailSize());
    focusOnSelection();
}

void FolderGridView::zoomIn() {
    setThumbnailSize(thumbnailSize() + ZOOM_STEP);
}

void FolderGridView::zoomOut() {
    setThumbnailSize(thumbnailSize() - ZOOM_STEP);
}

//------------------------------------------------------------------------------ events

void FolderGridView::keyPressEvent(QKeyEvent *event) {
    event->accept();
}

void FolderGridView::wheelEvent(QWheelEvent *event) {
    if(!event->modifiers().testFlag(Qt::ControlModifier)) {
        ThumbnailListView::wheelEvent(event);
        return;
    }
    event->accept();
    if(event->pixelDelta().y() > 0 || event->angleDelta().y() > 0)
        zoomIn();
    else if(event->pixelDelta().y() < 0 || event->angleDelta().y() < 0)
        zoomOut();
}

// every drag is accepted: what a drop carries is the consumer's to judge
void FolderGridView::dragEnterEvent(QDragEnterEvent *event) {
    event->accept();
}

void FolderGridView::dragMoveEvent(QDragMoveEvent *event) {
    event->accept();
    const QModelIndex index = indexAt(event->position().toPoint());
    setDragHover(index.isValid() ? index.row() : -1);
    emit draggedOver(m_delegate->dropHoverRow());
}

void FolderGridView::dragLeaveEvent(QDragLeaveEvent *event) {
    event->accept();
    setDragHover(-1);
}

void FolderGridView::dropEvent(QDropEvent *event) {
    event->accept();
    const QModelIndex index = indexAt(event->position().toPoint());
    setDragHover(-1);
    emit droppedInto(event->mimeData(), event->source(), index.isValid() ? index.row() : -1);
}

void FolderGridView::focusInEvent(QFocusEvent *event) {
    actionManager->setGridActive(true);
    ThumbnailListView::focusInEvent(event);
}

void FolderGridView::focusOutEvent(QFocusEvent *event) {
    actionManager->setGridActive(false);
    ThumbnailListView::focusOutEvent(event);
}

bool FolderGridView::focusNextPrevChild(bool next) {
    Q_UNUSED(next)
    return false;
}
