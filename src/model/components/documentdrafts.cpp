#include "documentdrafts.h"

#include "sourcecontainers/imagestatic.h"

#include <utility>

DocumentDrafts::DocumentDrafts(WorkerPool &pool, EntryRefLookup entryRefAt, RevisionLookup draftRevisionAt,
                               ChangedCallback noteDraftChanged, QObject *parent)
    : QObject(parent), m_entryRefAt(std::move(entryRefAt)), m_draftRevisionAt(std::move(draftRevisionAt)),
      m_noteDraftChanged(std::move(noteDraftChanged)), m_store(pool) {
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
    snapshot.revision = m_draftRevisionAt(path);
    snapshot.id = editAt(path);
    const auto draft = m_edits.constFind(snapshot.id);
    if(draft != m_edits.cend()) {
        snapshot.image = draft->image;
        snapshot.pixels = draft->image->getImage();
    }
    return snapshot;
}

QString DocumentDrafts::recoveryPath(const QUuid &id) const {
    return m_store.pathOf(id);
}

bool DocumentDrafts::land(const DocumentInput::EntryRef &expected, const QString &path,
                          const std::shared_ptr<ImageStatic> &base, const QByteArray &digest,
                          const std::shared_ptr<const QImage> &pixels, bool firstEdit) {
    // the row must still be the one the keystroke was aimed at
    if(m_entryRefAt(path) != expected)
        return false;
    QUuid id = editAt(path);
    Draft draft;
    if(firstEdit) {
        if(!id.isNull() || digest.isEmpty())
            return false;
        draft.entryId = expected.entryId;
        draft.sourcePath = path;
        draft.sourceDigest = digest;
        id = QUuid::createUuid();
    } else {
        if(id.isNull())
            return false; // the draft it was computed from is gone
        draft = m_edits.value(id);
    }
    draft.image = base->editedCopy(path, pixels);
    m_edits.insert(id, std::move(draft));
    m_noteDraftChanged(path);
    m_store.write(id, path, pixels);
    return true;
}

void DocumentDrafts::finish(const QUuid &id) {
    const auto draft = m_edits.constFind(id);
    if(draft != m_edits.cend())
        m_noteDraftChanged(draft->sourcePath);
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
            m_noteDraftChanged(it->sourcePath);
            it->entryId = 0;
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
            m_noteDraftChanged(it->sourcePath);
            it->entryId = 0;
            detached = true;
        } else {
            const auto oldPath = it->sourcePath;
            m_noteDraftChanged(oldPath);
            m_noteDraftChanged(newPath);
            const auto pixels = it->image->getImage();
            it->sourcePath = newPath;
            it->image = it->image->editedCopy(newPath, pixels);
            m_store.write(it.key(), newPath, pixels);
        }
    }
    return detached;
}
