#include "thumbnailmodel.h"

#include <utility>

int ThumbnailModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
}

QVariant ThumbnailModel::data(const QModelIndex &index, int role) const {
    if(!index.isValid() || index.row() >= m_rows.size())
        return {};
    const Row &entry = m_rows[index.row()];
    if(role == Qt::DisplayRole && entry.thumbnail)
        return entry.thumbnail->name();
    return {};
}

// draggable: the view's drag gesture starts only from rows that say so
Qt::ItemFlags ThumbnailModel::flags(const QModelIndex &index) const {
    if(!index.isValid())
        return Qt::NoItemFlags;
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled;
}

QList<int> ThumbnailModel::applyRows(const QList<DirectoryViewRow> &rows) {
    const int oldCount = static_cast<int>(m_rows.size());
    QList<int> newIndices(oldCount, -1);
    for(int index = 0; index < rows.size(); ++index) {
        const int from = rows[index].previousIndex;
        if(from >= 0 && from < oldCount)
            newIndices[from] = index;
    }
    QList<Row> next(rows.size());
    for(int from = 0; from < oldCount; ++from)
        if(newIndices[from] >= 0)
            next[newIndices[from]] = std::move(m_rows[from]);
    for(int index = 0; index < rows.size(); ++index) {
        Row &entry = next[index];
        const DirectoryViewRow &spec = rows[index];
        if(spec.contentChanged) {
            entry.thumbnail.reset();
            entry.pixmap = QPixmap();
            entry.invalidated = true;
        } else if(!spec.newName.isNull() && entry.thumbnail) {
            // Thumbnail is immutable (a worker may still hold this one): a
            // rename describes the same pixels a second time
            entry.thumbnail = std::make_shared<Thumbnail>(spec.newName, entry.thumbnail->info(),
                                                          entry.thumbnail->size(), entry.thumbnail->image());
        }
    }
    beginResetModel();
    m_rows = std::move(next);
    endResetModel();
    return newIndices;
}

void ThumbnailModel::setThumbnail(int rowIndex, std::shared_ptr<Thumbnail> thumbnail) {
    if(rowIndex < 0 || rowIndex >= m_rows.size())
        return;
    Row &entry = m_rows[rowIndex];
    entry.pixmap = thumbnail && thumbnail->image() ? QPixmap::fromImage(*thumbnail->image()) : QPixmap();
    entry.thumbnail = std::move(thumbnail);
    entry.invalidated = false;
    const QModelIndex changed = index(rowIndex, 0);
    emit dataChanged(changed, changed);
}

bool ThumbnailModel::isLoaded(int rowIndex) const {
    return rowIndex >= 0 && rowIndex < m_rows.size() && m_rows[rowIndex].thumbnail;
}

const ThumbnailModel::Row &ThumbnailModel::rowAt(int rowIndex) const {
    return m_rows[rowIndex];
}

// drops one row's pixels; widens [lowest, highest] over the rows that had any
void ThumbnailModel::unloadRow(int rowIndex, int &lowest, int &highest) {
    Row &entry = m_rows[rowIndex];
    if(!entry.thumbnail)
        return;
    entry.thumbnail.reset();
    entry.pixmap = QPixmap();
    if(lowest < 0)
        lowest = rowIndex;
    highest = rowIndex;
}

void ThumbnailModel::unloadOutside(int first, int last) {
    int lowest = -1, highest = -1;
    for(int rowIndex = 0; rowIndex < m_rows.size(); ++rowIndex)
        if(rowIndex < first || rowIndex > last)
            unloadRow(rowIndex, lowest, highest);
    if(lowest >= 0)
        emit dataChanged(index(lowest, 0), index(highest, 0));
}

void ThumbnailModel::unloadAll() {
    int lowest = -1, highest = -1;
    for(int rowIndex = 0; rowIndex < m_rows.size(); ++rowIndex)
        unloadRow(rowIndex, lowest, highest);
    if(lowest >= 0)
        emit dataChanged(index(lowest, 0), index(highest, 0));
}
