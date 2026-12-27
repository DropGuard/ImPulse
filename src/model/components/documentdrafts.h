#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QUuid>
#include <functional>
#include <memory>

#include "documentinput.h"

class ImageStatic;

struct DetachedEdit {
    QUuid id;
    QString sourcePath;
};

// Session-local drafts and their undo history. A detached edit retains only
// the final pixels for export, independent of any new row at its former path.
class DocumentDrafts {
  public:
    using EntryRefLookup = std::function<DocumentInput::EntryRef(const QString &path)>;
    explicit DocumentDrafts(EntryRefLookup entryRefAt);

    QUuid editAt(const QString &path) const;
    std::shared_ptr<ImageStatic> editedImageAt(const QString &path) const;
    bool hasEdit(const QString &path) const;
    DocumentInput::DraftSnapshot snapshotAt(const QString &path) const;

    // Lands one edit result; false when the row or draft lineage moved on.
    bool land(const DocumentInput::EntryRef &expected, const QString &path, const std::shared_ptr<ImageStatic> &base,
              const std::shared_ptr<const QImage> &pixels, bool firstEdit);
    enum class UndoResult {
        Restored,
        Original,
        HistoryLimit
    };
    UndoResult undo(const QUuid &id);
    void finish(const QUuid &id);
    void finishSaved(const QUuid &id, const std::shared_ptr<const QImage> &pixels);

    QList<DetachedEdit> detachedEdits() const;
    bool discardDetachedEdit(const QUuid &id);
    std::shared_ptr<const QImage> beginExport(const QUuid &id);
    void finishExport(const QUuid &id, bool saved);

    // Listing events: returns whether any draft detached from its document.
    bool detachUnbound();
    bool applyDisplacement(quint64 entryId, const QString &newPath);

  private:
    EntryRefLookup m_entryRefAt;
    std::shared_ptr<const DocumentInput::DraftVersion> versionAt(const QString &path) const;
    void noteChanged(const QString &path);
    // Weak entries retain no historical versions. Snapshot capture prunes
    // expired entries, bounding the table by live snapshots plus the last capture.
    mutable QHash<QString, std::weak_ptr<const DocumentInput::DraftVersion>> m_versions;
    struct LiveDraft {
        DocumentInput::EntryRef entry;
        QString sourcePath;
        std::shared_ptr<ImageStatic> image;
        QList<std::shared_ptr<const QImage>> history;
        qint64 historyBytes = 0;
        bool truncated = false;
        void rememberCurrent();
    };
    struct DetachedPixels {
        QString sourcePath;
        std::shared_ptr<const QImage> pixels;
        bool exporting = false;
    };
    using LiveEdits = QHash<QUuid, LiveDraft>;
    LiveEdits::iterator detach(LiveEdits::iterator draft);
    LiveEdits m_edits;
    QHash<QUuid, DetachedPixels> m_detached;
};
