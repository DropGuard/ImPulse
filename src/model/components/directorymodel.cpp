#include "components/loadpolicycapture.h"
#include "directorymodel.h"
#include "utils/schedlog.h"

#include "components/directorymanager/enginebridge.h"
#include "sourcecontainers/imagestatic.h"

#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <algorithm>
#include <utility>

import impulse.diagnostics;
import impulse.files;

DirectoryModel::DirectoryModel(WorkerPool &pool, EngineBridge &bridge, QObject *parent)
    : QObject(parent), scaler(std::make_unique<Scaler>(&m_cache, pool)), m_dirManager(bridge), m_loader(pool),
      m_documents(pool, DocumentOperations::Deps{
                            .mirrorAt =
                                [this](const QString &path) {
                                    return mirrorAt(path);
                                },
                            .cachedImage =
                                [this](const QString &path) {
                                    return m_cache.get(path);
                                },
                            .requestSaveRefresh =
                                [this](const QString &path, auto completion) {
                                    startReload(path, std::move(completion));
                                },
                            .evictCachedImage =
                                [this](const QString &path) {
                                    unload(path);
                                    m_scaledCache.remove(path);
                                },
                        }) {
    connect(&m_dirManager, &DirectoryManager::loaded, this, &DirectoryModel::onListingOpened);
    connect(&m_dirManager, &DirectoryManager::filesChanged, this, &DirectoryModel::onFilesChanged);
    connect(&m_dirManager, &DirectoryManager::sortingChanged, this, &DirectoryModel::onSortingChanged);
    connect(&m_loader, &Loader::loadFinished, this, &DirectoryModel::onImageReady);
    connect(&m_loader, &Loader::loadFailed, this, [this](const QString &path) {
        if(!currentReload(path))
            emit loadFailed(path);
    });
}

DirectoryModel::~DirectoryModel() {
    m_loader.clearTasks();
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
    if(currentReload(path)) {
        qCDebug(lcSchedModel) << "frame withheld: a save or reload owns" << path;
        return;
    }
    if(!publishImage(img, path, scaled))
        m_loader.reloadAsync(path, scaled, captureLoadPolicy());
}

bool DirectoryModel::publishImage(const std::shared_ptr<Image> &img, const QString &path, bool scaled) {
    if(m_documents.editedImageAt(path))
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

std::shared_ptr<DirectoryModel::ReloadFlight> DirectoryModel::currentReload(const QString &path) const {
    const auto flight = m_reloads.value(path);
    if(!flight || flight->entry.entryId == 0 || flight->entry != mirrorAt(path).entry)
        return {};
    return flight;
}

void DirectoryModel::onSortingChanged() {
    emit sortingChanged(m_dirManager.appliedSortingMode());
}

void DirectoryModel::onListingOpened() {
    m_documents.onListingOpened();
}

void DirectoryModel::onFilesChanged(const ListingFileChanges &changes) {
    for(const auto &file : changes.displaced) {
        m_loader.invalidate(file.oldPath);
        if(!currentReload(file.oldPath))
            m_reloads.remove(file.oldPath);
        unload(file.oldPath);
        m_announcedDivergences.remove(file.oldPath);
    }
    m_documents.onFilesChanged(changes);
    for(const auto &path : changes.contentChanged) {
        // An observed content revision retires ordinary results even when
        // the source kept its timestamp. Request-bound reloads own their
        // separate continuation and are not discarded by invalidation.
        const bool pending = m_loader.invalidate(path);
        if(pending && !m_cache.contains(path) && !m_documents.editedImageAt(path) && !currentReload(path))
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
    if(m_documents.deferSaveRefresh(filePath))
        return;
    // Only a save absorbs its own watcher notice. An ordinary F5 can
    // overlap a new draft whose divergence still needs to be announced.
    if(const auto flight = currentReload(filePath); flight && !flight->completions.isEmpty())
        return;
    const auto img = cachedImage(filePath);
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
    startReload(filePath);
    m_announcedDivergences.remove(filePath); // any divergence is resolved
    emit fileModified(filePath);
}

bool DirectoryModel::isLoaded(int index) const {
    return isLoaded(m_dirManager.filePathAt(index));
}

bool DirectoryModel::isLoaded(const QString &filePath) const {
    return m_cache.contains(filePath) || m_documents.hasEdit(filePath);
}

std::shared_ptr<Image> DirectoryModel::cachedImage(const QString &filePath) const {
    if(auto edited = m_documents.editedImageAt(filePath))
        return edited;
    return m_cache.get(filePath);
}

DocumentInput::MirrorSnapshot DirectoryModel::mirrorAt(const QString &path) const {
    const auto &entry = m_dirManager.fileEntryAt(m_dirManager.indexOfFile(path));
    DocumentInput::MirrorSnapshot snapshot{{m_directoryEpoch, entry.id}, entry.contentRevision, std::nullopt};
    if(entry.metadataKnown)
        snapshot.metadata = DocumentInput::MirrorMetadata{entry.mtimeMs, static_cast<qint64>(entry.size)};
    return snapshot;
}

void DirectoryModel::load(const QString &filePath, bool asyncHint) {
    if(auto edited = m_documents.editedImageAt(filePath)) {
        emit imageReady(edited, filePath, false);
        return;
    }
    if(!m_dirManager.containsFile(filePath) || currentReload(filePath))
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
    if(m_documents.deferSaveRefresh(filePath))
        return;
    if(auto edited = m_documents.editedImageAt(filePath)) {
        emit imageReady(edited, filePath, false);
        return;
    }
    // F5 can retry a failed first decode, when the listed row has no cached frame.
    startReload(filePath);
}

void DirectoryModel::startReload(const QString &path, std::function<void()> completion) {
    auto flight = currentReload(path);
    if(flight && !completion)
        return;
    if(!flight) {
        const auto entry = mirrorAt(path).entry;
        if(entry.entryId == 0 && !completion)
            return; // A named open can cache a frame before its row lands.
        flight = std::make_shared<ReloadFlight>();
        flight->entry = entry;
        m_reloads.insert(path, flight);
    }
    if(completion)
        flight->completions.append(std::move(completion));
    unload(path);
    m_scaledCache.remove(path);
    reloadImage(path, flight);
}

void DirectoryModel::reloadImage(const QString &filePath, const std::shared_ptr<ReloadFlight> &flight) {
    const auto ticket = ++flight->ticket;
    const auto revision = mirrorAt(filePath).contentRevision;
    auto onReload = [this, flight, ticket, revision](auto image, const QString &path, bool) {
        if(flight->ticket != ticket)
            return;
        QPointer<DirectoryModel> self(this);
        if(currentReload(path) == flight) {
            // A newer revision of this row keeps the save waiters, but the
            // decoded pixels may be stale even if the writer preserved mtime.
            if(auto edited = m_documents.editedImageAt(path))
                emit imageReady(edited, path, false);
            else if(mirrorAt(path).contentRevision != revision || !publishImage(image.value_or(nullptr), path, false)) {
                reloadImage(path, flight);
                return;
            }
        }
        // Publication may synchronously replace this row or start another
        // save of the same row. Only the latter inherits these waiters.
        if(!self || flight->ticket != ticket)
            return;
        if(m_reloads.value(path) == flight)
            m_reloads.remove(path);
        for(const auto &completion : std::as_const(flight->completions)) {
            completion();
            if(!self)
                return;
        }
    };
    m_loader.reloadAsync(filePath, false, captureLoadPolicy(), std::move(onReload));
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
    if(auto edited = m_documents.editedImageAt(filePath)) {
        emit imageReady(edited, filePath, false);
        return;
    }
    if((!allowUnlisted && !m_dirManager.containsFile(filePath)) || currentReload(filePath))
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
    if(m_dirManager.containsFile(filePath) && !m_cache.contains(filePath) && !currentReload(filePath))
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
