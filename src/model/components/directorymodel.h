#pragma once

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <deque>
#include <functional>
#include <optional>
#include <variant>
#include "cache/cache.h"
#include "directorymanager/directorymanager.h"
#include "documentinput.h"
#include "editdraftstore.h"
#include "fullpixelscoordinator.h"
#include "imageexportjob.h"
#include "savejob.h"
#include "scaler/scaler.h"
#include "loader/loader.h"
#include "utils/fileoperations.h"

class ImageStatic;

class DirectoryModel : public QObject {
    Q_OBJECT
  public:
    // The bridge is required, not defaulted: the model drives whichever engine
    // it is given, and reaching for the process-wide instance here made every
    // Core built with an injected bridge silently drive the global one instead.
    // The rule is the one Thumbnailer already follows (pool + bridge named at
    // the construction site).
    DirectoryModel(WorkerPool &pool, EngineBridge &bridge, QObject *parent = nullptr);
    ~DirectoryModel() override;

    // public: Core connects its scalingFinished and drives requests through it
    std::unique_ptr<Scaler> scaler;

    // The manager that owns the listing. The model's own surface is the image
    // side — cache, loader, divergence — and everything the manager decides is
    // reached through here rather than re-declared query by query: a
    // pass-through layer must be edited in triplicate and hides which layer
    // decides. Connect to the manager for listing publications and opens.
    DirectoryManager &listing() {
        return m_dirManager;
    }
    const DirectoryManager &listing() const {
        return m_dirManager;
    }

    void load(const QString &filePath, bool asyncHint);
    // The flip: one drain pass maintains the flight window — the target
    // promotes to priority 2, the direction neighbor survives at 0, everything
    // else queued dies (queued jobs have not started, so dropping them costs
    // nothing decoded) — and the display follows load()'s rules: a cache hit
    // shows instantly, a queued or running decode delivers when it lands. The
    // upgrade of a tier-1 cached image belongs to the dwell the delivered
    // frame schedules in the view, never to a submit on the load path itself.
    void loadFocused(const QString &filePath, bool forward, bool withPreload);
    // The first frame of the file the user named on this open, started while
    // the engine is still enumerating the directory — the load no longer waits
    // for the listing to land. Only the explicitly named path may take this
    // route: everything else is loaded because the listing named it, and
    // membership stays the listing's decision (the engine applies it). The
    // frame can therefore be shown for a file the landing then refuses; the
    // open's landing adopts or discards it, and discardNamed retires whatever
    // this started (frame delivery, cache) so nothing outlives the verdict.
    void loadNamed(const QString &filePath);
    // The listing refused the named file, or the open was superseded. The
    // generation bump drops a delivery still queued in front of the loader's
    // check; a decode already inside run() cannot be stopped individually (the
    // pool cancels per owner), so it finishes unobserved.
    void discardNamed(const QString &filePath);
    void preload(const QString &filePath);
    void upgradeToFull(const QString &filePath);
    // whether what is cached for the path is the tier-1 (scaled) form — the
    // upgrade decision, without decoding
    bool scaledCacheHolds(const QString &filePath) const;

    void copyFileTo(const QString &srcFile, const QString &destDirPath, bool force, FileOpResult &result);
    void moveFileTo(const QString &srcFile, const QString &destDirPath, bool force, FileOpResult &result);
    void renameEntry(const QString &oldFilePath, const QString &newName, bool force, FileOpResult &result);
    void removeFile(const QString &filePath, bool trash, FileOpResult &result);
    void removeDir(const QString &dirPath, bool trash, bool recursive, FileOpResult &result);

    // `named`: the file the user opened by path (DirectoryManager::setDirectory)
    bool setDirectory(const QString &, const QString &named = QString());

    void unload(int index);

    bool loaderBusy() const;

    // what the model already holds for the path — the draft, else the cached
    // image — or null. Never decodes: for questions about the image on
    // screen (its type, whether it plays) that must not cost a decode, and
    // whose honest answer for an undecodable file is "nothing is held".
    std::shared_ptr<Image> cachedImage(const QString &filePath) const;

    using PixelResult = FullPixelsCoordinator::PixelResult;
    using PixelCompletion = FullPixelsCoordinator::PixelCompletion;
    // Captures this path's row and directory epoch. Completion is always queued
    // to this object's thread and guarded by receiver's lifetime.
    void requestFullPixels(const QString &path, QObject *receiver, PixelCompletion completion);
    bool pixelsBusy() const;

    using EditTransform = std::function<std::unique_ptr<const QImage>(std::shared_ptr<const QImage>)>;
    // Queues one edit of the file; false when the file is not a listed row.
    // The transform runs on the pool, so it must own everything it captures.
    // Edits of one file run one at a time, each on the previous result; a
    // failure the pool reports arrives as editFailed().
    bool editImage(const QString &filePath, const EditTransform &transform);
    // Runs `command` once every edit of the file queued before it has
    // landed, at once when none is pending: a save or a discard issued
    // behind a keystroke acts on that keystroke's result, never races it.
    void afterEdits(const QString &filePath, std::function<void()> command);
    // Whether the file's edit/save pipeline is still in flight. A save keeps
    // its place until its result lands, just as an edit does.
    bool editPending(const QString &filePath) const;
    bool editBusy() const;
    bool savePending(const QString &filePath) const;
    bool saveBusy() const;
    void discardEdit(const QString &filePath);
    QList<RecoverableEdit> recoverableEdits() const;
    // Output stays pending until its queued result is applied. Explicit
    // exports finish even when the receiver disappears; only notification
    // depends on the receiver. Temporary artifacts own their file's cleanup.
    bool exportBusy() const {
        return m_exportsInFlight != 0;
    }
    using ExportCompletion = std::function<void(ImageExportJob::Artifact)>;
    void exportTemporaryPng(std::shared_ptr<const QImage> pixels, const QString &directory, int quality,
                            QObject *receiver, ExportCompletion completion);
    void exportRecoveredEdit(const QUuid &id, const QString &destPath, QObject *receiver,
                             std::function<void(bool)> completion);

    void unload(const QString &filePath);
    bool isLoaded(int index) const;
    bool isLoaded(const QString &filePath) const;
    // whether the file carries an uncommitted edit. An edit only exists as a
    // draft, so this is answered from the drafts and never decodes; asking
    // getImage()->isEdited() instead decodes an uncached file to read a flag.
    bool hasEdit(const QString &filePath) const;
    void reload(const QString &filePath);
    void unloadExcept(const QString &filePath, bool keepNearby);

    using SaveResult = SaveJob::Result;
    using SaveCompletion = std::function<void(SaveResult)>;
    // Serializes with the file's edits and commands; completion runs on this
    // object's thread after the save result has been applied.
    void saveFile(const QString &filePath, const QString &destPath, SaveCompletion completion);
  signals:
    void filesReconciled(const ListingFileChanges &changes);
    void fileModified(const QString &filePath);
    void divergenceDetected(const QString &filePath);
    // EDGE events. fileModified fires when this model observed a real change
    // (reload, or a mirror report for an entry it holds nothing about);
    // divergenceDetected fires once per (path, disk mtime) when the disk
    // moved under an entry holding uncommitted edits. The dedup lives here
    // because the mtime comparison lives here.
    void loadFailed(const QString &path);
    void sortingChanged(SortingMode);
    void imageReady(std::shared_ptr<Image> img, const QString &, bool scaled);
    void imageUpdated(const QString &filePath);
    void editDraftWriteFailed();
    void editDraftDetached();
    // an edit the pool could not compute: no draft came of it
    void editFailed(const QString &filePath);
    void saveStateChanged();

  private:
    using TaskTicket = DocumentInput::TaskTicket;
    using EntryRef = DocumentInput::EntryRef;
    using DiskStamp = DocumentInput::DiskStamp;
    using OperationContext = DocumentInput::OperationContext;

    WorkerPool &m_pool;
    DirectoryManager m_dirManager;
    Loader m_loader;
    QSet<QString> m_scaledCache; // paths whose cached image is tier-1 (scaled)
    Cache m_cache;
    struct ReloadFlight {
        quint64 ticket;
        quint64 entryId;
    };
    // Retained through UI delivery, not just while the worker is busy.
    QHash<QString, ReloadFlight> m_reloads;
    quint64 m_nextReloadTicket = 0;
    quint64 m_directoryEpoch = 0;
    EntryRef entryRefAt(const QString &path) const;
    DocumentInput::MirrorSnapshot mirrorAt(const QString &path) const;
    DocumentInput::DraftSnapshot draftAt(const QString &path) const;
    void startReload(const QString &path);
    void reloadImage(quint64 ticket, const QString &path);
    struct EditDraft {
        quint64 entryId = 0;
        QString sourcePath;
        QByteArray sourceDigest;
        std::shared_ptr<ImageStatic> image;
    };
    QHash<QUuid, EditDraft> m_edits;
    EditDraftStore m_draftStore;

    QUuid editAt(const QString &path) const;
    std::shared_ptr<ImageStatic> editedImageAt(const QString &path) const;
    void finishEdit(const QUuid &id);
    void onListingOpened();

    // A FIFO keeps its lineage through every predecessor, synchronous command
    // and completion. Full-pixels steps copy that lineage when they start.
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
    QHash<QString, std::shared_ptr<EditPipeline>> m_editPipelines;
    unsigned m_editDeliveries = 0;
    quint64 m_nextEditTicket = 0;
    int m_exportsInFlight = 0;
    QSet<QUuid> m_exportingDrafts;
    void submitExport(ImageExportJob::Request request, ExportCompletion completion);
    // the full-pixels flights, as their own owner; declared last so its pool
    // drain (its destructor) runs first when this object dies
    FullPixelsCoordinator m_fullPixels;
    void enqueueEditStep(const QString &path, EditStep step);
    void dispatchEditSteps(const QString &path);
    void retireEditPipeline(const QString &path, const std::shared_ptr<EditPipeline> &pipeline);
    // The binding preamble and the flight input startSave and startEdit spell
    // identically: observe the listing's mirror unless the source arrived
    // uncaptured, refuse when the row the request names has moved on, and
    // build the InputVersion from the mirror at hand — never from
    // SourceBinding::version(), which an uncaptured or retired source would
    // answer with a stamp and revision that are not the listing's now. The
    // caller keeps its own refusal action; nullopt means refuse.
    std::optional<DocumentInput::InputVersion> boundInput(const QString &path, OperationContext &context,
                                                          EntryRef requested) const;
    bool startEdit(const QString &path, EditTransform transform, EditPipeline &pipeline, EntryRef requested);
    void startSave(const QString &path, const QString &destination, SaveCompletion completion, EditPipeline &pipeline,
                   EntryRef requested);
    void onSaveFinished(quint64 ticket, const QString &path, SaveResult result, SaveJob::Receipt receipt);
    void reloadSaveImage(quint64 ticket, const QString &path, const QString &changed);
    bool saveRefreshPending(const QString &path) const;
    bool deferSaveRefresh(const QString &path);
    // Save reports must still name this pipeline's active save and ticket.
    SaveFlight *saveFor(const QString &path, quint64 ticket);
    // One judgment, one spelling: the path's redisplay is spoken for — a save
    // flight still owes the file its refresh, or a reload is in flight. Every
    // frame delivery and every new decode request asks this first; a delivery
    // that skips it lands a stale frame over the save's own redisplay.
    bool redisplayHeld(const QString &path) const;
    bool publishImage(const std::shared_ptr<Image> &img, const QString &path, bool scaled);
    // The load body the public entries share; `allowUnlisted` is the named
    // open's single exception to membership (loadNamed).
    void loadPathImpl(const QString &filePath, bool forward, bool withPreload, bool allowUnlisted);
    void finishSaveRefresh(quint64 ticket, const QString &path, const QString &changed);
    void completeSave(quint64 ticket, const QString &path);
    bool landEdit(const EditFlight &flight, const QString &path, const std::shared_ptr<ImageStatic> &base,
                  const QByteArray &digest, const std::shared_ptr<const QImage> &pixels);
    void onEditFinished(quint64 ticket, const QString &path, const std::shared_ptr<ImageStatic> &base,
                        const QByteArray &digest, const std::shared_ptr<const QImage> &pixels);

    // the disk mtime the last divergence announcement was made for, per path:
    // one external save surfaces as several wire/mirror cycles, and each must
    // not re-announce. Keyed by path and overwritten per divergence — bounded
    // by the listing, stale entries are harmless (mtimes only move forward).
    QHash<QString, QDateTime> m_announcedDivergences;
    // disk mtimes a stale frame was already re-decoded for: one retry each, so
    // a file rewritten faster than it decodes cannot loop the loader
    QHash<QString, QDateTime> m_staleRetried;

  private slots:
    void onImageReady(std::shared_ptr<Image> img, const QString &path, bool scaled);
    void onSortingChanged();
    void onFilesChanged(const ListingFileChanges &changes);
    void onFileModified(const QString &filePath);
};
