#include "documentdrafts.h"

#include "sourcecontainers/imagestatic.h"

#include <utility>

DocumentDrafts::DocumentDrafts(WorkerPool &pool, EntryRefLookup entryRefAt, QObject *parent)
    : QObject(parent), m_entryRefAt(std::move(entryRefAt)), m_store(pool) {
    connect(&m_store, &EditDraftStore::writeFailed, this, &DocumentDrafts::writeFailed);
}

QUuid DocumentDrafts::editAt(const QString &path) const {
    const auto current = m_entryRefAt(path);
    for(auto it = m_edits.cbegin(); it != m_edits.cend(); ++it) {
        if(it->entryId != 0 && it->sourcePath == path && current.entryId == it->entryId)
            return it.key();
    }
    return {};
}

std::optional<DocumentDrafts::Draft> DocumentDrafts::find(const QUuid &id) const {
    const auto it = m_edits.constFind(id);
    return it != m_edits.cend() ? std::optional<Draft>(*it) : std::nullopt;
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

QString DocumentDrafts::recoveryPath(const QUuid &id) const {
    return m_store.pathOf(id);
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

void DocumentDrafts::LiveDraft::detach() {
    entryId = 0;
    history.clear();
    historyBytes = 0;
}

bool DocumentDrafts::land(const DocumentInput::EntryRef &expected, const QString &path,
                          const std::shared_ptr<ImageStatic> &base, const QByteArray &digest,
                          const std::shared_ptr<const QImage> &pixels, bool firstEdit) {
    // the row must still be the one the keystroke was aimed at
    if(m_entryRefAt(path) != expected)
        return false;
    QUuid id = editAt(path);
    if(firstEdit) {
        if(!id.isNull() || digest.isEmpty())
            return false;
        id = QUuid::createUuid();
        auto &draft = m_edits[id];
        draft.entryId = expected.entryId;
        draft.sourcePath = path;
        draft.sourceDigest = digest;
    } else {
        if(id.isNull())
            return false; // the draft it was computed from is gone
        m_edits[id].rememberCurrent();
    }
    m_edits[id].image = base->editedCopy(path, pixels);
    noteChanged(path);
    m_store.write(id, path, pixels);
    return true;
}

DocumentDrafts::UndoResult DocumentDrafts::undo(const QUuid &id) {
    auto draft = m_edits.find(id);
    Q_ASSERT(draft != m_edits.end() && draft->entryId != 0);
    if(draft->history.isEmpty())
        return draft->truncated ? UndoResult::HistoryLimit : UndoResult::Original;
    const auto pixels = draft->history.takeLast();
    draft->historyBytes -= pixels->sizeInBytes();
    draft->image = draft->image->editedCopy(draft->sourcePath, pixels);
    noteChanged(draft->sourcePath);
    m_store.write(id, draft->sourcePath, pixels);
    return UndoResult::Restored;
}

void DocumentDrafts::finish(const QUuid &id) {
    const auto draft = m_edits.constFind(id);
    if(draft != m_edits.cend())
        noteChanged(draft->sourcePath);
    m_edits.remove(id);
    m_store.remove(id);
}

bool DocumentDrafts::finishIfCurrent(const QUuid &id, const std::shared_ptr<const QImage> &exportedPixels) {
    const auto current = m_edits.constFind(id);
    if(current != m_edits.cend() && (current->entryId != 0 || current->image->getImage() != exportedPixels))
        return false;
    finish(id);
    return true;
}

QList<RecoverableEdit> DocumentDrafts::recoverableEdits() const {
    auto edits = m_store.recoverable();
    edits.removeIf([this](const auto &edit) {
        return m_edits.contains(edit.id);
    });
    for(auto it = m_edits.cbegin(); it != m_edits.cend(); ++it) {
        if(it->entryId == 0)
            edits.append({it.key(), it->sourcePath});
    }
    return edits;
}

bool DocumentDrafts::detachUnbound() {
    bool detached = false;
    for(auto it = m_edits.begin(); it != m_edits.end(); ++it) {
        if(it->entryId != 0 && editAt(it->sourcePath) != it.key()) {
            noteChanged(it->sourcePath);
            it->detach();
            detached = true;
        }
    }
    return detached;
}

bool DocumentDrafts::applyDisplacement(quint64 entryId, const QString &newPath) {
    bool detached = false;
    for(auto it = m_edits.begin(); it != m_edits.end(); ++it) {
        if(it->entryId != entryId)
            continue;
        if(newPath.isEmpty()) {
            noteChanged(it->sourcePath);
            it->detach();
            detached = true;
        } else {
            const auto oldPath = it->sourcePath;
            noteChanged(oldPath);
            noteChanged(newPath);
            const auto pixels = it->image->getImage();
            it->sourcePath = newPath;
            it->image = it->image->editedCopy(newPath, pixels);
            m_store.write(it.key(), newPath, pixels);
        }
    }
    return detached;
}
