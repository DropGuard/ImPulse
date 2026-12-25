#pragma once

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

#include "components/fullpixelscoordinator.h"
#include "documentexportqueue.h"
#include "components/savejob.h"
#include "documentdrafts.h"
#include "documentinput.h"

class Image;
class ImageStatic;
class WorkerPool;
struct ListingFileChanges;

// Owns per-file document-operation ordering and save completion. The host
// supplies current listing/cache observations and services image refreshes;
// draft persistence, pixel reads and explicit exports remain internal helpers.
class DocumentOperations : public QObject {
    Q_OBJECT
  public:
    using EditTransform = std::function<std::unique_ptr<const QImage>(std::shared_ptr<const QImage>)>;
    using SaveResult = SaveJob::Result;
    using SaveCompletion = std::function<void(SaveResult)>;
    using PixelResult = FullPixelsCoordinator::PixelResult;
    using PixelCompletion = FullPixelsCoordinator::PixelCompletion;
    // DirectoryModel supplies owner-thread listing/cache observations. On save,
    // this service owns the changed-path barrier; it requests refresh through
    // the host, which owns Loader/cache/publication. Completion means the refresh
    // request settled, whether or not a frame was shown.
    struct Deps {
        using RefreshCompletion = std::function<void()>;
        std::function<DocumentInput::MirrorSnapshot(const QString &)> mirrorAt;
        std::function<std::shared_ptr<Image>(const QString &)> cachedImage;
        std::function<void(const QString &, RefreshCompletion)> requestSaveRefresh;
        std::function<void(const QString &)> evictCachedImage;
    };

    DocumentOperations(WorkerPool &pool, Deps deps);
    ~DocumentOperations() override;

    bool hasEdit(const QString &path) const;
    void undoEdit(const QString &path);
    void discardEdit(const QString &path);
    QList<RecoverableEdit> recoverableEdits() const;
    bool pixelsBusy() const;
    bool exportBusy() const;
    using ExportCompletion = DocumentExportQueue::Completion;
    void exportTemporaryPng(std::shared_ptr<const QImage> pixels, const QString &directory, int quality,
                            QObject *receiver, ExportCompletion completion);
    void exportRecoveredEdit(const QUuid &id, const QString &destPath, QObject *receiver,
                             std::function<void(bool)> completion);

    bool editImage(const QString &filePath, EditTransform transform);
    void afterEdits(const QString &filePath, std::function<void()> command);
    bool editPending(const QString &filePath) const;
    bool editBusy() const;
    bool savePending(const QString &filePath) const;
    bool saveBusy() const;
    void saveFile(const QString &filePath, const QString &destPath, SaveCompletion completion);
    // False rejects the request synchronously. Accepted requests deliver once
    // through the GUI queue while both the receiver and this owner live.
    bool requestFullPixels(const QString &path, QObject *receiver, PixelCompletion completion);

  signals:
    void imageUpdated(const QString &filePath);
    void undoLimitReached(const QString &path);
    void editFailed(const QString &filePath);
    void saveStateChanged();
    void draftWriteFailed();
    void draftDetached();

  private:
    friend class DirectoryModel;

    void onListingOpened();
    void onFilesChanged(const ListingFileChanges &changes);
    bool deferSaveRefresh(const QString &path);
    std::shared_ptr<ImageStatic> editedImageAt(const QString &path) const;

    using TaskTicket = DocumentInput::TaskTicket;
    using EntryRef = DocumentInput::EntryRef;
    using SourceBinding = DocumentInput::SourceBinding;

    struct EditKeystroke {
        EditTransform transform;
    };
    struct UndoStep {};
    struct Continuation {
        std::function<void()> command;
    };
    struct SaveStep {
        QString destination;
        SaveCompletion completion;
    };
    struct FullPixelsStep {
        TaskTicket ticket;
    };
    struct OperationStep {
        EntryRef requested;
        std::variant<EditKeystroke, UndoStep, Continuation, SaveStep, FullPixelsStep> action;
    };
    struct EditFlight {
        TaskTicket ticket;
        DocumentInput::InputVersion input;
        bool firstEdit = false;
    };
    struct SaveWriting {
        QUuid draftId;
        std::shared_ptr<const QImage> pixels;
        QSet<QString> changedPaths;
    };
    struct SaveRefreshing {
        SaveResult result = SaveResult::Failed;
        SaveJob::Receipt receipt;
        QSet<QString> paths;
    };
    struct SaveFlight {
        TaskTicket ticket;
        DocumentInput::InputVersion input;
        bool replacingSource = false;
        QString destination;
        SaveCompletion completed;
        std::variant<SaveWriting, SaveRefreshing> phase;
    };
    struct Pipeline {
        Pipeline(EntryRef requested, const QString &path) : source(requested, path) {
        }
        bool hasActiveStep() const {
            return !std::holds_alternative<std::monostate>(active);
        }
        SourceBinding source;
        std::deque<OperationStep> queued;
        std::deque<OperationStep> reentrant;
        std::variant<std::monostate, EditFlight, SaveFlight> active;
        bool dispatching = false;
        bool inContinuation = false;
        unsigned deliveries = 0;
    };

    void observeListingChanges(const std::function<bool(const QString &)> &affected);
    void enqueue(const QString &path, OperationStep step);
    void dispatch(const QString &path);
    void retirePipeline(const QString &path, const std::shared_ptr<Pipeline> &pipeline);
    std::optional<DocumentInput::InputVersion> boundInput(const QString &path, SourceBinding &source,
                                                          EntryRef requested) const;
    void rejectEdit(const QString &path, Pipeline &pipeline);
    void applyUndo(const QString &path, EntryRef requested);
    bool startEdit(const QString &path, EditKeystroke edit, Pipeline &pipeline, EntryRef requested);
    void startSave(const QString &path, const QString &destination, SaveCompletion completion, Pipeline &pipeline,
                   EntryRef requested);
    void onEditFinished(quint64 ticket, const QString &path, const std::shared_ptr<ImageStatic> &base,
                        const QByteArray &digest, const std::shared_ptr<const QImage> &pixels);
    void onSaveFinished(quint64 ticket, const QString &path, SaveResult result, SaveJob::Receipt receipt);
    void finishSaveRefresh(quint64 ticket, const QString &path, const QString &changed);
    void completeSave(quint64 ticket, const QString &path);
    SaveFlight *saveFor(const QString &path, quint64 ticket);
    WorkerPool &m_pool;
    const Deps m_deps;
    DocumentDrafts m_drafts;
    DocumentExportQueue m_exports;
    FullPixelsCoordinator m_fullPixels;
    QHash<QString, std::shared_ptr<Pipeline>> m_pipelines;
    unsigned m_deliveries = 0;
    quint64 m_nextTicket = 0;
};
