#pragma once

/* The thumbnail views' rows: one entry per listing row, holding what the view
 * knows about it (the delivered Thumbnail, its paint-device copy, and whether
 * its content changed since the last delivery). A row is data, not an object
 * with a lifetime: one delegate draws every row, and only painted rows cost
 * anything.
 */

#include <QAbstractListModel>
#include <QList>
#include <QPixmap>
#include <memory>

#include "gui/idirectoryview.h"
#include "sourcecontainers/thumbnail.h"

class ThumbnailModel : public QAbstractListModel {
    Q_OBJECT
  public:
    struct Row {
        std::shared_ptr<Thumbnail> thumbnail;
        // converted once per delivery, on the GUI thread: workers only make QImage
        QPixmap pixmap;
        // the content changed since the thumbnail was last delivered: the next
        // request for this row asks past the cache
        bool invalidated = false;
    };

    using QAbstractListModel::QAbstractListModel;

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;

    // The listing diff. Row i of the new listing is rows[i]; a previousIndex
    // carries the old row's thumbnail along. Returns old row -> new row (-1
    // for a row that left) so the view can carry its selection the same way.
    // Two new rows naming one old row: the later one gets it.
    QList<int> applyRows(const QList<DirectoryViewRow> &rows);

    // kept whether or not the row is on screen: scrolling to it shows it
    void setThumbnail(int rowIndex, std::shared_ptr<Thumbnail> thumbnail);
    bool isLoaded(int rowIndex) const;
    const Row &rowAt(int rowIndex) const;
    // drops the pixels of every row outside [first, last]
    void unloadOutside(int first, int last);
    void unloadAll();

  private:
    void unloadRow(int rowIndex, int &lowest, int &highest);

    QList<Row> m_rows;
};
