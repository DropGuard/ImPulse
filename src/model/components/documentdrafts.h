#pragma once

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QString>
#include <QUuid>
#include <functional>
#include <memory>
#include <optional>

#include "components/editdraftstore.h"
#include "documentinput.h"

class ImageStatic;

// The drafts currently owned by this model: identity/path binding, landing
// edited pixels, recovery-store persistence and listing-event relocation.
// The edit/save FIFO and the file loading/cache remain with DirectoryModel.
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
    using RevisionLookup = std::function<quint64(const QString &path)>;
    using ChangedCallback = std::function<void(const QString &path)>;

    DocumentDrafts(WorkerPool &pool, EntryRefLookup entryRefAt, RevisionLookup draftRevisionAt,
                   ChangedCallback noteDraftChanged, QObject *parent = nullptr);

    QUuid editAt(const QString &path) const;
    std::optional<Draft> find(const QUuid &id) const;
    std::shared_ptr<ImageStatic> editedImageAt(const QString &path) const;
    bool hasEdit(const QString &path) const;
    DocumentInput::DraftSnapshot snapshotAt(const QString &path) const;
    QString recoveryPath(const QUuid &id) const;

    // Lands one edit result; false when the row or draft lineage moved on.
    bool land(const DocumentInput::EntryRef &expected, const QString &path, const std::shared_ptr<ImageStatic> &base,
              const QByteArray &digest, const std::shared_ptr<const QImage> &pixels, bool firstEdit);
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
    RevisionLookup m_draftRevisionAt;
    ChangedCallback m_noteDraftChanged;
    QHash<QUuid, Draft> m_edits;
    EditDraftStore m_store;
};
