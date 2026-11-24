#include "directorymodel.h"

#include "components/directorymanager/enginebridge.h"
#include "editjob.h"
#include "sourcecontainers/imagestatic.h"

#include <QFile>
#include <QSet>

DirectoryModel::DirectoryModel(WorkerPool &pool, EngineBridge &bridge, QObject *parent)
    : QObject(parent), scaler(std::make_unique<Scaler>(&m_cache, pool)), m_pool(pool), m_dirManager(bridge),
      m_loader(pool), m_draftStore(pool) {
    connect(&m_dirManager, &DirectoryManager::loaded, this, &DirectoryModel::onListingOpened);
    connect(&m_dirManager, &DirectoryManager::filesChanged, this, &DirectoryModel::onFilesChanged);
    connect(&m_dirManager, &DirectoryManager::sortingChanged, this, &DirectoryModel::onSortingChanged);
    connect(&m_draftStore, &EditDraftStore::writeFailed, this, &DirectoryModel::editDraftWriteFailed);
    connect(&m_loader, &Loader::loadFinished, this, &DirectoryModel::onImageReady);
    connect(&m_loader, &Loader::loadFailed, this, &DirectoryModel::loadFailed);
}

DirectoryModel::~DirectoryModel() {
    m_loader.clearTasks();
    // an edit still queued dies unreported with the vector; one already
    // computing is waited out, so no report outlives the flights it names
    m_pool.drain(PoolOwner::Editor);
    m_pool.waitForOwner(PoolOwner::Editor);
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
    m_cache.clear();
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
    return m_loader.isBusy();
}

void DirectoryModel::onImageReady(std::shared_ptr<Image> img, const QString &path, bool scaled) {
    if(editedImageAt(path))
        return;
    if(!img) {
        emit loadFailed(path);
        return;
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
        m_loader.reloadAsync(path, scaled, LoadPolicy::fromSettings());
        return;
    }
    m_staleRetried.remove(path);
    m_cache.remove(path);
    m_cache.insert(img);
    if(scaled)
        m_scaledCache.insert(path);
    else
        m_scaledCache.remove(path);
    emit imageReady(img, path, scaled);
}

DirectoryModel::SaveResult DirectoryModel::saveFile(const QString &filePath, const QString &destPath) {
    const QUuid id = editAt(filePath);
    if(id.isNull()) {
        if(!m_dirManager.containsFile(filePath))
            return SaveResult::Failed;
        const auto cached = m_cache.get(filePath);
        if(!cached)
            return SaveResult::Failed;
        // An unedited animation is its file: Save As writes a byte copy, since
        // re-encoding one frame would drop the rest. QFile::copy refuses an
        // existing destination, the same refusal ImageAnimated::save carried
        // (its "TODO: overwrite (self included)"); this keeps that behavior
        // rather than widening it. A video has nothing to save, as before.
        if(cached->type() == DocumentType::ANIMATED)
            return QFile::copy(filePath, destPath) ? SaveResult::Saved : SaveResult::Failed;
        // only a static image has pixels to write, and only ImageStatic
        // carries a save()
        const auto image = std::dynamic_pointer_cast<ImageStatic>(cached);
        return image && image->save(destPath, settings->JPEGSaveQuality()) ? SaveResult::Saved : SaveResult::Failed;
    }

    const auto draft = m_edits.value(id);
    const auto pixels = draft.image->getImage();
    const auto sourceUnchanged = [&draft] {
        return EditJob::sourceDigest(draft.sourcePath) == draft.sourceDigest;
    };
    const bool replacingSource = QFileInfo(filePath) == QFileInfo(destPath);
    bool saved = false;
    if(replacingSource) {
        bool conflict = false;
        saved = FileOperations::saveWithBackup(*pixels, destPath, settings->JPEGSaveQuality(), filePath, [&] {
            conflict = !sourceUnchanged();
            return !conflict;
        });
        if(conflict)
            return SaveResult::SourceChanged;
    } else if(sourceUnchanged()) {
        saved = FileOperations::saveWithBackup(*pixels, destPath, settings->JPEGSaveQuality(), filePath);
    } else {
        saved = EditDraftStore::exportNew(*pixels, destPath);
        if(!saved)
            return SaveResult::SourceChanged;
    }
    if(!saved)
        return SaveResult::Failed;
    finishEdit(id);
    if(replacingSource) {
        unload(filePath);
        load(filePath, false);
    } else {
        emit imageUpdated(filePath);
    }
    return SaveResult::Saved;
}

// dirManager events

void DirectoryModel::onSortingChanged() {
    emit sortingChanged(m_dirManager.appliedSortingMode());
}

void DirectoryModel::onListingOpened() {
    bool detached = false;
    for(auto it = m_edits.begin(); it != m_edits.end(); ++it) {
        if(it->entryId != 0 && editAt(it->sourcePath) != it.key()) {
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
        unload(file.oldPath);
        m_announcedDivergences.remove(file.oldPath);
    }
    for(const auto &file : changes.displaced) {
        for(auto it = m_edits.begin(); it != m_edits.end(); ++it) {
            if(it->entryId != file.id)
                continue;
            if(file.newPath.isEmpty()) {
                it->entryId = 0;
                detached = true;
            } else {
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

// returns cached image
// if image is not cached, loads it in the main thread
// for async access use loadAsync(), then catch onImageReady()
std::shared_ptr<Image> DirectoryModel::getImage(const QString &filePath) {
    if(auto edited = editedImageAt(filePath))
        return edited;
    std::shared_ptr<Image> img = m_cache.get(filePath);
    if(img)
        return img;
    // the one place absence is flattened back into a null pointer, because the
    // callers of getImage() hand it straight to sinks that test for it
    // (guiSetImage, getMimeDataForImage). Everything upstream of this line
    // carries std::optional and cannot forward the question unknowingly.
    // permitted for the two callers that need full pixels the cache may not
    // hold: copy to clipboard (setImageData) and print. Every command that only
    // asks about the image on screen reads cachedImage() instead.
    UiDecodePermit permit("getImage fallback: clipboard copy and print need full pixels");
    return m_loader.load(filePath, LoadPolicy::fromSettings()).value_or(nullptr);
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
    m_draftStore.write(id, path, pixels);
    emit imageUpdated(path);
    return true;
}

void DirectoryModel::finishEdit(const QUuid &id) {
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
    if(!m_dirManager.containsFile(filePath) || m_loader.isLoading(filePath))
        return;
    if(!m_cache.contains(filePath)) {
        if(asyncHint) {
            m_loader.loadAsyncPriority(filePath, LoadPolicy::fromSettings());
        } else {
            // sync path: reload (F5, an external modification) and the reload
            // after a save over the source, both at full quality. Navigation no
            // longer comes here; these two going async is a follow-up.
            UiDecodePermit permit("load(sync): reload and save-replace redisplay at full quality");
            auto img = m_loader.load(filePath, LoadPolicy::fromSettings());
            if(img) {
                m_cache.insert(*img);
                emit imageReady(*img, filePath, false);
            } else {
                emit loadFailed(filePath);
            }
        }
    } else {
        bool cachedScaled = m_scaledCache.contains(filePath);
        // instant display from cache; a tier-1 cached image upgrades to full
        if(cachedScaled && scaled)
            m_loader.loadAsyncFull(filePath, LoadPolicy::fromSettings());
        emit imageReady(m_cache.get(filePath), filePath, cachedScaled);
    }
}

void DirectoryModel::reload(const QString &filePath) {
    if(m_cache.contains(filePath)) {
        m_cache.remove(filePath);
        load(filePath, false);
    }
}

void DirectoryModel::loadFocused(const QString &filePath, bool forward, bool withPreload) {
    if(auto edited = editedImageAt(filePath)) {
        emit imageReady(edited, filePath, false);
        return;
    }
    if(!m_dirManager.containsFile(filePath))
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
    if(m_dirManager.containsFile(filePath) && !m_cache.contains(filePath))
        m_loader.loadAsync(filePath, LoadPolicy::fromSettings()); // tier-1 scaled
}

// tier-2: full-res re-decode of a tier-1 cached image
void DirectoryModel::upgradeToFull(const QString &filePath) {
    if(m_dirManager.containsFile(filePath) && !m_loader.isLoading(filePath) && m_scaledCache.contains(filePath))
        m_loader.loadAsyncFull(filePath, LoadPolicy::fromSettings());
}
