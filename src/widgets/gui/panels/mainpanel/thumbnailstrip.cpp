#include "thumbnailstrip.h"

#include <QScrollBar>

#include "settings.h"

namespace {
constexpr int ThumbPadding = 9;
constexpr int PreloadBand = 3000; // px each side of the viewport
} // namespace

ThumbnailStrip::ThumbnailStrip(QWidget *parent) : ThumbnailListView(parent) {
    setAttribute(Qt::WA_NoMousePropagation, true);
    setFocusPolicy(Qt::NoFocus);
    setActivateOnPress(true);
    setPreloadBand(PreloadBand);
    readSettings();
}

void ThumbnailStrip::readSettings() {
    const bool horizontal = settings->panelPosition() == PANEL_TOP || settings->panelPosition() == PANEL_BOTTOM;
    CellConfig config;
    config.style = settings->thumbPanelStyle() == TH_PANEL_SIMPLE ? CellStyle::Simple : CellStyle::NormalCentered;
    config.thumbnailSize = qBound(20, settings->panelPreviewsSize(), 300);
    config.padding = ThumbPadding;
    config.marginX = horizontal ? 2 : 12;
    config.marginY = horizontal ? 4 : 2;
    setScrollOrientation(horizontal ? Qt::Horizontal : Qt::Vertical, false);
    setCellConfig(config);
    setCropThumbnails(settings->squareThumbnails());
    // the delivered thumbnails were made for the old size and crop
    reloadThumbnails();
    focusOn(lastSelected());
}

QSize ThumbnailStrip::itemSize() {
    return m_delegate->cellSize();
}

void ThumbnailStrip::focusOn(int index) {
    if(!checkRange(index))
        return;
    if(settings->panelCenterSelection()) {
        scrollTo(m_model->index(index, 0), QAbstractItemView::PositionAtCenter);
    } else {
        // partially show the next thumbnail when there is room for it
        const QSize cell = gridSize();
        const bool horizontal = scrollBar()->orientation() == Qt::Horizontal;
        const int along = horizontal ? cell.width() : cell.height();
        const int extent = horizontal ? width() : height();
        scrollRowIntoView(index, extent > along * 2 ? along / 2 : 0);
    }
    loadVisibleThumbnails();
}

void ThumbnailStrip::focusOnSelection() {
    const int current = lastSelected();
    if(current >= 0)
        focusOn(current);
}

// where the current row sits in the listing, marked on the scroll bar
void ThumbnailStrip::updateScrollbarIndicator() {
    const int current = lastSelected();
    if(!itemCount() || current == -1)
        return;
    const qreal center = (current + 0.5) / itemCount();
    QScrollBar *bar = scrollBar();
    if(bar->orientation() == Qt::Horizontal)
        m_indicator =
            QRect(static_cast<int>(bar->width() * center) - IndicatorSize, 2, IndicatorSize, bar->height() - 4);
    else
        m_indicator =
            QRect(2, static_cast<int>(bar->height() * center) - IndicatorSize, bar->width() - 4, IndicatorSize);
}
