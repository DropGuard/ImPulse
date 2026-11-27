#pragma once

/* Draws one thumbnail cell: hover and selection backgrounds, the loading and
 * error icons, the thumbnail with its drop shadow, the two-line label, and the
 * drop-target frame. Nothing is kept per row: what a cell shows comes from its
 * ThumbnailModel row and the view's item state, so one delegate draws them all.
 */

#include <QAbstractItemDelegate>
#include <QFont>
#include <QFontMetrics>
#include <QPixmap>

enum class CellStyle {
    Simple,        // the thumbnail alone, centered
    Normal,        // labelled; the thumbnail stands on its label (the folder grid)
    NormalCentered // labelled; wide thumbnails centered (the strip)
};

struct CellConfig {
    int thumbnailSize = 120;
    int padding = 5;
    int marginX = 2;
    int marginY = 2;
    CellStyle style = CellStyle::Simple;
};

class ThumbnailDelegate : public QAbstractItemDelegate {
    Q_OBJECT
  public:
    explicit ThumbnailDelegate(QObject *parent = nullptr);

    void setConfig(const CellConfig &newConfig);
    const CellConfig &config() const;
    // every cell is this size: the views are uniform grids
    QSize cellSize() const;
    // the row under an external drag, framed as a drop target; -1 for none
    void setDropHoverRow(int rowIndex);
    int dropHoverRow() const;
    // the recolored icons follow the color scheme: call when it changes
    void clearIconCache();

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;

  private:
    const QPixmap &icon(int which, bool highlighted, qreal dpr) const;
    void drawLabelLine(QPainter *painter, const QRect &rect, const QString &text) const;

    CellConfig m_config;
    QFont m_font;
    QFontMetrics m_metrics;
    int m_dropHoverRow = -1;
    // [loading, error][plain, highlighted], built for one device pixel ratio
    mutable qreal m_iconDpr = 0;
    mutable QPixmap m_icons[2][2];
};
