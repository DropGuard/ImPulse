#include "thumbnaillistview.h"

#include <QApplication>
#include <QPainter>
#include <QScrollBar>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

#include "settings.h"

namespace {
constexpr int ScrollDuration = 120;       // ms per wheel notch
constexpr qreal WheelMultiplier = 2.5;    // pixels per angle-delta unit
constexpr qreal ScrollAcceleration = 1.4; // a notch landing early in the previous notch's animation
constexpr int AccelerationThreshold = 50; // ms
constexpr int LoadDelay = 150;            // ms
} // namespace

ThumbnailListView::ThumbnailListView(QWidget *parent)
    : QListView(parent), m_model(new ThumbnailModel(this)), m_delegate(new ThumbnailDelegate(this)),
      m_scrollAnimation(new QPropertyAnimation(this)) {
    setModel(m_model);
    setItemDelegate(m_delegate);
    setViewMode(QListView::ListMode);
    setMovement(QListView::Static);
    setUniformItemSizes(true);
    setResizeMode(QListView::Adjust);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    // scrolling is the callers' to ask for (focusOn), not a side effect of
    // every selection change
    setAutoScroll(false);
    // the drag gesture is Qt's (its threshold, and the deferred selection on a
    // press over a multi-selection); what a drag carries is the presenter's,
    // so startDrag only reports it
    setDragEnabled(true);
    setFrameShape(QFrame::NoFrame);
    setMouseTracking(true);
    viewport()->setAttribute(Qt::WA_Hover, true);
    setAccessibleName("thumbnailView");

    m_loadTimer.setSingleShot(true);
    m_loadTimer.setInterval(LoadDelay);
    connect(&m_loadTimer, &QTimer::timeout, this, &ThumbnailListView::loadVisibleThumbnails);

    m_scrollAnimation->setPropertyName("value");
    m_scrollAnimation->setEasingCurve(QEasingCurve::OutSine);
    connect(m_scrollAnimation, &QPropertyAnimation::finished, this, &ThumbnailListView::loadVisibleThumbnails);

    for(QScrollBar *bar : {horizontalScrollBar(), verticalScrollBar()}) {
        bar->setContextMenuPolicy(Qt::NoContextMenu);
        bar->installEventFilter(this);
        connect(bar, &QScrollBar::valueChanged, this, [this] {
            // mid-animation the rows fly past: ask for them once it settles
            if(m_scrollAnimation->state() != QAbstractAnimation::Running)
                loadVisibleThumbnails();
        });
    }
    setScrollOrientation(Qt::Horizontal, false);

    // `settings` outlives every view, so the connection dies with this one
    connect(settings, &Settings::settingsChanged, this, [this] {
        m_delegate->clearIconCache();
        viewport()->update();
    });
}

ThumbnailListView::~ThumbnailListView() {
    m_loadTimer.stop();
    m_scrollAnimation->stop();
    disconnect(horizontalScrollBar(), nullptr, this, nullptr);
    disconnect(verticalScrollBar(), nullptr, this, nullptr);
}

void ThumbnailListView::setScrollOrientation(Qt::Orientation orientation, bool wrap) {
    m_scrollAnimation->stop();
    m_orientation = orientation;
    const bool acrossRows = (orientation == Qt::Horizontal) != wrap;
    setFlow(acrossRows ? QListView::LeftToRight : QListView::TopToBottom);
    setWrapping(wrap);
    setHorizontalScrollBarPolicy(orientation == Qt::Horizontal ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(orientation == Qt::Vertical ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOff);
    m_scrollAnimation->setTargetObject(scrollBar());
}

void ThumbnailListView::setCellConfig(const CellConfig &config) {
    m_delegate->setConfig(config);
    // the cells are uniform: the grid size is the layout, and setting it
    // re-runs the layout
    setGridSize(m_delegate->cellSize());
    viewport()->update();
}

void ThumbnailListView::setCropThumbnails(bool mode) {
    m_cropThumbnails = mode;
}

void ThumbnailListView::setPreloadBand(int pixels) {
    m_preloadBand = pixels;
}

void ThumbnailListView::setActivateOnPress(bool mode) {
    m_activateOnPress = mode;
}

void ThumbnailListView::setDrawScrollbarIndicator(bool mode) {
    m_drawScrollbarIndicator = mode;
}

void ThumbnailListView::reloadThumbnails() {
    m_model->unloadAll();
    loadVisibleThumbnails();
}

QScrollBar *ThumbnailListView::scrollBar() const {
    return m_orientation == Qt::Horizontal ? horizontalScrollBar() : verticalScrollBar();
}

bool ThumbnailListView::checkRange(int row) const {
    return row >= 0 && row < itemCount();
}

int ThumbnailListView::itemCount() const {
    return m_model->rowCount();
}

int ThumbnailListView::thumbnailSize() const {
    return m_delegate->config().thumbnailSize;
}

void ThumbnailListView::setDirectoryPath(QString path) {
    Q_UNUSED(path)
}

//------------------------------------------------------------------------------ rows

void ThumbnailListView::populate(int count) {
    if(count < 0)
        return;
    applyRows(QList<DirectoryViewRow>(count));
    m_scrollAnimation->stop();
    scrollBar()->setValue(0);
    loadVisibleThumbnails();
}

// the model carries each row's thumbnail to its new place; the selection and
// the current row are carried the same way
void ThumbnailListView::applyRows(const QList<DirectoryViewRow> &rows) {
    const QList<int> selected = selectedRowsSorted();
    const int current = currentIndex().row();
    const QList<int> moved = m_model->applyRows(rows);
    const auto follow = [&moved](int row) {
        return row >= 0 && row < moved.size() ? moved[row] : -1;
    };
    QItemSelection carried;
    for(const int row : selected) {
        const int to = follow(row);
        if(to >= 0)
            carried.select(m_model->index(to, 0), m_model->index(to, 0));
    }
    selectionModel()->select(carried, QItemSelectionModel::ClearAndSelect);
    const int newCurrent = follow(current);
    if(newCurrent >= 0)
        selectionModel()->setCurrentIndex(m_model->index(newCurrent, 0), QItemSelectionModel::NoUpdate);
    updateScrollbarIndicator();
}

void ThumbnailListView::setThumbnail(int pos, std::shared_ptr<Thumbnail> thumb) {
    if(!thumb || thumb->size() != std::floor(thumbnailSize() * qApp->devicePixelRatio()) || !checkRange(pos))
        return;
    m_model->setThumbnail(pos, std::move(thumb));
}

void ThumbnailListView::setDragHover(int row) {
    const int previous = m_delegate->dropHoverRow();
    if(row == previous)
        return;
    m_delegate->setDropHoverRow(row);
    if(checkRange(previous))
        update(m_model->index(previous, 0));
    if(checkRange(row))
        update(m_model->index(row, 0));
}

//------------------------------------------------------------------------------ selection

QList<int> ThumbnailListView::selectedRowsSorted() const {
    QList<int> rows;
    const QModelIndexList indexes = selectionModel()->selectedIndexes();
    rows.reserve(indexes.size());
    for(const QModelIndex &index : indexes)
        rows.append(index.row());
    std::sort(rows.begin(), rows.end());
    return rows;
}

QList<int> ThumbnailListView::selection() {
    QList<int> rows = selectedRowsSorted();
    const int current = currentIndex().row();
    if(rows.removeOne(current))
        rows.append(current);
    return rows;
}

int ThumbnailListView::lastSelected() {
    const QList<int> rows = selection();
    return rows.isEmpty() ? -1 : rows.constLast();
}

void ThumbnailListView::select(QList<int> rows) {
    QItemSelection wanted;
    int last = -1;
    for(const int row : std::as_const(rows)) {
        if(!checkRange(row))
            continue;
        wanted.select(m_model->index(row, 0), m_model->index(row, 0));
        last = row;
    }
    selectionModel()->select(wanted, QItemSelectionModel::ClearAndSelect);
    if(last >= 0)
        selectionModel()->setCurrentIndex(m_model->index(last, 0), QItemSelectionModel::NoUpdate);
    updateScrollbarIndicator();
}

void ThumbnailListView::select(int row) {
    if(!checkRange(row))
        row = 0;
    select(QList<int>{row});
}

//------------------------------------------------------------------------------ loading

// the number of rows a line holds across the scroll direction: 1 for a strip,
// the column count for a wrapping grid (lines are found from the layout itself,
// a binary search over where rows start)
int ThumbnailListView::rowsPerLine() const {
    const int count = itemCount();
    if(!isWrapping() || count == 0)
        return 1;
    const auto lineOf = [this](int row) {
        const QRect rect = visualRect(m_model->index(row, 0));
        return m_orientation == Qt::Vertical ? rect.top() : rect.left();
    };
    const int firstLine = lineOf(0);
    int low = 0, high = count - 1;
    while(low < high) {
        const int middle = low + (high - low + 1) / 2;
        if(lineOf(middle) == firstLine)
            low = middle;
        else
            high = middle - 1;
    }
    return low + 1;
}

// the viewport plus the preload band on both sides, in whole lines
void ThumbnailListView::visibleRange(int &first, int &last) const {
    const int count = itemCount();
    const QSize cell = gridSize();
    const int step = m_orientation == Qt::Vertical ? cell.height() : cell.width();
    if(step <= 0) {
        first = 0;
        last = count - 1;
        return;
    }
    const int extent = m_orientation == Qt::Vertical ? viewport()->height() : viewport()->width();
    const int offset = scrollBar()->value();
    const int perLine = rowsPerLine();
    const int firstLine = qMax(0, (offset - m_preloadBand) / step);
    const int lastLine = (offset + extent + m_preloadBand) / step;
    first = qMin(count - 1, firstLine * perLine);
    last = qMin(count - 1, (lastLine + 1) * perLine - 1);
}

void ThumbnailListView::loadVisibleThumbnails() {
    m_loadTimer.stop();
    if(!isVisible() || itemCount() == 0)
        return;
    int first = 0, last = -1;
    visibleRange(first, last);
    QList<int> wanted;
    bool force = false;
    for(int row = first; row <= last; ++row) {
        if(m_model->isLoaded(row))
            continue;
        force |= m_model->rowAt(row).invalidated;
        wanted.append(row);
    }
    if(!wanted.isEmpty())
        emit thumbnailsRequested(wanted, static_cast<int>(qApp->devicePixelRatio() * thumbnailSize()), m_cropThumbnails,
                                 force);
    if(settings->unloadThumbs())
        m_model->unloadOutside(first, last);
}

void ThumbnailListView::loadVisibleThumbnailsDelayed() {
    m_loadTimer.start();
}

//------------------------------------------------------------------------------ scrolling

void ThumbnailListView::scrollTo(const QModelIndex &index, ScrollHint hint) {
    m_scrollAnimation->stop();
    QListView::scrollTo(index, hint);
}

void ThumbnailListView::scrollRowIntoView(int row, int margin) {
    if(!checkRange(row))
        return;
    m_scrollAnimation->stop();
    const QRect rect = visualRect(m_model->index(row, 0));
    const bool vertical = m_orientation == Qt::Vertical;
    const int start = vertical ? rect.top() : rect.left();
    const int end = vertical ? rect.bottom() + 1 : rect.right() + 1;
    const int extent = vertical ? viewport()->height() : viewport()->width();
    QScrollBar *bar = scrollBar();
    if(start - margin < 0)
        bar->setValue(bar->value() + start - margin);
    else if(end + margin > extent)
        bar->setValue(bar->value() + end + margin - extent);
}

// What the event carries says what sent it, the same way on every platform: a
// scroll phase (Wayland, macOS), a pixel delta, or an angle that is not whole
// wheel notches (precision touchpads on Windows, smooth scrolling on X11) is a
// touchpad, followed 1:1. Whole notches are a wheel, animated.
void ThumbnailListView::wheelEvent(QWheelEvent *event) {
    event->accept();
    const int angle = event->angleDelta().y() ? event->angleDelta().y() : event->angleDelta().x();
    const int pixel = event->pixelDelta().y() ? event->pixelDelta().y() : event->pixelDelta().x();
    QScrollBar *bar = scrollBar();
    const bool touchpad =
        settings->trackpadDetection() && (event->phase() != Qt::NoScrollPhase || pixel != 0 || angle % 120 != 0);
    if(touchpad) {
        m_scrollAnimation->stop();
        bar->setValue(bar->value() - (std::abs(angle) > std::abs(pixel) ? angle : pixel));
        return;
    }
    if(!angle)
        return;
    const qreal speed = settings->mouseScrollingSpeed();
    if(settings->enableSmoothScroll()) {
        scrollAnimated(static_cast<int>(angle * speed * WheelMultiplier));
    } else {
        // a notch moves one cell
        m_scrollAnimation->stop();
        const QSize cell = gridSize();
        const int step = m_orientation == Qt::Vertical ? cell.height() : cell.width();
        bar->setValue(bar->value() - static_cast<int>(std::lround(angle / 120.0 * speed * step)));
    }
}

// distance > 0 scrolls back. A notch in the direction already animating
// extends it, and accelerates when it lands early.
void ThumbnailListView::scrollAnimated(int distance) {
    QScrollBar *bar = scrollBar();
    int target = bar->value() - distance;
    int duration = ScrollDuration;
    if(m_scrollAnimation->state() == QAbstractAnimation::Running) {
        const int end = m_scrollAnimation->endValue().toInt();
        if((end > bar->value()) == (distance < 0)) {
            const bool early = m_scrollAnimation->currentTime() < AccelerationThreshold;
            target = end - static_cast<int>(distance * (early ? ScrollAcceleration : 1.0));
            if(early)
                duration = static_cast<int>(ScrollDuration / ScrollAcceleration);
        }
        // stop() does not emit finished: the rows passed so far are asked for here
        m_scrollAnimation->stop();
        loadVisibleThumbnails();
    }
    target = std::clamp(target, bar->minimum(), bar->maximum());
    if(target == bar->value())
        return;
    m_scrollAnimation->setDuration(duration);
    m_scrollAnimation->setStartValue(bar->value());
    m_scrollAnimation->setEndValue(target);
    m_scrollAnimation->start();
}

//------------------------------------------------------------------------------ events

void ThumbnailListView::showEvent(QShowEvent *event) {
    QListView::showEvent(event);
    focusOnSelection();
    updateScrollbarIndicator();
    loadVisibleThumbnails();
}

void ThumbnailListView::resizeEvent(QResizeEvent *event) {
    QListView::resizeEvent(event);
    updateScrollbarIndicator();
    loadVisibleThumbnailsDelayed();
}

void ThumbnailListView::mousePressEvent(QMouseEvent *event) {
    const QModelIndex index = indexAt(event->position().toPoint());
    if(m_activateOnPress && index.isValid() && event->button() == Qt::LeftButton &&
       event->modifiers() == Qt::NoModifier && selectionModel()->selectedIndexes().size() <= 1) {
        emit itemActivated(index.row());
        return;
    }
    QListView::mousePressEvent(event);
}

void ThumbnailListView::startDrag(Qt::DropActions supportedActions) {
    Q_UNUSED(supportedActions)
    emit draggedOut();
}

void ThumbnailListView::updateScrollbarIndicator() {
}

// the scrollbars scroll the way the view does, and the scroll bar can carry a
// mark where the current row is
bool ThumbnailListView::eventFilter(QObject *watched, QEvent *event) {
    if(watched == horizontalScrollBar() || watched == verticalScrollBar()) {
        if(event->type() == QEvent::Wheel) {
            wheelEvent(static_cast<QWheelEvent *>(event));
            return true;
        }
        if(event->type() == QEvent::Paint && m_drawScrollbarIndicator && watched == scrollBar()) {
            QPainter painter(scrollBar());
            painter.setOpacity(0.3);
            painter.fillRect(m_indicator, QBrush(Qt::gray));
        }
    }
    return QListView::eventFilter(watched, event);
}
