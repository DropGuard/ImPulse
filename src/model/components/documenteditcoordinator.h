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
#include "components/savejob.h"
#include "documentdrafts.h"
#include "documentinput.h"

class Image;
class ImageStatic;
class WorkerPool;

// Per-file edit and save FIFO: queued keystrokes, continuations, saves and
// full-pixels steps share one lineage per path, with worker results applying
// back into DocumentDrafts. File loading, cache and display stay with
// DirectoryModel through the Deps callbacks.
class DocumentEditCoordinator : public QObject {
    Q_OBJECT
  public:
    using EditTransform = std::function<std::unique_ptr<const QImage>(std::shared_ptr<const QImage>)>;
    using SaveResult = SaveJob::Result;
    using SaveCompletion = std::function<void(SaveResult)>;
    using PixelCompletion = FullPixelsCoordinator::PixelCompletion;
    using ReloadCompletion = std::function<void(std::shared_ptr<Image>)>;

    struct Deps {
        std::function<DocumentInput::EntryRef(const QString &)> entryRefAt;
        std::function<DocumentInput::MirrorSnapshot(const QString &)> mirrorAt;
        std::function<QDateTime(const QString &)> listingLastModified;
        std::function<bool(const QString &)> listingContains;
        std::function<std::shared_ptr<Image>(const QString &)> cachedImage;
        std::function<DocumentInput::TaskTicket(const QString &, QObject *, PixelCompletion, DocumentInput::EntryRef)>
            createFullPixelsFlight;
        std::function<void(quint64, const DocumentInput::OperationContext &)> startFullPixels;
        std::function<void(const QString &, ReloadCompletion)> reloadAfterSave;
        std::function<bool(const std::shared_ptr<Image> &, const QString &, bool)> publishImage;
        std::function<void(const QString &)> clearForSaveRefresh;
    };

    DocumentEditCoordinator(WorkerPool &pool, DocumentDrafts &drafts, Deps deps);

    bool editImage(const QString &filePath, const EditTransform &transform);
    void afterEdits(const QString &filePath, std::function<void()> command);
    bool editPending(const QString &filePath) const;
    bool editBusy() const;
    bool savePending(const QString &filePath) const;
    bool saveBusy() const;
    void saveFile(const QString &filePath, const QString &destPath, SaveCompletion completion);
    void requestFullPixels(const QString &path, QObject *receiver, PixelCompletion completion);
    bool saveRefreshPending(const QString &path) const;
    bool deferSaveRefresh(const QString &path);
    void observeListingChanges(const std::function<bool(const QString &)> &affected);

  signals:
    void imageUpdated(const QString &filePath);
    void editFailed(const QString &filePath);
    void saveStateChanged();

  private:
    using TaskTicket = DocumentInput::TaskTicket;
    using EntryRef = DocumentInput::EntryRef;
    using OperationContext = DocumentInput::OperationContext;

    struct EditKeystroke {
        EditTransform transform;
    };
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
    struct EditStep {
        EntryRef requested;
        std::variant<EditKeystroke, Continuation, SaveStep, FullPixelsStep> action;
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
    struct EditPipeline {
        EditPipeline(EntryRef requested, const QString &path) : context(requested, path) {
        }
        bool hasActiveStep() const {
            return !std::holds_alternative<std::monostate>(active);
        }
        OperationContext context;
        std::deque<EditStep> queued;
        std::deque<EditStep> reentrant;
        std::variant<std::monostate, EditFlight, SaveFlight> active;
        bool dispatching = false;
        bool inContinuation = false;
        unsigned deliveries = 0;
    };

    void enqueueEditStep(const QString &path, EditStep step);
    void dispatchEditSteps(const QString &path);
    void retireEditPipeline(const QString &path, const std::shared_ptr<EditPipeline> &pipeline);
    std::optional<DocumentInput::InputVersion> boundInput(const QString &path, OperationContext &context,
                                                          EntryRef requested) const;
    bool startEdit(const QString &path, EditTransform transform, EditPipeline &pipeline, EntryRef requested);
    void startSave(const QString &path, const QString &destination, SaveCompletion completion, EditPipeline &pipeline,
                   EntryRef requested);
    void onEditFinished(quint64 ticket, const QString &path, const std::shared_ptr<ImageStatic> &base,
                        const QByteArray &digest, const std::shared_ptr<const QImage> &pixels);
    void onSaveFinished(quint64 ticket, const QString &path, SaveResult result, SaveJob::Receipt receipt);
    void reloadSaveImage(quint64 ticket, const QString &path, const QString &changed);
    void finishSaveRefresh(quint64 ticket, const QString &path, const QString &changed);
    void completeSave(quint64 ticket, const QString &path);
    SaveFlight *saveFor(const QString &path, quint64 ticket);
    bool landEdit(const EditFlight &flight, const QString &path, const std::shared_ptr<ImageStatic> &base,
                  const QByteArray &digest, const std::shared_ptr<const QImage> &pixels);

    WorkerPool &m_pool;
    DocumentDrafts &m_drafts;
    Deps m_deps;
    QHash<QString, std::shared_ptr<EditPipeline>> m_pipelines;
    unsigned m_deliveries = 0;
    quint64 m_nextTicket = 0;
};
