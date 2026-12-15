#include "components/loadpolicycapture.h"
#include "directorymodel.h"
#include "utils/diagnostics.h"
#include "utils/schedlog.h"

#include "components/directorymanager/enginebridge.h"
#include "editjob.h"
#include "sourcecontainers/imagestatic.h"

#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <algorithm>
#include <utility>

using DocumentInput::diskStampFor;

DirectoryModel::DirectoryModel(WorkerPool &pool, EngineBridge &bridge, QObject *parent)
    : QObject(parent), scaler(std::make_unique<Scaler>(&m_cache, pool)), m_pool(pool), m_dirManager(bridge),
      m_loader(pool), m_drafts(
                          pool,
                          [this](const QString &path) {
                              return entryRefAt(path);
                          },
                          [this](const QString &path) {
                              return m_fullPixels.draftRevisionAt(path);
                          },
                          [this](const QString &path) {
                              m_fullPixels.noteDraftChanged(path);
                          }),
      m_editCoordinator(pool, m_drafts,
                        {
                            [this](const QString &path) {
                                return entryRefAt(path);
                            },
                            [this](const QString &path) {
                                return mirrorAt(path);
                            },
                            [this](const QString &path) {
                                return m_dirManager.lastModified(path);
                            },
                            [this](const QString &path) {
                                return m_dirManager.containsFile(path);
                            },
                            [this](const QString &path) {
                                return m_cache.get(path);
                            },
                            [this](const QString &path, QObject *receiver,
                                   DocumentEditCoordinator::PixelCompletion completion, EntryRef requested) {
                                return m_fullPixels.createFlight(path, receiver, std::move(completion), requested);
                            },
                            [this](quint64 ticket, const OperationContext &context) {
                                m_fullPixels.startFullPixels(ticket, context);
                            },
                            [this](const QString &changed, DocumentEditCoordinator::ReloadCompletion completion) {
                                reloadAfterSave(changed, std::move(completion));
                            },
                            [this](const std::shared_ptr<Image> &img, const QString &path, bool scaled) {
                                return publishImage(img, path, scaled);
                            },
                            [this](const QString &path) {
                                unload(path);
                                m_scaledCache.remove(path);
                            },
                        }),
      m_exports(
          pool, this,
          [this](const QUuid &id) {
              DocumentExportQueue::RecoveredDraft result;
              result.recoveryPath = m_drafts.recoveryPath(id);
              if(const auto draft = m_drafts.find(id)) {
                  result.present = true;
                  result.boundToLiveDocument = draft->entryId != 0;
                  result.pixels = draft->image->getImage();
              }
              return result;
          },
          [this](const QUuid &id, const std::shared_ptr<const QImage> &exportedPixels) {
              return m_drafts.finishIfCurrent(id, exportedPixels);
          }),
      m_fullPixels({pool, m_directoryEpoch,
                    [this](const QString &p) {
                        return mirrorAt(p);
                    },
                    [this](const QString &p) {
                        return m_drafts.snapshotAt(p);
                    },
                    [this](const QString &p) {
                        return m_cache.get(p);
                    }}) {
    qRegisterMetaType<ImageExportJob::Artifact>("ImageExportJob::Artifact");
    connect(&m_dirManager, &DirectoryManager::loaded, this, &DirectoryModel::onListingOpened);
    connect(&m_dirManager, &DirectoryManager::filesChanged, this, &DirectoryModel::onFilesChanged);
    connect(&m_dirManager, &DirectoryManager::sortingChanged, this, &DirectoryModel::onSortingChanged);
    connect(&m_drafts, &DocumentDrafts::writeFailed, this, &DirectoryModel::editDraftWriteFailed);
    connect(&m_editCoordinator, &DocumentEditCoordinator::imageUpdated, this, &DirectoryModel::imageUpdated);
    connect(&m_editCoordinator, &DocumentEditCoordinator::editFailed, this, &DirectoryModel::editFailed);
    connect(&m_editCoordinator, &DocumentEditCoordinator::saveStateChanged, this, &DirectoryModel::saveStateChanged);
    connect(&m_loader, &Loader::loadFinished, this, &DirectoryModel::onImageReady);
    connect(&m_loader, &Loader::loadFailed, this, [this](const QString &path) {
        if(!redisplayHeld(path))
            emit loadFailed(path);
    });
}

DirectoryModel::~DirectoryModel() {
    m_loader.clearTasks();
    // an edit still queued dies unreported with the vector; one already
    // computing is waited out, so no report outlives the flights it names
    m_pool.drain(PoolOwner::Editor);
    m_pool.waitForOwner(PoolOwner::Editor);
    // Explicit writes already submitted finish, queued ones included. Their
    // reports are disconnected when this object dies; no save is cancelled.
    m_pool.waitForOwner(PoolOwner::Saver);
    m_pool.waitForOwner(PoolOwner::SaveReload);
    m_pool.waitForOwner(PoolOwner::Export);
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
        m_loader.reloadAsync(path, scaled, captureLoadPolicy());
}

bool DirectoryModel::publishImage(const std::shared_ptr<Image> &img, const QString &path, bool scaled) {
    if(m_drafts.editedImageAt(path))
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
    const auto started = Diagnostics::nowUs();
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
    Diagnostics::record(Diagnostics::Metric::ImagePublish, started, img->decodeJobId);
    emit imageReady(img, path, scaled);
    return true;
}

void DirectoryModel::saveFile(const QString &filePath, const QString &destPath, SaveCompletion completion) {
    m_editCoordinator.saveFile(filePath, destPath, std::move(completion));
}

bool DirectoryModel::redisplayHeld(const QString &path) const {
    return m_editCoordinator.saveRefreshPending(path) || m_reloads.contains(path);
}

void DirectoryModel::reloadAfterSave(const QString &changed, DocumentEditCoordinator::ReloadCompletion completion) {
    // The save owns redisplay now; a preceding F5 cannot publish over it.
    m_reloads.remove(changed);
    m_loader.reloadAsync(changed, false, captureLoadPolicy(),
                         [completion = std::move(completion)](auto image, const QString &, bool) mutable {
                             completion(image.value_or(nullptr));
                         });
}

void DirectoryModel::onSortingChanged() {
    emit sortingChanged(m_dirManager.appliedSortingMode());
}

void DirectoryModel::onListingOpened() {
    if(m_drafts.detachUnbound())
        emit editDraftDetached();
}

void DirectoryModel::onFilesChanged(const ListingFileChanges &changes) {
    const auto affected = [&changes](const QString &path) {
        return changes.hasAdditions || changes.contentChanged.contains(path) ||
               std::any_of(changes.displaced.cbegin(), changes.displaced.cend(), [&path](const auto &file) {
                   return file.oldPath == path;
               });
    };
    m_fullPixels.observeRunningFlights(affected);
    m_editCoordinator.observeListingChanges(affected);
    bool detached = false;
    for(const auto &file : changes.displaced) {
        m_loader.invalidate(file.oldPath);
        m_reloads.remove(file.oldPath);
        unload(file.oldPath);
        m_announcedDivergences.remove(file.oldPath);
    }
    for(const auto &file : changes.displaced)
        detached = m_drafts.applyDisplacement(file.id, file.newPath) || detached;
    if(detached)
        emit editDraftDetached();
    for(const auto &path : changes.contentChanged) {
        // An observed content revision retires ordinary results even when
        // the source kept its timestamp. Request-bound reloads own their
        // separate continuation and are not discarded by invalidation.
        const bool pending = m_loader.invalidate(path);
        if(pending && !m_cache.contains(path) && !m_drafts.editedImageAt(path) && !redisplayHeld(path))
            m_loader.loadAsync(path, captureLoadPolicy());
        refreshModifiedFile(path, true);
    }
    emit filesReconciled(changes);
}

void DirectoryModel::onFileModified(const QString &filePath) {
    refreshModifiedFile(filePath, false);
}

void DirectoryModel::refreshModifiedFile(const QString &filePath, bool contentChanged) {
    QDateTime modTime = m_dirManager.lastModified(filePath);
    if(!modTime.isValid())
        return;
    if(m_editCoordinator.deferSaveRefresh(filePath))
        return;
    std::shared_ptr<Image> img = m_drafts.editedImageAt(filePath);
    if(!img)
        img = m_cache.get(filePath);
    if(!img) {
        // nothing cached to compare against: the mirror saw it, pass it on
        emit fileModified(filePath);
        return;
    }
    // A distinct engine content revision is an edge even when the writer
    // preserved mtime. Draft divergence keeps its existing timestamp policy.
    if(modTime == img->lastModified() && (!contentChanged || img->isEdited()))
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
    return m_cache.contains(filePath) || m_drafts.hasEdit(filePath);
}

std::shared_ptr<Image> DirectoryModel::cachedImage(const QString &filePath) const {
    if(auto edited = m_drafts.editedImageAt(filePath))
        return edited;
    return m_cache.get(filePath);
}

bool DirectoryModel::hasEdit(const QString &filePath) const {
    return m_drafts.hasEdit(filePath);
}

DirectoryModel::EntryRef DirectoryModel::entryRefAt(const QString &path) const {
    return {m_directoryEpoch, m_dirManager.fileEntryAt(m_dirManager.indexOfFile(path)).id};
}

DocumentInput::MirrorSnapshot DirectoryModel::mirrorAt(const QString &path) const {
    const auto &entry = m_dirManager.fileEntryAt(m_dirManager.indexOfFile(path));
    DocumentInput::MirrorSnapshot snapshot{{m_directoryEpoch, entry.id}, entry.contentRevision, std::nullopt};
    if(entry.metadataKnown)
        snapshot.metadata = DocumentInput::MirrorMetadata{entry.mtimeMs, static_cast<qint64>(entry.size)};
    return snapshot;
}

void DirectoryModel::requestFullPixels(const QString &path, QObject *receiver, PixelCompletion completion) {
    m_editCoordinator.requestFullPixels(path, receiver, std::move(completion));
}

bool DirectoryModel::pixelsBusy() const {
    return m_fullPixels.pixelsBusy();
}

bool DirectoryModel::editImage(const QString &filePath, const EditTransform &transform) {
    return m_editCoordinator.editImage(filePath, transform);
}

void DirectoryModel::afterEdits(const QString &filePath, std::function<void()> command) {
    m_editCoordinator.afterEdits(filePath, std::move(command));
}

bool DirectoryModel::editPending(const QString &filePath) const {
    return m_editCoordinator.editPending(filePath);
}

bool DirectoryModel::editBusy() const {
    return m_editCoordinator.editBusy();
}

bool DirectoryModel::savePending(const QString &filePath) const {
    return m_editCoordinator.savePending(filePath);
}

bool DirectoryModel::saveBusy() const {
    return m_editCoordinator.saveBusy();
}

void DirectoryModel::discardEdit(const QString &filePath) {
    const auto id = m_drafts.editAt(filePath);
    if(!id.isNull()) {
        m_drafts.finish(id);
        unload(filePath);
        m_scaledCache.remove(filePath);
        emit imageUpdated(filePath);
    }
}

QList<RecoverableEdit> DirectoryModel::recoverableEdits() const {
    return m_drafts.recoverableEdits();
}

void DirectoryModel::exportTemporaryPng(std::shared_ptr<const QImage> pixels, const QString &directory, int quality,
                                        QObject *receiver, ExportCompletion completion) {
    m_exports.exportTemporaryPng(std::move(pixels), directory, quality, receiver, std::move(completion));
}

void DirectoryModel::exportRecoveredEdit(const QUuid &id, const QString &destPath, QObject *receiver,
                                         std::function<void(bool)> completion) {
    m_exports.exportRecoveredEdit(id, destPath, receiver, std::move(completion));
}

void DirectoryModel::load(const QString &filePath, bool asyncHint) {
    if(auto edited = m_drafts.editedImageAt(filePath)) {
        emit imageReady(edited, filePath, false);
        return;
    }
    if(!m_dirManager.containsFile(filePath) || redisplayHeld(filePath))
        return;
    if(!m_cache.contains(filePath)) {
        if(!asyncHint)
            startReload(filePath); // full quality, but never on the UI thread
        else if(!m_loader.isLoading(filePath))
            m_loader.loadAsyncPriority(filePath, captureLoadPolicy());
    } else {
        // instant display from cache. The upgrade of a tier-1 cached image is
        // NOT submitted here: the delivery below carries the scaled flag, and
        // the dwell that reply schedules in the view is the one gate every
        // upgrade passes — upgradeToFull remains its executor.
        emit imageReady(m_cache.get(filePath), filePath, m_scaledCache.contains(filePath));
    }
}

void DirectoryModel::reload(const QString &filePath) {
    if(m_editCoordinator.deferSaveRefresh(filePath))
        return; // the save's own full-quality redisplay will follow
    if(auto edited = m_drafts.editedImageAt(filePath)) {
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
    m_loader.reloadAsync(path, false, captureLoadPolicy(), [this, ticket, path](auto image, const QString &, bool) {
        auto it = m_reloads.constFind(path);
        if(it == m_reloads.cend() || it->ticket != ticket)
            return;
        if(m_dirManager.fileEntryAt(m_dirManager.indexOfFile(path)).id != it->entryId ||
           m_editCoordinator.saveRefreshPending(path)) {
            m_reloads.remove(path);
            return;
        }
        QPointer<DirectoryModel> self(this);
        bool published = true;
        if(auto edited = m_drafts.editedImageAt(path))
            emit imageReady(edited, path, false);
        else
            published = publishImage(image.value_or(nullptr), path, false);
        if(!self)
            return;
        if(!published) {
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
    if(auto edited = m_drafts.editedImageAt(filePath)) {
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
    const bool cached = m_cache.contains(filePath);
    Diagnostics::mark(cached ? Diagnostics::Event::CacheHit : Diagnostics::Event::CacheMiss);
    m_loader.loadWindow(filePath, window, captureLoadPolicy(), !cached);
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
        m_loader.loadAsync(filePath, captureLoadPolicy()); // tier-1 scaled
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
        m_loader.loadAsyncFull(filePath, captureLoadPolicy());
    else
        qCDebug(lcSchedModel) << "upgrade refused" << filePath << "listed" << listed << "loading" << loading
                              << "scaledCached" << scaledCached;
}
