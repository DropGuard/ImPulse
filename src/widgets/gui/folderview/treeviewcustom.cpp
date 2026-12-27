#include <QKeyEvent>
#include "treeviewcustom.h"

#include "components/actionmanager/actionmanager.h"

import impulse.input;

TreeViewCustom::TreeViewCustom(QWidget *parent) : QTreeView(parent) {
    setAcceptDrops(true);
    setDropIndicatorShown(true);
    setDragEnabled(true);

    // proxy scrollbar
    this->verticalScrollBar()->setStyleSheet("max-width: 0px;");
    m_overlayScrollbar.setParent(this);
    m_overlayScrollbar.setStyleSheet("background-color: transparent;");
    connect(verticalScrollBar(), &QScrollBar::rangeChanged, &m_overlayScrollbar, &QScrollBar::setRange);
    connect(verticalScrollBar(), &QScrollBar::valueChanged, &m_overlayScrollbar, &QScrollBar::setValue);
    connect(&m_overlayScrollbar, &QScrollBar::valueChanged, this, [this]() {
        this->verticalScrollBar()->setValue(m_overlayScrollbar.value());
    });
}

void TreeViewCustom::dropEvent(QDropEvent *event) {
    QModelIndex dropIndex = indexAt(event->position().toPoint());
    if(dropIndex.isValid()) {
        QList<QString> paths;
        // TODO: QUrl gave me some issues previosly, test
        const QList<QUrl> urls = event->mimeData()->urls();
        for(const QUrl &url : urls)
            paths << url.toLocalFile();
        emit droppedIn(paths, dropIndex);
    }
}

void TreeViewCustom::dragEnterEvent(QDragEnterEvent *event) {
    if(event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
}

void TreeViewCustom::showEvent(QShowEvent *event) {
    QTreeView::showEvent(event);
}

void TreeViewCustom::enterEvent(QEnterEvent *event) {
    QTreeView::enterEvent(event);
    updateScrollbarStyle();
}
void TreeViewCustom::leaveEvent(QEvent *event) {
    QTreeView::leaveEvent(event);
    updateScrollbarStyle();
}

QSize TreeViewCustom::minimumSizeHint() const {
    QSize sz(QTreeView::minimumSizeHint().width(), 0);
    return sz;
}

void TreeViewCustom::resizeEvent(QResizeEvent *event) {
    QTreeView::resizeEvent(event);
    updateScrollbarStyle();
}

void TreeViewCustom::updateScrollbarStyle() {
    QString handle, hover = settings->colorScheme().scrollbar_hover.name();
    if(rect().contains(mapFromGlobal(cursor().pos())))
        handle = settings->colorScheme().scrollbar.name();
    else
        handle = settings->colorScheme().folderview_hc.name();
    m_overlayScrollbar.setGeometry(width() - m_scrollbarWidth, 0, m_scrollbarWidth, height());
    m_overlayScrollbar.setStyleSheet(
        "QScrollBar { background-color: transparent; } QScrollBar::handle:vertical { background-color: " + handle +
        " } QScrollBar::handle:vertical:hover { background-color: " + hover + " }");

    m_overlayScrollbar.setVisible((this->verticalScrollBar()->maximum()));
}

// The places tree owns its keyboard: today's handler delegates everything to
// QTreeView, which consumes navigation and keyboard-search keys without ever
// forwarding them — so no application shortcut may fire behind the tree
// either. Claim every override; the handler below keeps delegating.
bool TreeViewCustom::event(QEvent *event) {
    if(event->type() == QEvent::ShortcutOverride)
        event->accept();
    return QTreeView::event(event);
}

void TreeViewCustom::keyPressEvent(QKeyEvent *event) {
    QModelIndex currentIndex = this->currentIndex();
    const auto answer = dialogKey(event);
    if(answer == DialogKey::Modified)
        return;
    if(answer == DialogKey::Confirm && currentIndex.isValid()) {
        emit clicked(currentIndex);
    } else {
        QTreeView::keyPressEvent(event);
    }
}
