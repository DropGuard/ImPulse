#include "directorymodel.h"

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
        if(!saveRefreshPending(path) && !m_reloads.contains(path))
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
bool DirectoryModel::setDirectory(const QString &path) {
    ++m_directoryEpoch;
    m_loader.invalidate();
    m_reloads.clear();
    m_cache.clear();
    m_scaledCache.clear();
    return m_dirManager.setDirectory(path);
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
    if(saveRefreshPending(path) || m_reloads.contains(path))
        return;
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
    afterEdits(filePath, [this, filePath, destPath, completion = std::move(completion)]() mutable {
        startSave(filePath, destPath, std::move(completion));
    });
}

void DirectoryModel::startSave(const QString &path, const QString &destination, SaveCompletion completion) {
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
    flight.ticket = ++m_nextEditTicket;
    flight.saving = true;
    flight.entryId = m_dirManager.fileEntryAt(m_dirManager.indexOfFile(path)).id;
    flight.directoryEpoch = m_directoryEpoch;
    flight.replacingSource = request.replacingSource;
    flight.draftId = id;
    flight.destination = destination;
    flight.savedPixels = request.pixels;
    flight.completed = std::move(completion);
    auto job = std::make_unique<SaveJob>(flight.ticket, std::move(request));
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
    if(it == m_editFlights.end() || it->ticket != ticket || !it->saving || it->saveResult)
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

void DirectoryModel::reloadSaveImage(quint64 ticket, const QString &path, const QString &changed) {
    // The save owns redisplay now; a preceding F5 cannot publish over it.
    m_reloads.remove(changed);
    m_loader.reloadAsync(
        changed, false, LoadPolicy::fromSettings(), [this, ticket, path, changed](auto image, const QString &, bool) {
            const auto it = m_editFlights.constFind(path);
            if(it == m_editFlights.cend() || it->ticket != ticket || !it->refreshingPaths.contains(changed))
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
    if(it != m_editFlights.end() && it->ticket == ticket && it->refreshingPaths.remove(changed) &&
       it->refreshingPaths.isEmpty())
        completeSave(ticket, path);
}

void DirectoryModel::completeSave(quint64 ticket, const QString &path) {
    const auto it = m_editFlights.find(path);
    if(it == m_editFlights.end() || it->ticket != ticket)
        return;
    const auto &saveResult = it->saveResult;
    if(!saveResult)
        return;
    const SaveResult result = *saveResult;
    EditFlight flight = std::move(*it);
    m_editFlights.erase(it);
    // Only commands actually queued behind this successful source save may
    // follow its replacement row. Never rebind every request sharing a path.
    const auto &receipt = flight.saveReceipt;
    if(result == SaveResult::Saved && flight.replacingSource && flight.entryId != 0 &&
       flight.directoryEpoch == m_directoryEpoch && receipt.path == flight.destination && receipt.modified.isValid() &&
       receipt.size >= 0 && !receipt.digest.isEmpty()) {
        for(const auto &step : flight.queued) {
            auto pixels = m_fullPixelsFlights.find(step.fullPixelsTicket);
            if(pixels == m_fullPixelsFlights.end() || pixels->started || pixels->contentChanged ||
               pixels->directoryEpoch != flight.directoryEpoch || pixels->entryId != flight.entryId ||
               pixels->path != path)
                continue;
            pixels->saveReceipt = receipt;
            pixels->diskStamp = {true, receipt.modified, receipt.size};
            pixels->saveIdentityPending = true;
            const int index = m_dirManager.indexOfFile(path);
            if(index >= 0) {
                const auto &entry = m_dirManager.fileEntryAt(index);
                pixels->contentRevision = entry.contentRevision;
                pixels->awaitingMirrorCatchup = !mirrorMatchesStamp(entry, pixels->diskStamp);
            }
            catchUpSavedIdentity(*pixels);
        }
    }
    // Register later work before the completion can try to navigate: a new
    // edit queued during Save As must not be discarded by switching files.
    for(auto &step : flight.queued)
        enqueueEditStep(path, std::move(step));
    emit saveStateChanged();
    if(flight.completed)
        flight.completed(result);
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
    bool detached = false;
    for(const auto &file : changes.displaced) {
        for(auto &flight : m_fullPixelsFlights) {
            if(!flight.saveReceipt || flight.directoryEpoch != m_directoryEpoch || flight.path != file.oldPath ||
               flight.entryId != file.id)
                continue;
            if(!catchUpSavedIdentity(flight)) {
                flight.contentChanged = true;
                flight.saveIdentityPending = false;
            }
        }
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
    for(const auto &path : changes.contentChanged) {
        const int index = m_dirManager.indexOfFile(path);
        if(index >= 0) {
            const auto &entry = m_dirManager.fileEntryAt(index);
            for(auto flight = m_fullPixelsFlights.begin(); flight != m_fullPixelsFlights.end(); ++flight) {
                if((!flight->started && !flight->saveReceipt) || flight->contentChanged ||
                   flight->directoryEpoch != m_directoryEpoch || flight->path != path || flight->entryId != entry.id ||
                   flight->contentRevision == entry.contentRevision)
                    continue;
                // The mirror can publish an older intermediate write before
                // catching up. While the captured disk is unchanged, advance
                // through those notices until its exact stamp is published.
                // After catch-up, any further content change retires the flight.
                if(flight->awaitingMirrorCatchup && entry.contentRevision > flight->contentRevision &&
                   stampFor(path) == flight->diskStamp) {
                    flight->contentRevision = entry.contentRevision;
                    if(mirrorMatchesStamp(entry, flight->diskStamp)) {
                        flight->awaitingMirrorCatchup = false;
                        flight->saveIdentityPending = false;
                    }
                } else {
                    flight->contentChanged = true;
                }
            }
        }
        onFileModified(path);
    }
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

bool DirectoryModel::mirrorMatchesStamp(const FSEntry &entry, const DiskStamp &stamp) {
    return stamp.isFile && stamp.modified.isValid() && stamp.size >= 0 &&
           entry.size == static_cast<std::uintmax_t>(stamp.size) && entry.mtimeMs == stamp.modified.toMSecsSinceEpoch();
}

void DirectoryModel::requestFullPixels(const QString &path, QObject *receiver, PixelCompletion completion) {
    const int index = m_dirManager.indexOfFile(path);
    FullPixelsFlight flight;
    flight.ticket = ++m_nextFullPixelsTicket;
    flight.directoryEpoch = m_directoryEpoch;
    flight.entryId = index >= 0 ? m_dirManager.fileEntryAt(index).id : 0;
    flight.path = path;
    flight.receiver = receiver;
    flight.completion = std::move(completion);
    const quint64 ticket = flight.ticket;
    m_fullPixelsFlights.insert(ticket, std::move(flight));
    enqueueEditStep(path, {{},
                           [this, ticket] {
                               startFullPixels(ticket);
                           },
                           ticket});
}

bool DirectoryModel::pixelsBusy() const {
    return !m_fullPixelsFlights.isEmpty();
}

bool DirectoryModel::catchUpSavedIdentity(FullPixelsFlight &flight) {
    if(!flight.saveIdentityPending || flight.contentChanged || flight.directoryEpoch != m_directoryEpoch)
        return false;
    if(!(stampFor(flight.path) == flight.diskStamp)) {
        flight.contentChanged = true;
        flight.saveIdentityPending = false;
        return false;
    }
    const int index = m_dirManager.indexOfFile(flight.path);
    if(index < 0)
        return false;
    const auto &entry = m_dirManager.fileEntryAt(index);
    if(!mirrorMatchesStamp(entry, flight.diskStamp))
        return false;
    flight.entryId = entry.id;
    flight.contentRevision = entry.contentRevision;
    flight.awaitingMirrorCatchup = false;
    // Exact catch-up consumes the authorization even when the engine retained
    // the old ID. No later same-stamp replacement may reuse this save.
    flight.saveIdentityPending = false;
    return true;
}

void DirectoryModel::startFullPixels(quint64 ticket) {
    auto it = m_fullPixelsFlights.find(ticket);
    if(it == m_fullPixelsFlights.end())
        return;
    if(!it->receiver) {
        retireFullPixels(ticket);
        return;
    }

    PixelResult result;
    result.path = it->path;
    if(it->directoryEpoch != m_directoryEpoch) {
        result.state = FullPixelsJob::State::Cancelled;
        queueFullPixelsResult(ticket, std::move(result));
        return;
    }
    if(it->entryId == 0) {
        result.state = FullPixelsJob::State::Failed;
        queueFullPixelsResult(ticket, std::move(result));
        return;
    }
    catchUpSavedIdentity(*it);
    const int index = m_dirManager.indexOfFile(it->path);
    if(it->contentChanged || index < 0 || m_dirManager.fileEntryAt(index).id != it->entryId ||
       (it->saveReceipt && !(stampFor(it->path) == it->diskStamp))) {
        result.state = FullPixelsJob::State::Cancelled;
        queueFullPixelsResult(ticket, std::move(result));
        return;
    }

    const auto &entry = m_dirManager.fileEntryAt(index);
    it->started = true;
    it->contentRevision = entry.contentRevision;
    if(!it->saveReceipt)
        it->diskStamp = stampFor(it->path);
    it->awaitingMirrorCatchup = !mirrorMatchesStamp(entry, it->diskStamp);
    it->draftRevision = m_draftRevisions.value(it->path);
    it->draftId = editAt(it->path);
    if(!it->draftId.isNull()) {
        const auto draft = m_edits.constFind(it->draftId);
        if(draft == m_edits.cend()) {
            result.state = FullPixelsJob::State::Cancelled;
        } else {
            it->draftImage = draft->image;
            it->draftPixels = draft->image->getImage();
            result.type = draft->image->type();
            result.edited = true;
            result.pixels = it->draftPixels;
            result.state =
                result.pixels && !result.pixels->isNull() ? FullPixelsJob::State::Ready : FullPixelsJob::State::Failed;
        }
        if(result.state != FullPixelsJob::State::Ready || !it->saveReceipt) {
            queueFullPixelsResult(ticket, std::move(result));
            return;
        }
    }

    if(it->draftId.isNull() && it->diskStamp.isFile) {
        const auto cached = std::dynamic_pointer_cast<ImageStatic>(m_cache.get(it->path));
        if(cached && cached->type() == DocumentType::STATIC && !cached->isScaledResult() &&
           cached->lastModified() == it->diskStamp.modified && cached->fileSize() == it->diskStamp.size) {
            result.type = cached->type();
            result.edited = cached->isEdited();
            result.pixels = cached->getImage();
            if(result.pixels && !result.pixels->isNull()) {
                result.state = FullPixelsJob::State::Ready;
                if(!it->saveReceipt) {
                    queueFullPixelsResult(ticket, std::move(result));
                    return;
                }
            }
        }
    }

    submitFullPixels(ticket, std::move(result));
}

void DirectoryModel::submitFullPixels(quint64 ticket, PixelResult held) {
    const auto it = m_fullPixelsFlights.constFind(ticket);
    if(it == m_fullPixelsFlights.cend())
        return;
    const QByteArray digest = it->saveReceipt ? it->saveReceipt->digest : QByteArray{};
    const quint64 entryId = it->entryId;
    auto job = std::make_unique<FullPixelsJob>(ticket, it->path, LoadPolicy::fromSettings(), digest, std::move(held));
    connect(
        job.get(), &FullPixelsJob::finished, this,
        [this, entryId](quint64 completedTicket, PixelResult completed) {
            const auto flight = m_fullPixelsFlights.constFind(completedTicket);
            if(completed.state == FullPixelsJob::State::Ready && flight != m_fullPixelsFlights.cend() &&
               flight->saveReceipt && flight->entryId != entryId && fullPixelsStillCurrent(*flight)) {
                // A replacement row landed after this verification was sent.
                // Verify again after that publication; a same-stamp external
                // file must not borrow the earlier worker's proof. Keep pixels.
                submitFullPixels(completedTicket, std::move(completed));
                return;
            }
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
    if(flight.directoryEpoch != m_directoryEpoch)
        return false;
    const int index = m_dirManager.indexOfFile(flight.path);
    if(index < 0)
        return false;
    const auto &entry = m_dirManager.fileEntryAt(index);
    if(entry.id != flight.entryId)
        return false;
    if(!(stampFor(flight.path) == flight.diskStamp))
        return false;
    if(flight.contentChanged || entry.contentRevision != flight.contentRevision)
        return false;
    if(m_draftRevisions.value(flight.path) != flight.draftRevision)
        return false;
    const QUuid currentDraftId = editAt(flight.path);
    if(currentDraftId != flight.draftId)
        return false;
    if(!flight.draftId.isNull()) {
        const auto draft = m_edits.constFind(flight.draftId);
        if(draft == m_edits.cend() || draft->image != flight.draftImage ||
           draft->image->getImage() != flight.draftPixels)
            return false;
    }
    return true;
}

void DirectoryModel::finishFullPixels(quint64 ticket, PixelResult result) {
    auto it = m_fullPixelsFlights.find(ticket);
    if(it == m_fullPixelsFlights.end())
        return;
    if(result.path != it->path) {
        result = PixelResult{};
        result.path = it->path;
        result.state = FullPixelsJob::State::Failed;
    }
    if(result.state != FullPixelsJob::State::Cancelled && it->started && !fullPixelsStillCurrent(*it)) {
        result.state = FullPixelsJob::State::Cancelled;
        result.pixels.reset();
    }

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
    if(m_dirManager.fileEntryAt(m_dirManager.indexOfFile(filePath)).id == 0)
        return false;
    enqueueEditStep(filePath, {transform, {}});
    return true;
}

void DirectoryModel::afterEdits(const QString &filePath, std::function<void()> command) {
    enqueueEditStep(filePath, {{}, std::move(command)});
}

bool DirectoryModel::editPending(const QString &filePath) const {
    return m_editFlights.contains(filePath);
}

bool DirectoryModel::editBusy() const {
    return !m_editFlights.isEmpty();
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

// A step joins the file's flight when one is in the air; otherwise a command
// runs now and a keystroke takes off.
void DirectoryModel::enqueueEditStep(const QString &path, EditStep step) {
    const auto flight = m_editFlights.find(path);
    if(flight != m_editFlights.end()) {
        flight->queued.push_back(std::move(step));
        return;
    }
    if(step.command) {
        step.command();
        return;
    }
    if(!startEdit(path, std::move(step.transform)))
        emit editFailed(path);
}

// Hands one keystroke to the pool. What it applies to: the draft when one
// exists, else the full-resolution original when the cache holds one decoded
// from the bytes the listing describes (a tier-1 frame is not the image), else
// nothing - and the job decodes the original itself, off this thread.
bool DirectoryModel::startEdit(const QString &path, EditTransform transform) {
    const quint64 entryId = m_dirManager.fileEntryAt(m_dirManager.indexOfFile(path)).id;
    if(entryId == 0)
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
    flight.ticket = ++m_nextEditTicket;
    flight.firstEdit = firstEdit;
    flight.entryId = entryId;
    auto job = std::make_unique<EditJob>(flight.ticket, path, firstEdit, std::move(source), sourceStamp,
                                         LoadPolicy::fromSettings(), std::move(transform));
    connect(job.get(), &EditJob::finished, this, &DirectoryModel::onEditFinished);
    m_editFlights.insert(path, std::move(flight));
    m_pool.submit(PoolOwner::Editor, 2, std::move(job));
    return true;
}

// The report frees the file: the flight leaves the table before anything
// queued behind it is replayed, so a command that issues commands of its own
// (a save that switches files discards) runs them now instead of queueing
// them behind itself.
void DirectoryModel::onEditFinished(quint64 ticket, const QString &path, const std::shared_ptr<ImageStatic> &base,
                                    const QByteArray &digest, const std::shared_ptr<const QImage> &pixels) {
    const auto it = m_editFlights.find(path);
    if(it == m_editFlights.end() || it->ticket != ticket)
        return;
    EditFlight flight = std::move(*it);
    m_editFlights.erase(it);
    std::deque<EditStep> rest = std::move(flight.queued);
    if(!(pixels && base && landEdit(flight, path, base, digest, pixels))) {
        // the keystrokes queued behind a failed one were aimed at its result
        // and go with it; the commands behind it still run
        std::deque<EditStep> commands;
        for(auto &step : rest)
            if(step.command)
                commands.push_back(std::move(step));
        rest = std::move(commands);
        emit editFailed(path);
    }
    for(auto &step : rest)
        enqueueEditStep(path, std::move(step));
}

bool DirectoryModel::landEdit(const EditFlight &flight, const QString &path, const std::shared_ptr<ImageStatic> &base,
                              const QByteArray &digest, const std::shared_ptr<const QImage> &pixels) {
    // the row must still be the one the keystroke was aimed at
    if(m_dirManager.fileEntryAt(m_dirManager.indexOfFile(path)).id != flight.entryId)
        return false;
    QUuid id = editAt(path);
    EditDraft draft;
    if(flight.firstEdit) {
        if(!id.isNull() || digest.isEmpty())
            return false;
        draft.entryId = flight.entryId;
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
    load(filePath, asyncHint, true); // tier-1 by default
}

void DirectoryModel::load(const QString &filePath, bool asyncHint, bool scaled) {
    if(auto edited = editedImageAt(filePath)) {
        emit imageReady(edited, filePath, false);
        return;
    }
    if(!m_dirManager.containsFile(filePath) || m_reloads.contains(filePath) || saveRefreshPending(filePath))
        return;
    if(!m_cache.contains(filePath)) {
        if(!asyncHint)
            startReload(filePath); // full quality, but never on the UI thread
        else if(!m_loader.isLoading(filePath))
            m_loader.loadAsyncPriority(filePath, LoadPolicy::fromSettings());
    } else {
        bool cachedScaled = m_scaledCache.contains(filePath);
        // instant display from cache; a tier-1 cached image upgrades to full
        if(cachedScaled && scaled)
            m_loader.loadAsyncFull(filePath, LoadPolicy::fromSettings());
        emit imageReady(m_cache.get(filePath), filePath, cachedScaled);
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
    if(m_reloads.contains(path) || saveRefreshPending(path))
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
    if(auto edited = editedImageAt(filePath)) {
        emit imageReady(edited, filePath, false);
        return;
    }
    if(!m_dirManager.containsFile(filePath) || m_reloads.contains(filePath) || saveRefreshPending(filePath))
        return;
    QSet<QString> window;
    window.insert(filePath);
    QString neighbor;
    if(withPreload) {
        neighbor = forward ? m_dirManager.nextOfFile(filePath) : m_dirManager.prevOfFile(filePath);
        if(!neighbor.isEmpty())
            window.insert(neighbor);
    }
    m_loader.loadWindow(filePath, window, LoadPolicy::fromSettings());
    // the direction neighbor no earlier flip submitted
    if(!neighbor.isEmpty())
        preload(neighbor);
    if(m_cache.contains(filePath)) {
        bool cachedScaled = m_scaledCache.contains(filePath);
        if(cachedScaled)
            m_loader.loadAsyncFull(filePath, LoadPolicy::fromSettings());
        emit imageReady(m_cache.get(filePath), filePath, cachedScaled);
    }
}

void DirectoryModel::preload(const QString &filePath) {
    if(m_dirManager.containsFile(filePath) && !m_cache.contains(filePath) && !m_reloads.contains(filePath) &&
       !saveRefreshPending(filePath))
        m_loader.loadAsync(filePath, LoadPolicy::fromSettings()); // tier-1 scaled
}

// tier-2: full-res re-decode of a tier-1 cached image
void DirectoryModel::upgradeToFull(const QString &filePath) {
    if(m_dirManager.containsFile(filePath) && !m_loader.isLoading(filePath) && m_scaledCache.contains(filePath))
        m_loader.loadAsyncFull(filePath, LoadPolicy::fromSettings());
}
