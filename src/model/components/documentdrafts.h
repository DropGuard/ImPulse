#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QUuid>
#include <functional>
#include <memory>
#include <optional>

#include "components/editdraftstore.h"
#include "documentinput.h"

class ImageStatic;

// Draft identity, versions and recovery persistence for DocumentOperations.
// Snapshots keep their version alive. Changes invalidate that version locally;
// neither the operation queue nor pixel readers maintain draft state.
class DocumentDrafts : public QObject {
    Q_OBJECT
  public:
    struct Draft {
        quint64 entryId = 0;
        QString sourcePath;
        QByteArray sourceDigest;
        std::shared_ptr<ImageStatic> image;
    };

    using EntryRefLookup = std::function<DocumentInput::EntryRef(const QString &path)>;
    DocumentDrafts(WorkerPool &pool, EntryRefLookup entryRefAt, QObject *parent = nullptr);

    QUuid editAt(const QString &path) const;
    std::optional<Draft> find(const QUuid &id) const;
    std::shared_ptr<ImageStatic> editedImageAt(const QString &path) const;
    bool hasEdit(const QString &path) const;
    DocumentInput::DraftSnapshot snapshotAt(const QString &path) const;
    QString recoveryPath(const QUuid &id) const;

    // Lands one edit result; false when the row or draft lineage moved on.
    bool land(const DocumentInput::EntryRef &expected, const QString &path, const std::shared_ptr<ImageStatic> &base,
              const QByteArray &digest, const std::shared_ptr<const QImage> &pixels, bool firstEdit);
    enum class UndoResult {
        Restored,
        Original,
        HistoryLimit
    };
    UndoResult undo(const QUuid &id);
    void finish(const QUuid &id);
    // Retires an exported draft unless it became live or a newer draft won.
    bool finishIfCurrent(const QUuid &id, const std::shared_ptr<const QImage> &exportedPixels);
    QList<RecoverableEdit> recoverableEdits() const;

    // Listing events: returns whether any draft detached from its document.
    bool detachUnbound();
    bool applyDisplacement(quint64 entryId, const QString &newPath);

  signals:
    void writeFailed();

  private:
    EntryRefLookup m_entryRefAt;
    std::shared_ptr<const DocumentInput::DraftVersion> versionAt(const QString &path) const;
    void noteChanged(const QString &path);
    // Weak entries retain no historical versions. Snapshot capture prunes
    // expired entries, bounding the table by live snapshots plus the last capture.
    mutable QHash<QString, std::weak_ptr<const DocumentInput::DraftVersion>> m_versions;
    struct LiveDraft : Draft {
        QList<std::shared_ptr<const QImage>> history;
        qint64 historyBytes = 0;
        bool truncated = false;
        void rememberCurrent();
        void detach();
    };
    QHash<QUuid, LiveDraft> m_edits;
    EditDraftStore m_store;
};
