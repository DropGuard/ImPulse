#include "directorymanager.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QScopedValueRollback>

#include "components/directorymanager/enginebridge.h"
#include "utils/directorytrace.h"
#include "utils/diagnostics.h"
#include "utils/stuff.h"

#include <algorithm>
#include <utility>

DirectoryManager::DirectoryManager(EngineBridge &bridge) : m_bridge(bridge), m_sortingMode(SORT_NAME) {
    m_regex.setPatternOptions(QRegularExpression::CaseInsensitiveOption);
    readSettings();
    setSortingMode(settings->sortingMode());
    connect(settings, &Settings::settingsChanged, this, &DirectoryManager::readSettings);

    // Always wire the measurement signal: Diagnostics::listing ignores samples
    // when no session is active, and a later session need not race construction.
    connect(&m_bridge, &EngineBridge::listingMeasured, this, Diagnostics::listing);
    connect(&m_bridge, &EngineBridge::listingChanged, this, &DirectoryManager::onEngineListingChanged);
    connect(&m_bridge, &EngineBridge::openFailed, this, &DirectoryManager::onEngineOpenFailed);
    m_snapshotRetry.setSingleShot(true);
    connect(&m_snapshotRetry, &QTimer::timeout, this, &DirectoryManager::pullSnapshot);
}

// ##############################################################
// ####################### PUBLIC METHODS #######################
// ##############################################################

void DirectoryManager::readSettings() {
    m_regex.setPattern(settings->supportedFormatsRegex());
    m_showHiddenFiles = settings->showHiddenFiles();
}

bool DirectoryManager::setDirectory(const QString &dirPath, const QString &named) {
    if(dirPath.isEmpty()) {
        m_requestedSession = 0;
        m_snapshotDirty = false;
        m_snapshotRetry.stop();
        m_pendingOnListed.clear();
        m_bridge.stopWatch();
        return false;
    }
    // Resolution and readability belong to the engine thread as well as the
    // scan. Keep serving the old mirror until the new snapshot or open failure
    // arrives; even metadata can block on a disconnected or sleeping device.
    // A refused command cannot deliver either answer, so report that here.
    if(!m_bridge.openDir(dirPath, EngineBridge::sortCode(m_sortingMode), m_showHiddenFiles, named)) {
        qWarning() << "[DirectoryManager] engine refused" << dirPath << EngineBridge::lastError();
        return false;
    }
    m_directoryPath = dirPath;
    m_requestedSession = m_bridge.session();
    m_snapshotDirty = false;
    m_snapshotRetry.stop();
    // a newer open supersedes everything armed for the PREVIOUS session — but
    // an action armed for the directory being reopened survives it: the open
    // IS the listing that action is waiting for, and wiping it here killed the
    // natural arm-then-open ordering on nothing but convention
    m_pendingOnListed.erase(std::remove_if(m_pendingOnListed.begin(), m_pendingOnListed.end(),
                                           [&dirPath](const PendingListed &p) {
                                               return p.dir != dirPath;
                                           }),
                            m_pendingOnListed.end());
    return true;
}

bool DirectoryManager::siblingsKnown() const {
    // the mirror's answer describes the folder it mirrors: until this
    // request's snapshot is installed it belongs to the previous folder
    return m_siblingsKnown && m_requestedSession != 0 && m_appliedSession == m_requestedSession;
}

QString DirectoryManager::adjacentDirectory(bool forward) const {
    if(!siblingsKnown())
        return QString();
    return forward ? m_nextDir : m_prevDir;
}

const QString &DirectoryManager::directoryPath() const {
    return m_directoryPath;
}

QHash<QString, int> DirectoryManager::indexOf(const std::vector<FSEntry> &entries) {
    QHash<QString, int> index;
    index.reserve(qsizetype(entries.size()));
    for(int i = 0; i < int(entries.size()); ++i)
        index.tryEmplace(entries[i].path, i); // first occurrence wins
    return index;
}

int DirectoryManager::indexOfFile(const QString &filePath) const {
    return m_fileIndex.value(filePath, -1);
}

int DirectoryManager::indexOfDir(const QString &dirPath) const {
    return m_dirIndex.value(dirPath, -1);
}

QString DirectoryManager::filePathAt(int index) const {
    return checkFileRange(index) ? m_fileEntryVec.at(index).path : "";
}

QString DirectoryManager::fileNameAt(int index) const {
    return checkFileRange(index) ? m_fileEntryVec.at(index).name : "";
}

QString DirectoryManager::dirPathAt(int index) const {
    return checkDirRange(index) ? m_dirEntryVec.at(index).path : "";
}

QString DirectoryManager::dirNameAt(int index) const {
    return checkDirRange(index) ? m_dirEntryVec.at(index).name : "";
}

QString DirectoryManager::firstFile() const {
    QString filePath = "";
    if(m_fileEntryVec.size())
        filePath = m_fileEntryVec.front().path;
    return filePath;
}

QString DirectoryManager::lastFile() const {
    QString filePath = "";
    if(m_fileEntryVec.size())
        filePath = m_fileEntryVec.back().path;
    return filePath;
}

QString DirectoryManager::prevOfFile(const QString &filePath) const {
    QString prevFilePath = "";
    int currentIndex = indexOfFile(filePath);
    if(currentIndex > 0)
        prevFilePath = m_fileEntryVec.at(currentIndex - 1).path;
    return prevFilePath;
}

QString DirectoryManager::nextOfFile(const QString &filePath) const {
    QString nextFilePath = "";
    int currentIndex = indexOfFile(filePath);
    if(currentIndex >= 0 && currentIndex < static_cast<int>(m_fileEntryVec.size()) - 1)
        nextFilePath = m_fileEntryVec.at(currentIndex + 1).path;
    return nextFilePath;
}

bool DirectoryManager::checkFileRange(int index) const {
    return index >= 0 && index < static_cast<int>(m_fileEntryVec.size());
}

bool DirectoryManager::checkDirRange(int index) const {
    return index >= 0 && index < static_cast<int>(m_dirEntryVec.size());
}

unsigned long DirectoryManager::totalCount() const {
    return fileCount() + dirCount();
}

unsigned long DirectoryManager::fileCount() const {
    return m_fileEntryVec.size();
}

unsigned long DirectoryManager::dirCount() const {
    return m_dirEntryVec.size();
}

const FSEntry &DirectoryManager::fileEntryAt(int index) const {
    if(checkFileRange(index))
        return m_fileEntryVec.at(index);
    else
        return m_defaultEntry;
}

const FSEntry &DirectoryManager::dirEntryAt(int index) const {
    return checkDirRange(index) ? m_dirEntryVec.at(index) : m_defaultEntry;
}

QDateTime DirectoryManager::lastModified(const QString &filePath) const {
    QFileInfo info;
    if(containsFile(filePath))
        info.setFile(filePath);
    return info.lastModified();
}

// Symlinks are followed: exists() and is_regular_file() both resolve the link,
// so a link to a regular file is a file and a dangling one is not.
inline bool DirectoryManager::isSupportedFile(const QString &path) const {
    return (isFile(path) && m_regex.match(path).hasMatch());
}

bool DirectoryManager::isFile(const QString &path) const {
    if(!std::filesystem::exists(toStdString(path)))
        return false;
    if(!std::filesystem::is_regular_file(toStdString(path)))
        return false;
    return true;
}

bool DirectoryManager::isDir(const QString &path) const {
    if(!std::filesystem::exists(toStdString(path)))
        return false;
    if(!std::filesystem::is_directory(toStdString(path)))
        return false;
    return true;
}

bool DirectoryManager::isEmpty() const {
    return m_fileEntryVec.empty();
}

bool DirectoryManager::containsFile(const QString &filePath) const {
    return m_fileIndex.contains(filePath);
}

bool DirectoryManager::containsDir(const QString &dirPath) const {
    return m_dirIndex.contains(dirPath);
}

// ##############################################################
// ###################### PRIVATE METHODS #######################
// A sort is the engine's decision, like every other order question. This side
// asks for it and waits: the engine resorts in place, commits a revision, and
// notifies; the pull that follows is the same one every other commit takes.
// The rows it installs carry the same IDs, so the views keep their widgets —
// what a sort changes is position, and position is the one thing a widget
// does not own.
void DirectoryManager::setSortingMode(SortingMode mode) {
    if(mode == m_sortingMode)
        return;
    m_sortingMode = mode;
    if(m_requestedSession != 0)
        m_bridge.setSort(EngineBridge::sortCode(mode));
}

SortingMode DirectoryManager::sortingMode() const {
    return m_sortingMode;
}

bool DirectoryManager::isSettled() const {
    // a folder key waiting for the neighbours is a reply the engine still owes
    const bool awaitingSiblings =
        std::any_of(m_pendingOnListed.cbegin(), m_pendingOnListed.cend(), [](const PendingListed &p) {
            return p.siblings;
        });
    return !awaitingSiblings && !m_snapshotDirty &&
           (m_requestedSession == 0 || (m_requestedSession == m_appliedSession && m_appliedSort == m_sortingMode));
}

// C++17 has no clock_cast; anchor the file clock against the system clock.
// Used only for mirror entries — change detection compares engine metadata,
// not these values.
std::filesystem::file_time_type DirectoryManager::fileTimeFromMs(qint64 ms) {
    using namespace std::chrono;
    using FileClock = std::filesystem::file_time_type::clock;
    const auto sysNow = system_clock::now();
    const auto target = system_clock::time_point(milliseconds(ms));
    return std::filesystem::file_time_type{FileClock::now() + (target - sysNow)};
}

void DirectoryManager::onEngineListingChanged() {
    if(m_requestedSession == 0)
        return;
    m_snapshotDirty = true;
    pullSnapshot();
}

void DirectoryManager::pullSnapshot() {
    if(!m_snapshotDirty || m_publishing)
        return;
    const auto started = Diagnostics::nowUs();
    EngineBridge::Snapshot snapshot;
    if(!m_bridge.readSnapshot(snapshot)) {
        m_snapshotRetry.start(20);
        return;
    }
    m_snapshotDirty = false;
    m_snapshotRetry.stop();
    if(snapshot.session != m_requestedSession || snapshot.revision <= m_appliedRevision)
        return;
    {
        const QScopedValueRollback publishing(m_publishing, true);
        const auto session = snapshot.session;
        applySnapshot(std::move(snapshot));
        Diagnostics::record(Diagnostics::Metric::Snapshot, started, session);
    }
    if(m_snapshotDirty)
        m_snapshotRetry.start(0);
}

qint64 DirectoryManager::whenListed(const QString &dirPath, std::function<void()> action) {
    const qint64 token = m_nextWhenListedToken++;
    m_pendingOnListed.append({token, dirPath, std::move(action)});
    return token;
}

qint64 DirectoryManager::whenSiblingsKnown(std::function<void()> action) {
    const qint64 token = m_nextWhenListedToken++;
    m_pendingOnListed.append({token, m_directoryPath, std::move(action), true});
    return token;
}

bool DirectoryManager::cancelListed(qint64 token) {
    for(int i = 0; i < m_pendingOnListed.size(); ++i) {
        if(m_pendingOnListed[i].token == token) {
            m_pendingOnListed.remove(i);
            return true;
        }
    }
    return false;
}

void DirectoryManager::onEngineOpenFailed(const QString &dirPath, int code) {
    if(m_requestedSession == 0 || dirPath != m_directoryPath)
        return;
    if(m_requestedSession == m_appliedSession && m_sortingMode != m_appliedSort) {
        // Reading deferred attributes can fail after a successful open. Keep
        // its watcher and allow the user to retry the same sort.
        qWarning() << "[DirectoryManager] sort failed:" << dirPath << "code" << code;
        m_sortingMode = m_appliedSort;
        m_bridge.setSort(EngineBridge::sortCode(m_appliedSort));
        emit sortingChanged();
        return;
    }
    qWarning() << "[DirectoryManager] engine open failed:" << dirPath << "code" << code;
    m_requestedSession = 0;
    m_snapshotDirty = false;
    m_snapshotRetry.stop();
    m_directoryPath = m_mirroredDir;
    m_pendingOnListed.clear();
    emit loadingFailed(dirPath);
}

std::vector<FSEntry> DirectoryManager::makeEntries(std::vector<EngineBridge::EngineEntry> rows) {
    std::vector<FSEntry> entries;
    entries.reserve(rows.size());
    for(auto &row : rows) {
        FSEntry entry(std::move(row.path), std::move(row.name), row.isDir);
        entry.id = row.id;
        entry.contentRevision = row.contentRevision;
        entry.metadataKnown = row.metadataKnown;
        if(row.metadataKnown) {
            entry.size = row.size;
            entry.mtimeMs = row.mtimeMs;
            entry.modifyTime = fileTimeFromMs(row.mtimeMs);
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}

ListingFileChanges DirectoryManager::changesBetween(const std::vector<FSEntry> &previousFiles,
                                                    const std::vector<FSEntry> &currentFiles) {
    ListingFileChanges changes;
    QHash<quint64, int> oldIndices;
    oldIndices.reserve(qsizetype(previousFiles.size()));
    for(int index = 0; index < int(previousFiles.size()); ++index)
        oldIndices.insert(previousFiles[index].id, index);
    for(const auto &entry : currentFiles) {
        const auto previous = oldIndices.find(entry.id);
        if(previous == oldIndices.end()) {
            changes.hasAdditions = true;
            continue;
        }
        const int oldIndex = previous.value();
        const auto &old = previousFiles[oldIndex];
        if(old.path != entry.path)
            changes.displaced.append(ListingFileChanges::Displacement{entry.id, old.path, entry.path, oldIndex});
        if(old.contentRevision != entry.contentRevision)
            changes.contentChanged.append(entry.path);
        oldIndices.erase(previous);
    }
    for(const int oldIndex : std::as_const(oldIndices)) {
        const auto &old = previousFiles[oldIndex];
        changes.displaced.append(ListingFileChanges::Displacement{old.id, old.path, {}, oldIndex});
    }
    return changes;
}

QVector<DirectoryManager::PendingListed> DirectoryManager::takeDuePending(bool opened) {
    QVector<PendingListed> due;
    for(auto it = m_pendingOnListed.begin(); it != m_pendingOnListed.end();) {
        const bool here = it->dir == m_directoryPath;
        const bool ready = here && (it->siblings ? m_siblingsKnown : opened);
        const bool dropped = !it->siblings && opened && !here;
        if(ready)
            due.append(std::move(*it));
        if(ready || dropped)
            it = m_pendingOnListed.erase(it);
        else
            ++it;
    }
    // one snapshot can carry both: the listing's actions run first
    std::stable_partition(due.begin(), due.end(), [](const PendingListed &p) {
        return !p.siblings;
    });
    return due;
}

void DirectoryManager::applySnapshot(EngineBridge::Snapshot snapshot) {
    auto timer = DirectoryTrace::timer();
    const bool opened = snapshot.session != m_appliedSession;
    const auto sort = EngineBridge::sortingMode(snapshot.sort);
    const bool resorted = sort != m_appliedSort;
    const auto previousFiles = std::exchange(m_fileEntryVec, makeEntries(std::move(snapshot.files)));
    m_dirEntryVec = makeEntries(std::move(snapshot.dirs));
    m_fileIndex = indexOf(m_fileEntryVec);
    m_dirIndex = indexOf(m_dirEntryVec);
    m_mirroredDir = std::move(snapshot.directory);
    m_appliedSession = snapshot.session;
    m_appliedRevision = snapshot.revision;
    m_appliedSort = sort;
    m_siblingsKnown = snapshot.siblingsKnown;
    m_prevDir = std::move(snapshot.prevDir);
    m_nextDir = std::move(snapshot.nextDir);

    const ListingFileChanges changes = opened ? ListingFileChanges{} : changesBetween(previousFiles, m_fileEntryVec);

    const qint64 prepareMs = timer.isValid() ? timer.restart() : 0;
    emit listingChanged();
    if(timer.isValid())
        qDebug() << "[dir-trace] mirror session" << snapshot.session << "rev" << snapshot.revision << "prepare-ms"
                 << prepareMs << "listing-signal-ms" << timer.elapsed();
    // This checkpoint includes the synchronous listingChanged receivers.
    qInfo() << "[snapshot] applied session" << snapshot.session << "rev" << snapshot.revision << "("
            << m_fileEntryVec.size() << "files," << m_dirEntryVec.size() << "dirs) at" << startupMs() << "ms";
    if(opened) {
        emit loaded(m_mirroredDir);
    } else if(changes.hasAdditions || !changes.displaced.isEmpty() || !changes.contentChanged.isEmpty())
        emit filesChanged(changes);
    if(resorted)
        emit sortingChanged();
    if(snapshot.session != m_requestedSession)
        return;
    // What this snapshot makes due: listing actions on an open, neighbour
    // actions once the neighbours are in. A listing action armed for another
    // folder dies on the open, as before; everything else stays armed.
    const auto due = takeDuePending(opened);
    for(const auto &pending : due) {
        // an action may open another folder, and what is left belongs to this one
        if(snapshot.session != m_requestedSession)
            break;
        pending.action();
    }
}
