#include "directorymodel.h"
#include "utils/schedlog.h"

#include "components/directorymanager/enginebridge.h"
#include "editjob.h"
#include "sourcecontainers/imagestatic.h"

#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QSet>
#include <algorithm>
#include <utility>

DirectoryModel::DirectoryModel(WorkerPool &pool, EngineBridge &bridge, QObject *parent)
    : QObject(parent), scaler(std::make_unique<Scaler>(&m_cache, pool)), m_pool(pool), m_dirManager(bridge),
      m_loader(pool), m_draftStore(pool) {
    qRegisterMetaType<PixelResult>("FullPixelsJob::Result");
    qRegisterMetaType<SaveJob::Receipt>("SaveJob::Receipt");
    connect(&m_dirManager, &DirectoryManager::loaded, this, &DirectoryModel::onListingOpened);
    connect(&m_dirManager, &DirectoryManager::filesChanged, this, &DirectoryModel::onFilesChanged);
    connect(&m_dirManager, &DirectoryManager::sortingChanged, this, &DirectoryModel::onSortingChanged);
    connect(&m_draftStore, &EditDraftStore::writeFailed, this, &DirectoryModel::editDraftWriteFailed);
    connect(&m_loader, &Loader::loadFinished, this, &DirectoryModel::onImageReady);
    connect(&m_loader, &Loader::loadFailed, this, [this](const QString &path) {
        if(!redisplayHeld(path))
            emit loadFailed(path);
    });
}

DirectoryModel::~DirectoryModel() {
    m_pool.drain(PoolOwner::FullPixels);
    m_pool.cancel(PoolOwner::FullPixels);
    m_pool.waitForOwner(PoolOwner::FullPixels);
    m_loader.clearTasks();
    // an edit still queued dies unreported with the vector; one already
    // computing is waited out, so no report outlives the flights it names
    m_pool.drain(PoolOwner::Editor);
    m_pool.waitForOwner(PoolOwner::Editor);
    // Explicit writes already submitted finish, queued ones included. Their
    // reports are disconnected when this object dies; no save is cancelled.
    m_pool.waitForOwner(PoolOwner::Saver);
    m_pool.waitForOwner(PoolOwner::SaveReload);
}

// -----------------------------------------------------------------------------

void DirectoryModel::removeFile(const QString &filePath, bool trash, FileOpResult &result) {
    // no mirror write here: the engine's watch sees the change and the
    // The listing follows the watcher; the file operation does not edit it.
    if(trash)
        FileOperations::moveToTrash(filePath, result);
    else
        FileOperations::removeFile(filePath, result);
}

void DirectoryModel::renameEntry(const QString &oldPath, const QString &newName, bool force, FileOpResult &result) {
    // the disk is the only thing touched here: the watcher pairs the move into
    // one Renamed event, so an in-app rename and an external one land on the
    // mirror through the same single-event path
    FileOperations::rename(oldPath, newName, force, result);
}

void DirectoryModel::removeDir(const QString &dirPath, bool trash, bool recursive, FileOpResult &result) {
    if(trash) {
        FileOperations::moveToTrash(dirPath, result);
    } else {
        FileOperations::removeDir(dirPath, recursive, result);
    }
    if(result != FileOpResult::SUCCESS)
        return;
}

void DirectoryModel::copyFileTo(const QString &srcFile, const QString &destDirPath, bool force, FileOpResult &result) {
    FileOperations::copyFileTo(srcFile, destDirPath, force, result);
}

void DirectoryModel::moveFileTo(const QString &srcFile, const QString &destDirPath, bool force, FileOpResult &result) {
    // moving out of the watched directory surfaces as a removal event; the
    // old processEvents() ordering hack died with the local write path
    FileOperations::moveFileTo(srcFile, destDirPath, force, result);
}
// -----------------------------------------------------------------------------
bool DirectoryModel::setDirectory(const QString &path, const QString &named) {
    ++m_directoryEpoch;
    m_loader.invalidate();
    m_reloads.clear();
    m_cache.clear();
    m_scaledCache.clear();
    return m_dirManager.setDirectory(path, named);
}

void DirectoryModel::unload(int index) {
    QString filePath = m_dirManager.filePathAt(index);
    m_cache.remove(filePath);
}

void DirectoryModel::unload(const QString &filePath) {
    m_cache.remove(filePath);
}

void DirectoryModel::unloadExcept(const QString &filePath, bool keepNearby) {
    QList<QString> list;
    list << filePath;
    if(keepNearby) {
        list << m_dirManager.prevOfFile(filePath);
        list << m_dirManager.nextOfFile(filePath);
    }
    m_cache.trimTo(list);
}

bool DirectoryModel::loaderBusy() const {
    return !m_reloads.isEmpty() || m_loader.isBusy();
}

void DirectoryModel::onImageReady(std::shared_ptr<Image> img, const QString &path, bool scaled) {
    if(redisplayHeld(path)) {
        qCDebug(lcSchedModel) << "frame withheld: a save or reload owns" << path;
        return;
    }
    if(!publishImage(img, path, scaled))
        m_loader.reloadAsync(path, scaled, LoadPolicy::fromSettings());
}

bool DirectoryModel::publishImage(const std::shared_ptr<Image> &img, const QString &path, bool scaled) {
    if(editedImageAt(path))
        return true;
    if(!img) {
        emit loadFailed(path);
        return true;
    }
    // A frame decoded from bytes the disk no longer holds is not published.
    // img->lastModified() is the stat taken when the decode opened the file;
    // the disk is asked now. The race this closes: the decode read the file,
    // the file was rewritten, and the watcher's notice was applied before this
    // delivery - with nothing cached the notice had nothing to reload, so the
    // old frame landed after it and stayed. One retry per disk mtime.
    const QDateTime onDisk = m_dirManager.lastModified(path);
    if(onDisk.isValid() && onDisk != img->lastModified() && m_staleRetried.value(path) != onDisk) {
        m_staleRetried.insert(path, onDisk);
        qCDebug(lcSchedModel) << "stale frame, one retry" << path << "decoded" << img->lastModified() << "disk"
                              << onDisk;
        return false;
    }
    m_staleRetried.remove(path);
    m_cache.remove(path);
    m_cache.insert(img);
    if(scaled)
        m_scaledCache.insert(path);
    else
        m_scaledCache.remove(path);
    emit imageReady(img, path, scaled);
    return true;
}

void DirectoryModel::saveFile(const QString &filePath, const QString &destPath, SaveCompletion completion) {
    enqueueEditStep(filePath, {entryRefAt(filePath), SaveStep{destPath, std::move(completion)}});
}

std::optional<DocumentInput::InputVersion> DirectoryModel::boundInput(const QString &path, OperationContext &context,
                                                                      EntryRef requested) const {
    const auto mirror = mirrorAt(path);
    if(context.source.state() != DocumentInput::BindingState::Uncaptured)
        context.source.observe(mirror, stampFor(path));
    if(!context.source.recognizes(requested) || context.source.entry() != mirror.entry)
        return std::nullopt;
    return DocumentInput::InputVersion{mirror.entry, path, mirror.contentRevision, stampFor(path), draftAt(path)};
}

void DirectoryModel::startSave(const QString &path, const QString &destination, SaveCompletion completion,
                               OperationContext &context, EntryRef requested) {
    const auto input = boundInput(path, context, requested);
    if(!input) {
        if(completion)
            completion(SaveResult::Failed);
        return;
    }
    const QUuid id = editAt(path);
    SaveJob::Request request;
    request.sourcePath = path;
    request.destination = destination;
    request.jpegQuality = settings->JPEGSaveQuality();
    request.replacingSource = QFileInfo(path) == QFileInfo(destination);
    if(!id.isNull()) {
        const auto &draft = m_edits[id];
        request.edited = true;
        request.pixels = draft.image->getImage();
        request.sourceDigest = draft.sourceDigest;
    } else {
        const auto cached = m_dirManager.containsFile(path) ? m_cache.get(path) : nullptr;
        if(cached && cached->type() == DocumentType::ANIMATED) {
            request.copyFile = true;
        } else if(const auto image = std::dynamic_pointer_cast<ImageStatic>(cached)) {
            request.pixels = image->getImage();
        } else {
            if(completion)
                completion(SaveResult::Failed);
            return;
        }
    }
    EditFlight flight;
    flight.ticket = {++m_nextEditTicket};
    flight.saving = true;
    flight.input = std::move(*input);
    flight.replacingSource = request.replacingSource;
    flight.draftId = id;
    flight.destination = destination;
    flight.savedPixels = request.pixels;
    flight.completed = std::move(completion);
    auto job = std::make_unique<SaveJob>(flight.ticket.value, std::move(request));
    connect(job.get(), &SaveJob::finished, this,
            [this, path](quint64 ticket, SaveResult result, SaveJob::Receipt receipt) {
                onSaveFinished(ticket, path, result, std::move(receipt));
            });
    m_editFlights.insert(path, std::move(flight));
    m_pool.submit(PoolOwner::Saver, 2, std::move(job));
    emit saveStateChanged();
}

void DirectoryModel::onSaveFinished(quint64 ticket, const QString &path, SaveResult result, SaveJob::Receipt receipt) {
    const auto it = m_editFlights.find(path);
    if(it == m_editFlights.end() || it->ticket.value != ticket || !it->saving || it->saveResult)
        return;
    it->saveResult = result;
    it->saveReceipt = std::move(receipt);
    if(result == SaveResult::Saved) {
        const auto draft = m_edits.constFind(it->draftId);
        if(draft != m_edits.cend() && draft->image->getImage() == it->savedPixels)
            finishEdit(it->draftId);
        it->changedPaths.insert(it->destination);
        // A first edit may have decoded its own original without caching it.
        // Later saves must wait for that original too, not fail on a cache gap.
        if(!it->draftId.isNull() || !m_cache.contains(path))
            it->changedPaths.insert(path);
    }
    // The watch may see our commit before this report. It defers those paths
    // rather than synchronously decoding them or announcing our own save as a
    // divergence. Redisplay is full quality, but never on this thread.
    for(const auto &changed : std::as_const(it->changedPaths)) {
        if(m_dirManager.containsFile(changed) && !hasEdit(changed))
            it->refreshingPaths.insert(changed);
    }
    const auto refreshing = it->refreshingPaths;
    const QString destination = it->destination;
    for(const auto &changed : refreshing) {
        unload(changed);
        m_scaledCache.remove(changed);
        reloadSaveImage(ticket, path, changed);
        emit imageUpdated(changed);
    }
    if(result == SaveResult::Saved && destination != path && !refreshing.contains(path))
        emit imageUpdated(path);
    if(refreshing.isEmpty())
        completeSave(ticket, path);
}

bool DirectoryModel::saveRefreshPending(const QString &path) const {
    return std::any_of(m_editFlights.cbegin(), m_editFlights.cend(), [&path](const EditFlight &flight) {
        return flight.refreshingPaths.contains(path);
    });
}

// "a save or a reload owns this path's redisplay" — the judgment the frame
// path describes in prose, now spelled once instead of six ways.
bool DirectoryModel::redisplayHeld(const QString &path) const {
    return saveRefreshPending(path) || m_reloads.contains(path);
}

void DirectoryModel::reloadSaveImage(quint64 ticket, const QString &path, const QString &changed) {
    // The save owns redisplay now; a preceding F5 cannot publish over it.
    m_reloads.remove(changed);
    m_loader.reloadAsync(
        changed, false, LoadPolicy::fromSettings(), [this, ticket, path, changed](auto image, const QString &, bool) {
            const auto it = m_editFlights.constFind(path);
            if(it == m_editFlights.cend() || it->ticket.value != ticket || !it->refreshingPaths.contains(changed))
                return;
            if(!publishImage(image.value_or(nullptr), changed, false)) {
                reloadSaveImage(ticket, path, changed);
                return;
            }
            finishSaveRefresh(ticket, path, changed);
        });
}

void DirectoryModel::finishSaveRefresh(quint64 ticket, const QString &path, const QString &changed) {
    const auto it = m_editFlights.find(path);
    if(it != m_editFlights.end() && it->ticket.value == ticket && it->refreshingPaths.remove(changed) &&
       it->refreshingPaths.isEmpty())
        completeSave(ticket, path);
}

void DirectoryModel::completeSave(quint64 ticket, const QString &path) {
    const auto it = m_editFlights.find(path);
    if(it == m_editFlights.end() || it->ticket.value != ticket)
        return;
    const auto &saveResult = it->saveResult;
    if(!saveResult)
        return;
    const SaveResult result = *saveResult;
    EditFlight flight = std::move(*it);
    m_editFlights.erase(it);
    const auto pipeline = m_editPipelines.value(path);
    if(!pipeline)
        return;
    ++pipeline->deliveries;
    ++m_editDeliveries;
    // The saved input and observed encoded source are a predecessor output,
    // consumed by this FIFO, not labels retrofitted onto anonymous commands.
    pipeline->context.applySave({flight.input, flight.destination, result, flight.replacingSource, flight.saveReceipt},
                                mirrorAt(path), stampFor(path));
    QPointer<DirectoryModel> self(this);
    // Register all later work before callbacks may try to navigate. An empty
    // delivery alone is not a navigation lock (Save As may switch its view).
    dispatchEditSteps(path);
    if(!self)
        return;
    emit saveStateChanged();
    if(!self)
        return;
    if(flight.completed) {
        flight.completed(result);
        if(self.isNull())
            return;
    }
    --pipeline->deliveries;
    --m_editDeliveries;
    retireEditPipeline(path, pipeline);
}

// dirManager events

void DirectoryModel::onSortingChanged() {
    emit sortingChanged(m_dirManager.appliedSortingMode());
}

void DirectoryModel::onListingOpened() {
    bool detached = false;
    for(auto it = m_edits.begin(); it != m_edits.end(); ++it) {
        if(it->entryId != 0 && editAt(it->sourcePath) != it.key()) {
            bumpDraftRevision(it->sourcePath);
            it->entryId = 0;
            detached = true;
        }
    }
    if(detached)
        emit editDraftDetached();
}

void DirectoryModel::onFilesChanged(const ListingFileChanges &changes) {
    const auto affected = [&changes](const QString &path) {
        return changes.hasAdditions || changes.contentChanged.contains(path) ||
               std::any_of(changes.displaced.cbegin(), changes.displaced.cend(), [&path](const auto &file) {
                   return file.oldPath == path;
               });
    };
    for(auto &flight : m_fullPixelsFlights) {
        if(flight.phase == DocumentInput::ExecutionPhase::Running && affected(flight.path))
            flight.source.observe(mirrorAt(flight.path), stampFor(flight.path));
    }
    for(auto pipeline = m_editPipelines.cbegin(); pipeline != m_editPipelines.cend(); ++pipeline) {
        const auto active = m_editFlights.constFind(pipeline.key());
        // The next save supplies its own output. Its watcher publication can
        // precede the receipt and must not retire the preceding saved source.
        if(active != m_editFlights.cend() && active->saving)
            continue;
        auto &source = pipeline.value()->context.source;
        if(source.state() != DocumentInput::BindingState::Uncaptured && affected(pipeline.key()))
            source.observe(mirrorAt(pipeline.key()), stampFor(pipeline.key()));
    }
    bool detached = false;
    for(const auto &file : changes.displaced) {
        m_loader.invalidate(file.oldPath);
        m_reloads.remove(file.oldPath);
        unload(file.oldPath);
        m_announcedDivergences.remove(file.oldPath);
    }
    for(const auto &file : changes.displaced) {
        for(auto it = m_edits.begin(); it != m_edits.end(); ++it) {
            if(it->entryId != file.id)
                continue;
            if(file.newPath.isEmpty()) {
                bumpDraftRevision(it->sourcePath);
                it->entryId = 0;
                detached = true;
            } else {
                const auto oldPath = it->sourcePath;
                bumpDraftRevision(oldPath);
                bumpDraftRevision(file.newPath);
                const auto pixels = it->image->getImage();
                it->sourcePath = file.newPath;
                it->image = it->image->editedCopy(file.newPath, pixels);
                m_draftStore.write(it.key(), file.newPath, pixels);
            }
        }
    }
    if(detached)
        emit editDraftDetached();
    for(const auto &path : changes.contentChanged)
        onFileModified(path);
    emit filesReconciled(changes);
}

void DirectoryModel::onFileModified(const QString &filePath) {
    QDateTime modTime = m_dirManager.lastModified(filePath);
    if(!modTime.isValid())
        return;
    for(auto it = m_editFlights.begin(); it != m_editFlights.end(); ++it) {
        if(it->saving && (it.key() == filePath || it->destination == filePath)) {
            it->changedPaths.insert(filePath);
            return;
        }
    }
    std::shared_ptr<Image> img = editedImageAt(filePath);
    if(!img)
        img = m_cache.get(filePath);
    if(!img) {
        // nothing cached to compare against: the mirror saw it, pass it on
        emit fileModified(filePath);
        return;
    }
    if(modTime == img->lastModified())
        return; // a re-report of a state the entry already reflects — no edge
    // an edited image IS uncommitted work: the disk does not write over
    // memory, exactly as bare keys do not write over disk. reload() would
    // cache.remove() the user's edits away; the divergence is announced as
    // its own edge, once per (path, disk mtime).
    if(img->isEdited()) {
        if(m_announcedDivergences.value(filePath) != modTime) {
            m_announcedDivergences.insert(filePath, modTime);
            emit divergenceDetected(filePath);
        }
        return;
    }
    reload(filePath);
    m_announcedDivergences.remove(filePath); // any divergence is resolved
    emit fileModified(filePath);
}

bool DirectoryModel::isLoaded(int index) const {
    return isLoaded(m_dirManager.filePathAt(index));
}

bool DirectoryModel::isLoaded(const QString &filePath) const {
    return m_cache.contains(filePath) || !editAt(filePath).isNull();
}

std::shared_ptr<Image> DirectoryModel::cachedImage(const QString &filePath) const {
    if(auto edited = editedImageAt(filePath))
        return edited;
    return m_cache.get(filePath);
}

bool DirectoryModel::hasEdit(const QString &filePath) const {
    return !editAt(filePath).isNull();
}

DirectoryModel::DiskStamp DirectoryModel::stampFor(const QString &path) {
    QFileInfo info(path);
    info.refresh();
    return {info.isFile(), info.lastModified(), info.isFile() ? info.size() : -1};
}

DirectoryModel::EntryRef DirectoryModel::entryRefAt(const QString &path) const {
    return {m_directoryEpoch, m_dirManager.fileEntryAt(m_dirManager.indexOfFile(path)).id};
}

DocumentInput::MirrorSnapshot DirectoryModel::mirrorAt(const QString &path) const {
    const auto &entry = m_dirManager.fileEntryAt(m_dirManager.indexOfFile(path));
    return {{m_directoryEpoch, entry.id}, entry.contentRevision, entry.mtimeMs, static_cast<qint64>(entry.size)};
}

DocumentInput::DraftSnapshot DirectoryModel::draftAt(const QString &path) const {
    DocumentInput::DraftSnapshot snapshot;
    snapshot.revision = m_draftRevisions.value(path);
    snapshot.id = editAt(path);
    const auto draft = m_edits.constFind(snapshot.id);
    if(draft != m_edits.cend()) {
        snapshot.image = draft->image;
        snapshot.pixels = draft->image->getImage();
    }
    return snapshot;
}

void DirectoryModel::requestFullPixels(const QString &path, QObject *receiver, PixelCompletion completion) {
    // Row-bound like editImage and saveFile: while the named open's row has
    // not landed there is no identity to name, and the FIFO would carry id 0
    // through guards that only ever see two equal bogus references.
    if(entryRefAt(path).entryId == 0)
        return;
    FullPixelsFlight flight;
    flight.ticket = {++m_nextFullPixelsTicket};
    flight.requested = entryRefAt(path);
    flight.path = path;
    flight.receiver = receiver;
    flight.completion = std::move(completion);
    const auto ticket = flight.ticket;
    const auto requested = flight.requested;
    m_fullPixelsFlights.insert(ticket.value, std::move(flight));
    enqueueEditStep(path, {requested, FullPixelsStep{ticket}});
}

bool DirectoryModel::pixelsBusy() const {
    return !m_fullPixelsFlights.isEmpty();
}

void DirectoryModel::startFullPixels(quint64 ticket, const OperationContext &context) {
    auto it = m_fullPixelsFlights.find(ticket);
    if(it == m_fullPixelsFlights.end())
        return;
    if(!it->receiver) {
        retireFullPixels(ticket);
        return;
    }

    PixelResult result;
    result.path = it->path;
    if(it->requested.directoryEpoch != m_directoryEpoch) {
        result.state = FullPixelsJob::State::Cancelled;
        queueFullPixelsResult(ticket, std::move(result));
        return;
    }
    if(it->requested.entryId == 0) {
        result.state = FullPixelsJob::State::Failed;
        queueFullPixelsResult(ticket, std::move(result));
        return;
    }
    // This is a value copy. No later edit/save in the FIFO can grant this
    // already-started request a different input or replacement authorization.
    it->source = context.source;
    if(!it->source.accepts(it->requested) || !it->source.capture(mirrorAt(it->path), stampFor(it->path))) {
        result.state = FullPixelsJob::State::Cancelled;
        queueFullPixelsResult(ticket, std::move(result));
        return;
    }
    it->phase = DocumentInput::ExecutionPhase::Running;
    it->input = it->source.version(draftAt(it->path));
    const auto &draft = it->input.draft;
    // The draft is the model's own answer for this row — its pixels do not
    // depend on what the disk holds now, and the delivery's freshness checks
    // (binding state, mirror row, the disk stamp the request captured) still
    // apply. A receipt-bound request's read is for the no-draft case below.
    if(!draft.id.isNull()) {
        result.type = draft.image ? draft.image->type() : DocumentType::NONE;
        result.edited = true;
        result.pixels = draft.pixels;
        result.state =
            result.pixels && !result.pixels->isNull() ? FullPixelsJob::State::Ready : FullPixelsJob::State::Failed;
        queueFullPixelsResult(ticket, std::move(result));
        return;
    }

    const auto &stamp = it->input.stamp;
    if(draft.id.isNull() && stamp.isFile) {
        const auto cached = std::dynamic_pointer_cast<ImageStatic>(m_cache.get(it->path));
        if(cached && cached->type() == DocumentType::STATIC && !cached->isScaledResult() &&
           cached->lastModified() == stamp.modified && cached->fileSize() == stamp.size) {
            result.type = cached->type();
            result.edited = cached->isEdited();
            result.pixels = cached->getImage();
            if(result.pixels && !result.pixels->isNull()) {
                result.state = FullPixelsJob::State::Ready;
                if(!it->source.receipt()) {
                    queueFullPixelsResult(ticket, std::move(result));
                    return;
                }
                submitFullPixels(ticket);
                return;
            }
        }
    }

    submitFullPixels(ticket);
}

void DirectoryModel::submitFullPixels(quint64 ticket) {
    const auto it = m_fullPixelsFlights.constFind(ticket);
    if(it == m_fullPixelsFlights.cend())
        return;
    const auto input = it->source.version(it->input.draft);
    // The receipt-bound request decodes what the disk holds: the binding's
    // stamp-and-row guards accepted the save's observation on the UI thread,
    // and the read itself is the same one any load takes.
    auto job = std::make_unique<FullPixelsJob>(ticket, input.path, LoadPolicy::fromSettings());
    connect(
        job.get(), &FullPixelsJob::finished, this,
        [this](quint64 completedTicket, PixelResult completed) {
            finishFullPixels(completedTicket, std::move(completed));
        },
        Qt::QueuedConnection);
    m_pool.submit(PoolOwner::FullPixels, 2, std::move(job));
}

void DirectoryModel::queueFullPixelsResult(quint64 ticket, PixelResult result) {
    QMetaObject::invokeMethod(
        this,
        [this, ticket, result = std::move(result)]() mutable {
            finishFullPixels(ticket, std::move(result));
        },
        Qt::QueuedConnection);
}

bool DirectoryModel::fullPixelsStillCurrent(const FullPixelsFlight &flight) const {
    const auto mirror = mirrorAt(flight.path);
    return flight.source.state() != DocumentInput::BindingState::Retired && mirror.entry.entryId != 0 &&
           mirror.entry == flight.source.entry() && mirror.contentRevision == flight.source.contentRevision() &&
           stampFor(flight.path) == flight.source.stamp() && draftAt(flight.path) == flight.input.draft;
}

void DirectoryModel::finishFullPixels(quint64 ticket, PixelResult result) {
    auto it = m_fullPixelsFlights.find(ticket);
    if(it == m_fullPixelsFlights.end() || it->phase == DocumentInput::ExecutionPhase::Delivering ||
       it->phase == DocumentInput::ExecutionPhase::Finished)
        return;
    if(result.path != it->path) {
        result = PixelResult{};
        result.path = it->path;
        result.state = FullPixelsJob::State::Failed;
    }
    if(result.state != FullPixelsJob::State::Cancelled && it->phase == DocumentInput::ExecutionPhase::Running &&
       !fullPixelsStillCurrent(*it)) {
        result.state = FullPixelsJob::State::Cancelled;
        result.pixels.reset();
    }

    it->phase = DocumentInput::ExecutionPhase::Delivering;
    const QPointer<QObject> receiver = it->receiver;
    const PixelCompletion completion = it->completion;
    QPointer<DirectoryModel> self(this);
    if(receiver && completion)
        completion(std::move(result));
    if(self)
        self->retireFullPixels(ticket);
}

void DirectoryModel::retireFullPixels(quint64 ticket) {
    const auto it = m_fullPixelsFlights.find(ticket);
    if(it == m_fullPixelsFlights.end())
        return;
    const QString path = it->path;
    it->phase = DocumentInput::ExecutionPhase::Finished;
    m_fullPixelsFlights.erase(it);
    const bool anotherForPath =
        std::any_of(m_fullPixelsFlights.cbegin(), m_fullPixelsFlights.cend(), [&path](const FullPixelsFlight &flight) {
            return flight.path == path;
        });
    if(!anotherForPath)
        m_draftRevisions.remove(path);
}

void DirectoryModel::bumpDraftRevision(const QString &path) {
    if(std::any_of(m_fullPixelsFlights.cbegin(), m_fullPixelsFlights.cend(), [&path](const FullPixelsFlight &flight) {
           return flight.path == path;
       }))
        m_draftRevisions.insert(path, ++m_nextDraftRevision);
}

QUuid DirectoryModel::editAt(const QString &path) const {
    for(auto it = m_edits.cbegin(); it != m_edits.cend(); ++it) {
        if(it->entryId != 0 && it->sourcePath == path &&
           m_dirManager.fileEntryAt(m_dirManager.indexOfFile(path)).id == it->entryId)
            return it.key();
    }
    return {};
}

std::shared_ptr<ImageStatic> DirectoryModel::editedImageAt(const QString &path) const {
    const auto it = m_edits.constFind(editAt(path));
    return it != m_edits.cend() ? it->image : nullptr;
}

bool DirectoryModel::editImage(const QString &filePath, const EditTransform &transform) {
    const auto requested = entryRefAt(filePath);
    if(requested.entryId == 0)
        return false;
    enqueueEditStep(filePath, {requested, EditKeystroke{transform}});
    return true;
}

void DirectoryModel::afterEdits(const QString &filePath, std::function<void()> command) {
    enqueueEditStep(filePath, {entryRefAt(filePath), Continuation{std::move(command)}});
}

bool DirectoryModel::editPending(const QString &filePath) const {
    const auto pipeline = m_editPipelines.value(filePath);
    return m_editFlights.contains(filePath) ||
           (pipeline && (!pipeline->queued.empty() || !pipeline->reentrant.empty()));
}

bool DirectoryModel::editBusy() const {
    return m_editDeliveries != 0 || !m_editPipelines.isEmpty();
}

bool DirectoryModel::savePending(const QString &filePath) const {
    const auto it = m_editFlights.constFind(filePath);
    return it != m_editFlights.cend() && it->saving;
}

bool DirectoryModel::saveBusy() const {
    return std::any_of(m_editFlights.cbegin(), m_editFlights.cend(), [](const EditFlight &flight) {
        return flight.saving;
    });
}

void DirectoryModel::enqueueEditStep(const QString &path, EditStep step) {
    auto pipeline = m_editPipelines.value(path);
    // Completion delivery stays busy, but a new call after the FIFO emptied
    // is a new operation, not a queued beneficiary of the previous save.
    if(!pipeline || (!pipeline->dispatching && pipeline->deliveries != 0 && pipeline->queued.empty() &&
                     pipeline->reentrant.empty() && !m_editFlights.contains(path))) {
        pipeline = std::make_shared<EditPipeline>(step.requested, path);
        m_editPipelines.insert(path, pipeline);
    }
    if(pipeline->inContinuation)
        pipeline->reentrant.push_back(std::move(step));
    else
        pipeline->queued.push_back(std::move(step));
    dispatchEditSteps(path);
}

void DirectoryModel::dispatchEditSteps(const QString &path) {
    const auto pipeline = m_editPipelines.value(path);
    if(!pipeline || pipeline->dispatching)
        return;
    pipeline->dispatching = true;
    QPointer<DirectoryModel> self(this);
    while(!pipeline->queued.empty() && !m_editFlights.contains(path)) {
        auto step = std::move(pipeline->queued.front());
        pipeline->queued.pop_front();
        if(auto *edit = std::get_if<EditKeystroke>(&step.action)) {
            if(!startEdit(path, std::move(edit->transform), pipeline->context, step.requested)) {
                pipeline->queued.erase(std::remove_if(pipeline->queued.begin(), pipeline->queued.end(),
                                                      [](const EditStep &queued) {
                                                          return std::holds_alternative<EditKeystroke>(queued.action);
                                                      }),
                                       pipeline->queued.end());
                emit editFailed(path);
            }
        } else if(auto *continuation = std::get_if<Continuation>(&step.action)) {
            pipeline->inContinuation = true;
            if(continuation->command)
                continuation->command();
            pipeline->inContinuation = false;
            // Calls made by a continuation belong at that point in the FIFO,
            // not after the commands that were already behind it.
            while(!pipeline->reentrant.empty()) {
                pipeline->queued.push_front(std::move(pipeline->reentrant.back()));
                pipeline->reentrant.pop_back();
            }
        } else if(auto *save = std::get_if<SaveStep>(&step.action)) {
            startSave(path, save->destination, std::move(save->completion), pipeline->context, step.requested);
        } else {
            startFullPixels(std::get<FullPixelsStep>(step.action).ticket.value, pipeline->context);
        }
        if(!self)
            return;
    }
    pipeline->dispatching = false;
    retireEditPipeline(path, pipeline);
}

void DirectoryModel::retireEditPipeline(const QString &path, const std::shared_ptr<EditPipeline> &pipeline) {
    if(!pipeline->dispatching && pipeline->deliveries == 0 && pipeline->queued.empty() && pipeline->reentrant.empty() &&
       !m_editFlights.contains(path) && m_editPipelines.value(path) == pipeline)
        m_editPipelines.remove(path);
}

// Hands one keystroke to the pool. What it applies to: the draft when one
// exists, else the full-resolution original when the cache holds one decoded
// from the bytes the listing describes (a tier-1 frame is not the image), else
// nothing - and the job decodes the original itself, off this thread.
bool DirectoryModel::startEdit(const QString &path, EditTransform transform, OperationContext &context,
                               EntryRef requested) {
    const auto input = boundInput(path, context, requested);
    if(!input)
        return false;
    std::shared_ptr<ImageStatic> source = editedImageAt(path);
    const bool firstEdit = !source;
    QDateTime sourceStamp;
    if(firstEdit) {
        auto cached = std::dynamic_pointer_cast<ImageStatic>(m_cache.get(path));
        if(cached && !cached->isScaledResult() && cached->lastModified() == m_dirManager.lastModified(path)) {
            sourceStamp = cached->lastModified();
            source = std::move(cached);
        }
    }
    EditFlight flight;
    flight.ticket = {++m_nextEditTicket};
    flight.firstEdit = firstEdit;
    flight.input = std::move(*input);
    auto job = std::make_unique<EditJob>(flight.ticket.value, path, firstEdit, std::move(source), sourceStamp,
                                         LoadPolicy::fromSettings(), std::move(transform));
    connect(job.get(), &EditJob::finished, this, &DirectoryModel::onEditFinished);
    m_editFlights.insert(path, std::move(flight));
    m_pool.submit(PoolOwner::Editor, 2, std::move(job));
    return true;
}

void DirectoryModel::onEditFinished(quint64 ticket, const QString &path, const std::shared_ptr<ImageStatic> &base,
                                    const QByteArray &digest, const std::shared_ptr<const QImage> &pixels) {
    const auto it = m_editFlights.find(path);
    if(it == m_editFlights.end() || it->ticket.value != ticket)
        return;
    EditFlight flight = std::move(*it);
    m_editFlights.erase(it);
    const auto pipeline = m_editPipelines.value(path);
    if(!pipeline)
        return;
    ++pipeline->deliveries;
    ++m_editDeliveries;
    // Landing emits imageUpdated. Reentrant calls join the registered FIFO,
    // but cannot dispatch before the edit's success/failure has been applied.
    pipeline->dispatching = true;
    QPointer<DirectoryModel> self(this);
    const bool landed = pixels && base && landEdit(flight, path, base, digest, pixels);
    if(!self)
        return;
    if(!landed) {
        // Later keystrokes targeted this failed result; commands (including
        // saves and full-pixels requests) still get their turn.
        pipeline->queued.erase(std::remove_if(pipeline->queued.begin(), pipeline->queued.end(),
                                              [](const EditStep &queued) {
                                                  return std::holds_alternative<EditKeystroke>(queued.action);
                                              }),
                               pipeline->queued.end());
        emit editFailed(path);
        if(!self)
            return;
    }
    pipeline->dispatching = false;
    dispatchEditSteps(path);
    if(!self)
        return;
    --pipeline->deliveries;
    --m_editDeliveries;
    retireEditPipeline(path, pipeline);
}

bool DirectoryModel::landEdit(const EditFlight &flight, const QString &path, const std::shared_ptr<ImageStatic> &base,
                              const QByteArray &digest, const std::shared_ptr<const QImage> &pixels) {
    // the row must still be the one the keystroke was aimed at
    if(entryRefAt(path) != flight.input.entry)
        return false;
    QUuid id = editAt(path);
    EditDraft draft;
    if(flight.firstEdit) {
        if(!id.isNull() || digest.isEmpty())
            return false;
        draft.entryId = flight.input.entry.entryId;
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
    bumpDraftRevision(path);
    m_draftStore.write(id, path, pixels);
    emit imageUpdated(path);
    return true;
}

void DirectoryModel::finishEdit(const QUuid &id) {
    const auto draft = m_edits.constFind(id);
    if(draft != m_edits.cend())
        bumpDraftRevision(draft->sourcePath);
    m_edits.remove(id);
    m_draftStore.remove(id);
}

void DirectoryModel::discardEdit(const QString &filePath) {
    const auto id = editAt(filePath);
    if(!id.isNull()) {
        finishEdit(id);
        unload(filePath);
        m_scaledCache.remove(filePath);
        emit imageUpdated(filePath);
    }
}

QList<RecoverableEdit> DirectoryModel::recoverableEdits() const {
    auto edits = m_draftStore.recoverable();
    edits.removeIf([this](const auto &edit) {
        return m_edits.contains(edit.id);
    });
    for(auto it = m_edits.cbegin(); it != m_edits.cend(); ++it) {
        if(it->entryId == 0)
            edits.append({it.key(), it->sourcePath});
    }
    return edits;
}

bool DirectoryModel::exportRecoveredEdit(const QUuid &id, const QString &destPath) {
    const auto it = m_edits.constFind(id);
    if(it != m_edits.cend() && it->entryId != 0)
        return false;
    const QImage pixels = it == m_edits.cend() ? m_draftStore.read(id) : *it->image->getImage();
    if(pixels.isNull() || !EditDraftStore::exportNew(pixels, destPath))
        return false;
    finishEdit(id);
    return true;
}

void DirectoryModel::load(const QString &filePath, bool asyncHint) {
    if(auto edited = editedImageAt(filePath)) {
        emit imageReady(edited, filePath, false);
        return;
    }
    if(!m_dirManager.containsFile(filePath) || redisplayHeld(filePath))
        return;
    if(!m_cache.contains(filePath)) {
        if(!asyncHint)
            startReload(filePath); // full quality, but never on the UI thread
        else if(!m_loader.isLoading(filePath))
            m_loader.loadAsyncPriority(filePath, LoadPolicy::fromSettings());
    } else {
        // instant display from cache. The upgrade of a tier-1 cached image is
        // NOT submitted here: the delivery below carries the scaled flag, and
        // the dwell that reply schedules in the view is the one gate every
        // upgrade passes — upgradeToFull remains its executor.
        emit imageReady(m_cache.get(filePath), filePath, m_scaledCache.contains(filePath));
    }
}

void DirectoryModel::reload(const QString &filePath) {
    for(auto it = m_editFlights.begin(); it != m_editFlights.end(); ++it) {
        if(it->saving && (it.key() == filePath || it->destination == filePath)) {
            it->changedPaths.insert(filePath);
            return; // the save's own full-quality redisplay will follow
        }
    }
    if(auto edited = editedImageAt(filePath)) {
        emit imageReady(edited, filePath, false);
        return;
    }
    if(m_cache.contains(filePath))
        startReload(filePath);
}

void DirectoryModel::startReload(const QString &path) {
    if(redisplayHeld(path))
        return;
    const quint64 entryId = m_dirManager.fileEntryAt(m_dirManager.indexOfFile(path)).id;
    if(entryId == 0)
        return;
    const quint64 ticket = ++m_nextReloadTicket;
    m_reloads.insert(path, {ticket, entryId});
    unload(path);
    m_scaledCache.remove(path);
    reloadImage(ticket, path);
}

void DirectoryModel::reloadImage(quint64 ticket, const QString &path) {
    m_loader.reloadAsync(
        path, false, LoadPolicy::fromSettings(), [this, ticket, path](auto image, const QString &, bool) {
            auto it = m_reloads.constFind(path);
            if(it == m_reloads.cend() || it->ticket != ticket)
                return;
            if(m_dirManager.fileEntryAt(m_dirManager.indexOfFile(path)).id != it->entryId || saveRefreshPending(path)) {
                m_reloads.remove(path);
                return;
            }
            if(auto edited = editedImageAt(path))
                emit imageReady(edited, path, false);
            else if(!publishImage(image.value_or(nullptr), path, false)) {
                reloadImage(ticket, path);
                return;
            }
            // Publishing can synchronously start other work. Retire only this
            // request, after the view has received its result (or failure).
            it = m_reloads.constFind(path);
            if(it != m_reloads.cend() && it->ticket == ticket)
                m_reloads.remove(path);
        });
}

void DirectoryModel::loadFocused(const QString &filePath, bool forward, bool withPreload) {
    loadPathImpl(filePath, forward, withPreload, false);
}

void DirectoryModel::loadNamed(const QString &filePath) {
    // no direction and no neighbour to preload: the listing that would name
    // them is exactly what this load does not wait for
    loadPathImpl(filePath, true, false, true);
}

void DirectoryModel::discardNamed(const QString &filePath) {
    m_loader.invalidate(filePath);
    unload(filePath);
    m_scaledCache.remove(filePath);
}

void DirectoryModel::loadPathImpl(const QString &filePath, bool forward, bool withPreload, bool allowUnlisted) {
    if(auto edited = editedImageAt(filePath)) {
        emit imageReady(edited, filePath, false);
        return;
    }
    if((!allowUnlisted && !m_dirManager.containsFile(filePath)) || redisplayHeld(filePath))
        return;
    QSet<QString> window;
    window.insert(filePath);
    QString neighbor;
    if(withPreload) {
        neighbor = forward ? m_dirManager.nextOfFile(filePath) : m_dirManager.prevOfFile(filePath);
        if(!neighbor.isEmpty())
            window.insert(neighbor);
    }
    // the flip window drains the flight's queue even when the target's pixels
    // are already held; a cached target takes no fresh tier-1 decode, whose
    // delivery would replace the held pixels with scaled ones and force a
    // full re-decode through the upgrade leg
    m_loader.loadWindow(filePath, window, LoadPolicy::fromSettings(), !m_cache.contains(filePath));
    // the direction neighbor no earlier flip submitted
    if(!neighbor.isEmpty())
        preload(neighbor);
    if(m_cache.contains(filePath)) {
        // instant display from cache. The upgrade of a tier-1 cached image is
        // NOT submitted here: the delivery below carries the scaled flag, and
        // the dwell that reply schedules in the view is the one gate every
        // upgrade passes — submitting the full decode here made a flip onto a
        // preloaded neighbour upgrade immediately, so whether a file passed
        // mid-flight got a full decode depended on whether its preload
        // happened to land before the flip (measured red on Windows, where it
        // did, against green on Linux, where it did not).
        // upgradeToFull remains the dwell's executor.
        emit imageReady(m_cache.get(filePath), filePath, m_scaledCache.contains(filePath));
    }
}

void DirectoryModel::preload(const QString &filePath) {
    if(m_dirManager.containsFile(filePath) && !m_cache.contains(filePath) && !redisplayHeld(filePath))
        m_loader.loadAsync(filePath, LoadPolicy::fromSettings()); // tier-1 scaled
}

bool DirectoryModel::scaledCacheHolds(const QString &filePath) const {
    return m_scaledCache.contains(filePath);
}

// tier-2: full-res re-decode of a tier-1 cached image
void DirectoryModel::upgradeToFull(const QString &filePath) {
    // the three conditions are pure queries; evaluated apart so a refusal names which one held it
    const bool listed = m_dirManager.containsFile(filePath);
    const bool loading = listed && m_loader.isLoading(filePath);
    const bool scaledCached = m_scaledCache.contains(filePath);
    if(listed && !loading && scaledCached)
        m_loader.loadAsyncFull(filePath, LoadPolicy::fromSettings());
    else
        qCDebug(lcSchedModel) << "upgrade refused" << filePath << "listed" << listed << "loading" << loading
                              << "scaledCached" << scaledCached;
}
