#include "documentdrafts.h"

#include "sourcecontainers/imagestatic.h"

#include <utility>

DocumentDrafts::DocumentDrafts(EntryRefLookup entryRefAt) : m_entryRefAt(std::move(entryRefAt)) {
}

QUuid DocumentDrafts::editAt(const QString &path) const {
    const auto current = m_entryRefAt(path);
    // A directory request advances the epoch before the new listing lands.
    // Its failure leaves the old row active. Only detachUnbound settles this
    // transition when a replacement listing actually arrives.
    for(auto it = m_edits.cbegin(); it != m_edits.cend(); ++it) {
        if(it->sourcePath == path && current.entryId == it->entry.entryId)
            return it.key();
    }
    return {};
}

std::shared_ptr<ImageStatic> DocumentDrafts::editedImageAt(const QString &path) const {
    const auto it = m_edits.constFind(editAt(path));
    return it != m_edits.cend() ? it->image : nullptr;
}

bool DocumentDrafts::hasEdit(const QString &path) const {
    return !editAt(path).isNull();
}

DocumentInput::DraftSnapshot DocumentDrafts::snapshotAt(const QString &path) const {
    DocumentInput::DraftSnapshot snapshot;
    snapshot.version = versionAt(path);
    snapshot.id = editAt(path);
    const auto draft = m_edits.constFind(snapshot.id);
    if(draft != m_edits.cend()) {
        snapshot.image = draft->image;
        snapshot.pixels = draft->image->getImage();
    }
    return snapshot;
}

std::shared_ptr<const DocumentInput::DraftVersion> DocumentDrafts::versionAt(const QString &path) const {
    for(auto it = m_versions.begin(); it != m_versions.end();) {
        if(it.value().expired())
            it = m_versions.erase(it);
        else
            ++it;
    }
    auto version = m_versions.value(path).lock();
    if(!version) {
        version = std::make_shared<const DocumentInput::DraftVersion>();
        m_versions.insert(path, version);
    }
    return version;
}

void DocumentDrafts::noteChanged(const QString &path) {
    m_versions.remove(path);
}

void DocumentDrafts::LiveDraft::rememberCurrent() {
    // Share immutable pixels. The original is already held by ImageStatic;
    // only intermediate edits count against the history budget.
    constexpr qint64 maxBytes = 256LL * 1024 * 1024;
    history.append(image->getImage());
    historyBytes += history.constLast()->sizeInBytes();
    while(history.size() > 32 || historyBytes > maxBytes) {
        historyBytes -= history.takeFirst()->sizeInBytes();
        truncated = true;
    }
}

bool DocumentDrafts::land(const DocumentInput::EntryRef &expected, const QString &path,
                          const std::shared_ptr<ImageStatic> &base, const std::shared_ptr<const QImage> &pixels,
                          bool firstEdit) {
    // the row must still be the one the keystroke was aimed at
    if(m_entryRefAt(path) != expected)
        return false;
    QUuid id = editAt(path);
    if(firstEdit) {
        if(!id.isNull() || base->sourceDigest().isEmpty())
            return false;
        id = QUuid::createUuid();
        auto &draft = m_edits[id];
        draft.entry = expected;
        draft.sourcePath = path;
    } else {
        if(id.isNull() || m_edits[id].image != base)
            return false; // the draft it was computed from is gone
        m_edits[id].rememberCurrent();
    }
    m_edits[id].image = base->editedCopy(path, pixels);
    noteChanged(path);
    return true;
}

DocumentDrafts::UndoResult DocumentDrafts::undo(const QUuid &id) {
    auto draft = m_edits.find(id);
    Q_ASSERT(draft != m_edits.end());
    if(draft->history.isEmpty())
        return draft->truncated ? UndoResult::HistoryLimit : UndoResult::Original;
    const auto pixels = draft->history.takeLast();
    draft->historyBytes -= pixels->sizeInBytes();
    draft->image = draft->image->editedCopy(draft->sourcePath, pixels);
    noteChanged(draft->sourcePath);
    return UndoResult::Restored;
}

void DocumentDrafts::finish(const QUuid &id) {
    const auto draft = m_edits.constFind(id);
    if(draft != m_edits.cend())
        noteChanged(draft->sourcePath);
    m_edits.remove(id);
}

void DocumentDrafts::finishSaved(const QUuid &id, const std::shared_ptr<const QImage> &pixels) {
    const auto draft = m_edits.constFind(id);
    if(draft != m_edits.cend() && draft->image->getImage() == pixels)
        finish(id);
    // The watcher may have removed the source while the save was in flight.
    const auto detached = m_detached.constFind(id);
    if(detached != m_detached.cend() && detached->pixels == pixels)
        m_detached.remove(id);
}

QList<DetachedEdit> DocumentDrafts::detachedEdits() const {
    QList<DetachedEdit> edits;
    for(auto it = m_detached.cbegin(); it != m_detached.cend(); ++it)
        edits.append({it.key(), it->sourcePath});
    return edits;
}

bool DocumentDrafts::discardDetachedEdit(const QUuid &id) {
    const auto edit = m_detached.constFind(id);
    if(edit == m_detached.cend() || edit->exporting)
        return false;
    return m_detached.remove(id);
}

std::shared_ptr<const QImage> DocumentDrafts::beginExport(const QUuid &id) {
    auto edit = m_detached.find(id);
    if(edit == m_detached.end() || edit->exporting)
        return {};
    edit->exporting = true;
    return edit->pixels;
}

void DocumentDrafts::finishExport(const QUuid &id, bool saved) {
    auto edit = m_detached.find(id);
    if(edit == m_detached.end())
        return;
    if(saved)
        m_detached.erase(edit);
    else
        edit->exporting = false;
}

DocumentDrafts::LiveEdits::iterator DocumentDrafts::detach(LiveEdits::iterator draft) {
    noteChanged(draft->sourcePath);
    m_detached.insert(draft.key(), DetachedPixels{draft->sourcePath, draft->image->getImage()});
    return m_edits.erase(draft);
}

bool DocumentDrafts::detachUnbound() {
    const auto before = m_edits.size();
    for(auto it = m_edits.begin(); it != m_edits.end();) {
        if(m_entryRefAt(it->sourcePath) != it->entry)
            it = detach(it);
        else
            ++it;
    }
    return m_edits.size() != before;
}

bool DocumentDrafts::applyDisplacement(quint64 entryId, const QString &newPath) {
    for(auto it = m_edits.begin(); it != m_edits.end(); ++it) {
        if(it->entry.entryId != entryId)
            continue;
        if(newPath.isEmpty()) {
            detach(it);
            return true;
        }
        noteChanged(it->sourcePath);
        noteChanged(newPath);
        it->sourcePath = newPath;
        it->image = it->image->editedCopy(newPath, it->image->getImage());
        break;
    }
    return false;
}
