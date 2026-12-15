#include "thumbnaildelegate.h"

#include <QApplication>
#include <QPainter>
#include <QStyleOption>

#include "gui/customwidgets/thumbnailmodel.h"
#include "settings.h"
#include "sharedresources.h"
#include "gui/pixmaputils.h"

namespace {
constexpr int LabelSpacing = 9;
constexpr int LoadingIcon = 0;
constexpr int ErrorIcon = 1;

QRect thumbnailDrawRect(const ThumbnailModel::Row &entry, const CellConfig &c, const QFontMetrics &metrics, int w,
                        int h) {
    if(!entry.thumbnail || entry.pixmap.isNull())
        return {};
    const QSize size = entry.pixmap.size() / qApp->devicePixelRatio();
    const bool verticalFit = size.height() >= size.width();
    int top;
    if(c.style == CellStyle::Simple)
        top = (h - size.height()) / 2;
    else if(c.style == CellStyle::NormalCentered && !verticalFit)
        top = (h - size.height()) / 2 - metrics.height();
    else
        top = c.padding + c.marginY + c.thumbnailSize - size.height();
    return QRect(QPoint((w - size.width()) / 2, top), size);
}

QRectF thumbnailBackground(const CellConfig &c, int w, int h, bool hasPixels, const QRect &drawRect) {
    QRectF background = QRectF(0, 0, w, h).adjusted(c.marginX, c.marginY, -c.marginX, -c.marginY);
    // a wide thumbnail on its label: the background starts as far above the
    // thumbnail as it reaches beside it
    if(c.style == CellStyle::Normal && hasPixels && drawRect.height() < drawRect.width())
        background.setTop(qMax(drawRect.top() - drawRect.left() + c.marginX, c.marginY));
    return background;
}
} // namespace

ThumbnailDelegate::ThumbnailDelegate(QObject *parent) : QAbstractItemDelegate(parent), m_metrics(m_font) {
}

void ThumbnailDelegate::setConfig(const CellConfig &newConfig) {
    m_config = newConfig;
}

const CellConfig &ThumbnailDelegate::config() const {
    return m_config;
}

QSize ThumbnailDelegate::cellSize() const {
    const CellConfig &c = m_config;
    int height = c.thumbnailSize + (c.padding + c.marginY) * 2;
    if(c.style != CellStyle::Simple)
        height += LabelSpacing + m_metrics.height() * 2;
    return QSize(c.thumbnailSize + (c.padding + c.marginX) * 2, height);
}

void ThumbnailDelegate::setDropHoverRow(int rowIndex) {
    m_dropHoverRow = rowIndex;
}

int ThumbnailDelegate::dropHoverRow() const {
    return m_dropHoverRow;
}

void ThumbnailDelegate::clearIconCache() {
    m_iconDpr = 0;
}

QSize ThumbnailDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const {
    Q_UNUSED(option)
    Q_UNUSED(index)
    return cellSize();
}

// recolored once per color scheme and device pixel ratio, not once per paint
const QPixmap &ThumbnailDelegate::icon(int which, bool highlighted, qreal dpr) const {
    if(m_iconDpr != dpr) {
        const auto &colors = settings->colorScheme();
        const ShrIcon ids[2] = {ShrIcon::SHR_ICON_LOADING, ShrIcon::SHR_ICON_ERROR};
        for(int i = 0; i < 2; ++i) {
            const QPixmap base(*shrRes->getPixmap(ids[i], dpr));
            m_icons[i][0] = base;
            PixmapUtils::recolor(m_icons[i][0], colors.folderview_hc2);
            m_icons[i][1] = base;
            PixmapUtils::recolor(m_icons[i][1], colors.accent);
        }
        m_iconDpr = dpr;
    }
    return m_icons[which][highlighted ? 1 : 0];
}

// a long name keeps both ends: the extension, and the numbering that tells
// IMG_0001 from IMG_0002
void ThumbnailDelegate::drawLabelLine(QPainter *painter, const QRect &rect, const QString &text) const {
    painter->drawText(rect, Qt::AlignCenter | Qt::TextSingleLine,
                      m_metrics.elidedText(text, Qt::ElideMiddle, rect.width()));
}

void ThumbnailDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
    const auto *rows = static_cast<const ThumbnailModel *>(index.model());
    const ThumbnailModel::Row &entry = rows->rowAt(index.row());
    const CellConfig &c = m_config;
    const QSize cell = cellSize();
    const int w = cell.width(), h = cell.height();
    const bool hovered = option.state.testFlag(QStyle::State_MouseOver);
    const bool highlighted = option.state.testFlag(QStyle::State_Selected);
    const qreal dpr = painter->device()->devicePixelRatioF();
    const auto &colors = settings->colorScheme();

    painter->save();
    painter->translate(option.rect.topLeft());
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setBrush(Qt::NoBrush);

    // where the pixels go: centered, or standing on the label
    const bool hasPixels = entry.thumbnail && !entry.pixmap.isNull();
    const QRect drawRect = thumbnailDrawRect(entry, c, m_metrics, w, h);
    const QRectF background = thumbnailBackground(c, w, h, hasPixels, drawRect);

    if(hovered && !highlighted)
        painter->fillRect(background, colors.folderview_hc);
    if(highlighted) {
        painter->setOpacity(0.40);
        painter->fillRect(background, colors.accent);
        painter->setOpacity(0.70);
        painter->setPen(QPen(colors.accent, 2));
        painter->drawRect(background.adjusted(1, 1, -1, -1));
        painter->setOpacity(1.0);
    }

    const auto drawIcon = [&](int which) {
        const QPixmap &pixmap = icon(which, highlighted, dpr);
        const qreal pixmapDpr = pixmap.devicePixelRatioF();
        painter->drawPixmap(
            QPointF(w / 2.0 - pixmap.width() / (2 * pixmapDpr), h / 2.0 - pixmap.height() / (2 * pixmapDpr)), pixmap);
    };
    if(!entry.thumbnail) {
        drawIcon(LoadingIcon);
    } else {
        if(!hasPixels) {
            drawIcon(ErrorIcon);
        } else {
            if(!entry.thumbnail->hasAlphaChannel())
                painter->fillRect(drawRect.adjusted(3, 3, 3, 3), QColor(0, 0, 0, 60));
            painter->drawPixmap(drawRect, entry.pixmap);
            if(hovered) {
                painter->setCompositionMode(QPainter::CompositionMode_Plus);
                painter->setOpacity(0.2);
                painter->drawPixmap(drawRect, entry.pixmap);
                painter->setOpacity(1.0);
                painter->setCompositionMode(QPainter::CompositionMode_SourceOver);
            }
        }
        if(c.style != CellStyle::Simple) {
            const int textHeight = m_metrics.height();
            const QRect nameRect(c.padding + c.marginX, c.padding + c.marginY + c.thumbnailSize + LabelSpacing,
                                 c.thumbnailSize, textHeight);
            painter->setFont(m_font);
            painter->setPen(colors.text_hc2);
            drawLabelLine(painter, nameRect, entry.thumbnail->name());
            painter->setOpacity(0.62);
            drawLabelLine(painter, nameRect.translated(0, textHeight + 2), entry.thumbnail->info());
            painter->setOpacity(1.0);
        }
    }

    if(m_dropHoverRow == index.row()) {
        const QColor frame(190, 60, 25);
        painter->setOpacity(0.1);
        painter->fillRect(background, frame);
        painter->setOpacity(1.0);
        painter->setPen(QPen(frame, 2));
        painter->drawRect(background.adjusted(1, 1, -1, -1));
    }
    painter->restore();
}
