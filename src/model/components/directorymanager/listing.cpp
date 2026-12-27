module;
#include "listingchanges.h"
#include "gui/directoryviewrow.h"
#include <QSet>
#include "sourcecontainers/fsentry.h"
#include <QHash>
#include <utility>
#include <vector>

module impulse.listing;

namespace Listing {
QHash<QString, int> indexOf(const std::vector<FSEntry> &entries) {
    QHash<QString, int> index;
    index.reserve(qsizetype(entries.size()));
    for(int i = 0; i < int(entries.size()); ++i)
        index.tryEmplace(entries[i].path, i); // first occurrence wins
    return index;
}

ListingFileChanges changesBetween(const std::vector<FSEntry> &previousFiles, const std::vector<FSEntry> &currentFiles) {
    ListingFileChanges changes;
    QHash<quint64, int> oldIndices;
    oldIndices.reserve(qsizetype(previousFiles.size()));
    for(int index = 0; index < int(previousFiles.size()); ++index)
        oldIndices.insert(previousFiles[index].id, index);
    for(const auto &entry : currentFiles) {
        const auto previous = oldIndices.find(entry.id);
        if(previous == oldIndices.end()) {
            changes.hasAdditions = true;
            continue;
        }
        const int oldIndex = previous.value();
        const auto &old = previousFiles[oldIndex];
        if(old.path != entry.path)
            changes.displaced.append(ListingFileChanges::Displacement{entry.id, old.path, entry.path, oldIndex});
        if(old.contentRevision != entry.contentRevision)
            changes.contentChanged.append(entry.path);
        oldIndices.erase(previous);
    }
    for(const int oldIndex : std::as_const(oldIndices)) {
        const auto &old = previousFiles[oldIndex];
        changes.displaced.append(ListingFileChanges::Displacement{old.id, old.path, {}, oldIndex});
    }
    return changes;
}

QList<DirectoryViewRow> viewChanges(const QList<ListingViewEntry> &previousRows, const QList<ListingViewEntry> &next) {
    QHash<quint64, int> previous;
    QSet<QString> previousPaths;
    previous.reserve(previousRows.size());
    previousPaths.reserve(previousRows.size());
    for(int index = 0; index < previousRows.size(); ++index) {
        const auto &row = previousRows[index];
        previous.insert(row.id, index);
        previousPaths.insert(row.path);
    }
    QList<DirectoryViewRow> plan;
    plan.reserve(next.size());
    for(const auto &entry : next) {
        const int oldIndex = previous.value(entry.id, -1);
        DirectoryViewRow row;
        row.previousIndex = oldIndex;
        if(oldIndex >= 0) {
            const auto &old = previousRows[oldIndex];
            if(old.name != entry.name)
                row.newName = entry.name;
            row.contentChanged = old.contentRevision != entry.contentRevision;
        } else {
            row.contentChanged = !entry.isDirectory && previousPaths.contains(entry.path);
        }
        plan.append(std::move(row));
    }
    return plan;
}
} // namespace Listing
