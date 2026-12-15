#include "threadcontracts.h"
#include "fileopsservice.h"

#include "components/workerpool/workerpool.h"

#include <QDirIterator>
#include <QMetaObject>
#include <QPointer>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <deque>
#include <filesystem>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace {
enum EntryKind {
    Missing,
    RegularFile,
    Directory,
    Symlink,
    Unsupported
};

EntryKind entryKind(const QFileInfo &info) {
    if(info.isSymLink())
        return Symlink;
    if(!info.exists())
        return Missing;
    if(info.isDir())
        return Directory;
    return info.isFile() ? RegularFile : Unsupported;
}

std::filesystem::path nativePath(const QString &path) {
#ifdef Q_OS_WIN
    return std::filesystem::path(path.toStdWString());
#else
    return std::filesystem::path(path.toUtf8().constData());
#endif
}

QString displayPath(const std::filesystem::path &path) {
#ifdef Q_OS_WIN
    return QDir::fromNativeSeparators(QString::fromStdWString(path.native()));
#else
    return QString::fromUtf8(path.u8string().c_str());
#endif
}

FileOpResult filesystemError(const std::error_code &error) {
#ifdef Q_OS_WIN
    return FileOpResult::fromWin32(error.value());
#else
    return FileOpResult::fromErrno(error.value());
#endif
}

// weakly_canonical resolves the existing prefix before normalizing the missing
// suffix. Cleaning the string first gets symlink/../ and missing ancestors wrong.
QString resolvedPath(const QString &path, FileOpResult &result) {
    std::error_code error;
    const auto resolved = std::filesystem::weakly_canonical(nativePath(path), error);
    if(error) {
        result = filesystemError(error);
        return {};
    }
    result = FileOpResult::SUCCESS;
    return displayPath(resolved);
}

// Resolve ancestors before lexical normalization, but do not dereference the
// final entry: a root symlink is copied as a link. QFileInfo::absoluteFilePath
// alone would clean a symlink/../ path before the filesystem could resolve it.
QString sourceEntryPath(const QString &path, FileOpResult &result) {
    if(path.isEmpty()) {
        result = FileOpResult::SOURCE_DOES_NOT_EXIST;
        return {};
    }
    std::error_code error;
    const auto status = std::filesystem::symlink_status(nativePath(path), error);
    if(status.type() == std::filesystem::file_type::not_found || error == std::errc::no_such_file_or_directory) {
        result = FileOpResult::SOURCE_DOES_NOT_EXIST;
        return {};
    }
    if(error) {
        result = filesystemError(error);
        return {};
    }
    auto entry = nativePath(path);
    while(entry.has_relative_path() && (entry.filename().empty() || entry.filename() == "."))
        entry = entry.parent_path();
    if(entry.empty() || entry.filename() == "..") {
        const QString resolved = resolvedPath(displayPath(entry.empty() ? std::filesystem::path(".") : entry), result);
        if(result != FileOpResult::SUCCESS)
            return {};
        entry = nativePath(resolved);
    }
    if(entry.filename().empty()) {
        result = FileOpResult::OTHER_ERROR;
        result.detail = QStringLiteral("A filesystem root cannot be transferred as an entry.");
        return {};
    }
    const QString parent =
        resolvedPath(displayPath(entry.has_parent_path() ? entry.parent_path() : std::filesystem::path(".")), result);
    if(result != FileOpResult::SUCCESS)
        return {};
    return QDir(parent).filePath(displayPath(entry.filename()));
}

bool equalPath(const QString &left, const QString &right) {
#ifdef Q_OS_WIN
    return left.compare(right, Qt::CaseInsensitive) == 0;
#else
    return left == right;
#endif
}

bool safeBasename(const QString &name) {
    return !name.isEmpty() && name != QLatin1String(".") && name != QLatin1String("..") &&
           !name.contains(QLatin1Char('/')) && !name.contains(QLatin1Char('\\')) && !name.contains(QLatin1Char(':')) &&
           !name.contains(QChar::Null) && !QDir::isAbsolutePath(name);
}

// Every planned path has physically resolved ancestors. Rechecking every
// item, not only directories at mkdir, rejects an ancestor swapped to a link
// while a conflict or progress report was in flight. This is an observation
// check, not an atomic compare-and-swap against external filesystem writers.
FileOpResult unchangedParent(const QString &path) {
    const QString expected = QFileInfo(path).absolutePath();
    FileOpResult checked;
    const QString current = resolvedPath(expected, checked);
    if(checked == FileOpResult::SUCCESS && !equalPath(current, expected)) {
        checked = FileOpResult::OTHER_ERROR;
        checked.detail = QStringLiteral("A source or destination ancestor changed after scanning: ") + expected;
    }
    return checked;
}

bool sameOrBelow(const QString &path, const QString &directory) {
#ifdef Q_OS_WIN
    constexpr auto sensitivity = Qt::CaseInsensitive;
#else
    constexpr auto sensitivity = Qt::CaseSensitive;
#endif
    const QString prefix = directory.endsWith(QLatin1Char('/')) ? directory : directory + QLatin1Char('/');
    return path.compare(directory, sensitivity) == 0 || path.startsWith(prefix, sensitivity);
}

int conflictKind(const FileOpsService::Conflict &conflict) {
    const int source = conflict.sourceSymlink ? Symlink : (conflict.sourceDirectory ? Directory : RegularFile);
    const int destination =
        conflict.destinationSymlink ? Symlink : (conflict.destinationDirectory ? Directory : RegularFile);
    return source * 8 + destination;
}
} // namespace

struct FileOpsService::Report {
    std::atomic_bool ready{false};
    quint64 total = 0; // zero until the scan has finished
    QString currentPath;
    std::vector<ItemResult> items;
    size_t observedItems = 0; // GUI-side accounting, also read during shutdown
    std::optional<Conflict> conflict;
    bool done = false;
    bool cancelled = false;
};

struct FileOpsService::WorkerState {
    struct Node {
        QString source;
        QString requestedSource;
        QString destination;
        EntryKind kind = Missing;
        int parent = -1;
        std::vector<int> children;
        FileOpResult preflight = FileOpResult::SUCCESS;
        bool skipped = false;
        bool incomplete = false;
        QDateTime modified;
        QDateTime accessed;
        QString backup;
    };
    struct Task {
        int node = -1;
        bool finishDirectory = false;
        bool skip = false;
    };

    QStringList sources;
    QString destinationDirectory;
    QString renameName;
    Mode mode = Mode::Copy;
    std::optional<RemovalMode> removalMode;
    Options options;
    bool started = false;
    FileOpResult destinationCheck = FileOpResult::SUCCESS;
    bool scanned = false;
    bool destinationPrepared = false;
    qsizetype rootCursor = 0;
    std::vector<Node> nodes;
    std::vector<int> roots;
    std::deque<int> directories;
    int scanningDirectory = -1;
    std::unique_ptr<QDirIterator> iterator;
    std::vector<Task> tasks;
    int confirmedNode = -1;
    int confirmedKind = -1;
    std::optional<Resolution> resolution;

    void incompleteAncestors(int index) {
        for(int parent = nodes[size_t(index)].parent; parent >= 0; parent = nodes[size_t(parent)].parent)
            nodes[size_t(parent)].incomplete = true;
    }

    void result(Report &report, int index, FileOpResult outcome, bool skipped = false, bool sourceRemoved = false) {
        Node &node = nodes[size_t(index)];
        report.items.push_back({node.source, node.destination, std::move(outcome), skipped, node.parent < 0,
                                node.requestedSource, sourceRemoved});
        if(skipped || report.items.back().result != FileOpResult::SUCCESS)
            incompleteAncestors(index);
    }

    void children(int index, bool skip) {
        const auto &entries = nodes[size_t(index)].children;
        for(auto it = entries.rbegin(); it != entries.rend(); ++it)
            tasks.push_back({*it, false, skip});
    }

    void reportRenamedSubtree(Report &report, int index) {
        std::vector<std::pair<int, bool>> pending{{index, false}};
        while(!pending.empty()) {
            const auto [current, expanded] = pending.back();
            pending.pop_back();
            if(expanded) {
                result(report, current, FileOpResult::SUCCESS, false, true);
                continue;
            }
            pending.push_back({current, true});
            const auto &entries = nodes[size_t(current)].children;
            for(auto it = entries.rbegin(); it != entries.rend(); ++it)
                pending.push_back({*it, false});
        }
    }

    bool subtreeReadyForRename(int index) const {
        std::vector<int> pending{index};
        while(!pending.empty()) {
            const int current = pending.back();
            pending.pop_back();
            const Node &node = nodes[size_t(current)];
            if(node.preflight != FileOpResult::SUCCESS || node.skipped)
                return false;
            pending.insert(pending.end(), node.children.cbegin(), node.children.cend());
        }
        return true;
    }

    void stop(Report &report) {
        // Directory enumeration handles must also close on a pool thread.
        iterator.reset();
        directories.clear();
        tasks.clear();
        for(size_t i = 0; i < nodes.size(); ++i) {
            Node &node = nodes[i];
            if(!node.backup.isEmpty()) {
                FileOpResult outcome;
                outcome.detail = QStringLiteral("Cancelled; the previous destination is preserved at ") + node.backup;
                result(report, int(i), outcome);
                node.backup.clear(); // retained on disk, now reported
            }
        }
        report.total = scanned ? quint64(nodes.size()) : 0;
        report.cancelled = true;
        report.done = true;
    }

    void scanRoot(Report &report) {
        const QString path = sources.at(rootCursor++);
        Node node;
        node.requestedSource = path;
        node.source = sourceEntryPath(path, node.preflight);
        if(node.preflight != FileOpResult::SUCCESS)
            node.source = path;
        const QFileInfo info(node.source);
        if(mode == Mode::Rename) {
            destinationDirectory = info.absolutePath();
            node.destination = QDir(destinationDirectory).filePath(renameName);
            if(node.preflight == FileOpResult::SUCCESS && !safeBasename(renameName)) {
                node.preflight = FileOpResult::OTHER_ERROR;
                node.preflight.detail = QStringLiteral("A rename requires a single nonempty filename.");
            }
        } else if(!removalMode) {
            node.destination = destinationDirectory + QLatin1Char('/') + info.fileName();
        }
        node.kind = entryKind(info);
        node.modified = info.lastModified();
        node.accessed = info.lastRead();
        report.currentPath = node.source;
        if(node.preflight != FileOpResult::SUCCESS) {
            // Keep the path-resolution failure rather than operating on a
            // QFileInfo-normalized path that may name a different entry.
        } else if(destinationCheck != FileOpResult::SUCCESS) {
            node.preflight = destinationCheck;
        } else if(options.regularFileOnly && node.kind != RegularFile) {
            node.preflight = FileOpResult::NOTHING_TO_DO;
            node.skipped = true;
        } else if(node.kind == Missing) {
            node.preflight = FileOpResult::SOURCE_DOES_NOT_EXIST;
        } else if(!removalMode && node.kind == Unsupported) {
            node.preflight = FileOpResult::OTHER_ERROR;
            node.preflight.detail = QStringLiteral("Unsupported source entry type: ") + node.source;
        } else if(!removalMode && mode != Mode::Rename && node.kind == Directory) {
            FileOpResult checked;
            const QString source = resolvedPath(node.source, checked);
            if(checked == FileOpResult::SUCCESS) {
                const QString destination = resolvedPath(node.destination, checked);
                if(checked == FileOpResult::SUCCESS && sameOrBelow(destination, source)) {
                    checked = FileOpResult::OTHER_ERROR;
                    checked.detail =
                        QStringLiteral("A directory cannot be copied or moved into itself: ") + node.destination;
                }
            }
            node.preflight = checked;
        }
        const int index = int(nodes.size());
        nodes.push_back(std::move(node));
        roots.push_back(index);
        if(mode != Mode::Rename && removalMode != RemovalMode::Trash && nodes.back().kind == Directory &&
           nodes.back().preflight == FileOpResult::SUCCESS)
            directories.push_back(index);
    }

    void scanDirectory(Report &report, const CancelToken &cancel) {
        if(!iterator) {
            scanningDirectory = directories.front();
            directories.pop_front();
            Node &directory = nodes[size_t(scanningDirectory)];
            report.currentPath = directory.source;
            const QFileInfo info(directory.source);
            const FileOpResult parent = unchangedParent(directory.source);
            if(parent != FileOpResult::SUCCESS || entryKind(info) != Directory || !info.isReadable()) {
                directory.preflight = FileOpResult::OTHER_ERROR;
                directory.preflight.detail = QStringLiteral("Cannot enumerate source directory: ") + directory.source;
                scanningDirectory = -1;
                return;
            }
            iterator = std::make_unique<QDirIterator>(
                directory.source, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                QDirIterator::NoIteratorFlags);
        }
        Node &directory = nodes[size_t(scanningDirectory)];
        report.currentPath = directory.source;
        const FileOpResult parent = unchangedParent(directory.source);
        if(parent != FileOpResult::SUCCESS || entryKind(QFileInfo(directory.source)) != Directory) {
            directory.preflight = FileOpResult::OTHER_ERROR;
            directory.preflight.detail =
                QStringLiteral("The source directory changed during scanning: ") + directory.source;
            iterator.reset();
            scanningDirectory = -1;
            return;
        }
        for(int count = 0; count < 64 && iterator->hasNext(); ++count) {
            if(cancel.requested()) {
                stop(report);
                return;
            }
            iterator->next();
            const QFileInfo info = iterator->fileInfo();
            Node node;
            node.source = info.absoluteFilePath();
            node.requestedSource = QDir(nodes[size_t(scanningDirectory)].requestedSource).filePath(info.fileName());
            if(!removalMode)
                node.destination = nodes[size_t(scanningDirectory)].destination + QLatin1Char('/') + info.fileName();
            node.parent = scanningDirectory;
            node.kind = entryKind(info);
            node.modified = info.lastModified();
            node.accessed = info.lastRead();
            if(node.kind == Missing)
                node.preflight = FileOpResult::SOURCE_DOES_NOT_EXIST;
            else if(!removalMode && node.kind == Unsupported) {
                node.preflight = FileOpResult::OTHER_ERROR;
                node.preflight.detail = QStringLiteral("Unsupported source entry type: ") + node.source;
            }
            const int index = int(nodes.size());
            nodes.push_back(std::move(node));
            nodes[size_t(scanningDirectory)].children.push_back(index);
            if(nodes.back().kind == Directory)
                directories.push_back(index);
        }
        if(!iterator->hasNext()) {
            iterator.reset();
            scanningDirectory = -1;
        }
    }

    void prepareDestination() {
        destinationPrepared = true;
        FileOpResult outcome(FileOpResult::SUCCESS);
        const bool hasWork = std::any_of(roots.cbegin(), roots.cend(), [this](int index) {
            return nodes[size_t(index)].preflight == FileOpResult::SUCCESS;
        });
        const QFileInfo destination(destinationDirectory);
        const QString current = hasWork ? resolvedPath(destinationDirectory, outcome) : QString();
        if(!hasWork || outcome != FileOpResult::SUCCESS) {
            // Refused work must not create its base; keep path-resolution failures.
        } else if(!equalPath(current, destinationDirectory)) {
            outcome = FileOpResult::OTHER_ERROR;
            outcome.detail =
                QStringLiteral("The destination directory changed after scanning: ") + destinationDirectory;
        } else if(!destination.exists()) {
            if(!options.createDestination)
                outcome = FileOpResult::DESTINATION_DOES_NOT_EXIST;
            else if(!QDir().mkpath(destinationDirectory)) {
                outcome = FileOpResult::OTHER_ERROR;
                outcome.detail = QStringLiteral("Could not create destination directory: ") + destinationDirectory;
            }
        } else if(!destination.isDir()) {
            outcome = FileOpResult::DESTINATION_NOT_WRITABLE;
        }
        for(const int index : roots) {
            Node &node = nodes[size_t(index)];
            if(node.preflight == FileOpResult::SUCCESS && outcome != FileOpResult::SUCCESS)
                node.preflight = outcome;
        }
        for(auto it = roots.rbegin(); it != roots.rend(); ++it)
            tasks.push_back({*it, false, false});
    }

    FileOpResult validate(const Node &node, bool finishing = false) const {
        FileOpResult checked = unchangedParent(node.source);
        if(checked == FileOpResult::SUCCESS && !removalMode)
            checked = unchangedParent(node.destination);
        if(checked == FileOpResult::SUCCESS && entryKind(QFileInfo(node.source)) != node.kind) {
            checked = FileOpResult::OTHER_ERROR;
            checked.detail = QStringLiteral("The source entry changed after scanning: ") + node.source;
        }
        if(checked == FileOpResult::SUCCESS && !removalMode && finishing &&
           entryKind(QFileInfo(node.destination)) != Directory) {
            checked = FileOpResult::OTHER_ERROR;
            checked.detail =
                QStringLiteral("The destination directory changed during the operation: ") + node.destination;
        }
        return checked;
    }

    FileOpResult validateRenameSubtree(int index) const {
        std::vector<int> pending{index};
        while(!pending.empty()) {
            const int current = pending.back();
            pending.pop_back();
            const FileOpResult checked = validate(nodes[size_t(current)]);
            if(checked != FileOpResult::SUCCESS)
                return checked;
            const auto &entries = nodes[size_t(current)].children;
            pending.insert(pending.end(), entries.cbegin(), entries.cend());
        }
        return FileOpResult::SUCCESS;
    }

    void renameDestination(const QString &name) {
        if(confirmedNode < 0 || tasks.empty() || tasks.back().node != confirmedNode)
            return;
        const QString previous = nodes[size_t(confirmedNode)].destination;
        const QString replacement = QFileInfo(previous).absolutePath() + QLatin1Char('/') + name;
        std::vector<int> pending{confirmedNode};
        while(!pending.empty()) {
            const int index = pending.back();
            pending.pop_back();
            Node &node = nodes[size_t(index)];
            node.destination = replacement + node.destination.mid(previous.size());
            pending.insert(pending.end(), node.children.cbegin(), node.children.cend());
        }
        confirmedNode = -1;
        confirmedKind = -1;
        resolution.reset();
    }

    void finishDirectory(Report &report, int index) {
        Node &node = nodes[size_t(index)];
        FileOpResult outcome = validate(node, true);
        bool sourceRemoved = false;
        if(outcome != FileOpResult::SUCCESS) {
            // No timestamp write or source removal may follow a changed path.
        } else if(node.incomplete) {
            outcome = FileOpResult::OTHER_ERROR;
            outcome.detail = QStringLiteral("Some directory entries were skipped or could not be transferred.");
        } else {
            // Stamps are restored only after children, whose creation would
            // otherwise overwrite the restored mtime. A merge keeps the old
            // destination stamps; a new directory receives the source stamps.
            const FileOpResult stamped =
                FileOperations::restoreEntryTimestamps(node.destination, node.modified, node.accessed);
            if(stamped != FileOpResult::SUCCESS)
                outcome.detail = QStringLiteral("Could not restore timestamps for ") + node.destination +
                                 QStringLiteral(": ") + stamped.detail;
            if(mode == Mode::Move) {
                FileOpResult removed = FileOperations::removeEntry(node.source);
                sourceRemoved = removed == FileOpResult::SUCCESS;
                if(removed != FileOpResult::SUCCESS) {
                    removed.code = FileOpResult::SOURCE_NOT_REMOVED;
                    if(!outcome.detail.isEmpty())
                        removed.detail += QStringLiteral("; ") + outcome.detail;
                    outcome = removed;
                }
            }
        }
        if(!node.backup.isEmpty()) {
            if(outcome == FileOpResult::SUCCESS) {
                const FileOpResult removed = FileOperations::removeEntry(node.backup);
                if(removed != FileOpResult::SUCCESS)
                    outcome = removed;
            }
            if(outcome != FileOpResult::SUCCESS)
                outcome.detail += QStringLiteral("; the previous destination is preserved at ") + node.backup;
            node.backup.clear();
        }
        result(report, index, outcome, false, sourceRemoved);
    }

    void skipNode(Report &report, int nodeIndex, FileOpResult outcome, bool skipped = false) {
        tasks.pop_back();
        result(report, nodeIndex, std::move(outcome), skipped);
        children(nodeIndex, true);
    }

    bool validatePlacement(Report &report, const Task &task, Node &node) {
        if(mode == Mode::Rename || node.kind != Directory)
            return true;
        // Recheck each real directory before mkdir: a destination ancestor can
        // have become a link after the scan, including an alias into the source.
        FileOpResult checked;
        const QString from = resolvedPath(node.source, checked);
        const QString to = checked == FileOpResult::SUCCESS ? resolvedPath(node.destination, checked) : QString();
        if(checked == FileOpResult::SUCCESS && !sameOrBelow(to, from))
            return true;
        if(checked == FileOpResult::SUCCESS) {
            checked = FileOpResult::OTHER_ERROR;
            checked.detail = QStringLiteral("A directory cannot be copied or moved into itself: ") + node.destination;
        }
        skipNode(report, task.node, checked);
        return false;
    }

    bool sameDestination(const QFileInfo &source, const QFileInfo &destination, EntryKind kind,
                         bool caseOnlyRename) const {
        if(source.absoluteFilePath() == destination.absoluteFilePath())
            return true;
        return !caseOnlyRename && kind == RegularFile && entryKind(destination) == RegularFile &&
               source.canonicalFilePath() == destination.canonicalFilePath();
    }

    bool resolveCollision(Report &report, const Task &task, Node &node, EntryKind destinationKind) {
        if(options.skipExisting ||
           (confirmedNode == task.node && confirmedKind == int(destinationKind) && resolution == Resolution::Skip)) {
            tasks.pop_back();
            confirmedNode = -1;
            resolution.reset();
            result(report, task.node, FileOpResult::NOTHING_TO_DO, true);
            children(task.node, true);
            return false;
        }
        if(confirmedNode != task.node || confirmedKind != int(destinationKind) || !resolution) {
            Conflict conflict;
            conflict.sourcePath = node.source;
            conflict.destinationPath = node.destination;
            conflict.sourceDirectory = node.kind == Directory;
            conflict.destinationDirectory = destinationKind == Directory;
            conflict.sourceSymlink = node.kind == Symlink;
            conflict.destinationSymlink = destinationKind == Symlink;
            confirmedNode = task.node;
            confirmedKind = int(destinationKind);
            resolution.reset();
            report.conflict = std::move(conflict);
            return false;
        }
        return true;
    }

    bool trySubtreeRename(Report &report, const Task &task, Node &node, EntryKind destinationKind,
                          const CancelToken &cancel) {
        if(mode != Mode::Move || node.kind != Directory || destinationKind != Missing ||
           !subtreeReadyForRename(task.node))
            return false;
        if(cancel.requested()) {
            stop(report);
            return true;
        }
        const FileOpResult subtreeValidation = validateRenameSubtree(task.node);
        if(subtreeValidation != FileOpResult::SUCCESS) {
            confirmedNode = -1;
            resolution.reset();
            skipNode(report, task.node, subtreeValidation);
            return true;
        }
        if(cancel.requested()) {
            stop(report);
            return true;
        }
        const FileOpResult renamed = FileOperations::renameDirectoryToPath(node.source, node.destination);
        if(renamed == FileOpResult::SUCCESS) {
            confirmedNode = -1;
            resolution.reset();
            tasks.pop_back();
            reportRenamedSubtree(report, task.node);
            return true;
        }
        if(!FileOperations::isCrossDeviceError(renamed)) {
            confirmedNode = -1;
            resolution.reset();
            skipNode(report, task.node, renamed);
            return true;
        }
        return false;
    }

    void commitTransfer(Report &report, const Task &task, Node &node, bool merge, bool collision, bool overwrite) {
        if(mode == Mode::Rename) {
            bool sourceRemoved = false;
            const FileOpResult outcome =
                FileOperations::renameEntryToPath(node.source, node.destination, overwrite, &sourceRemoved);
            result(report, task.node, outcome, outcome == FileOpResult::NOTHING_TO_DO, sourceRemoved);
            return;
        }
        if(node.kind != Directory) {
            bool sourceRemoved = false;
            FileOpResult outcome = FileOperations::transferEntryToPath(node.source, node.destination,
                                                                       mode == Mode::Move, overwrite, &sourceRemoved);
            result(report, task.node, outcome, outcome == FileOpResult::NOTHING_TO_DO, sourceRemoved);
            return;
        }
        if(collision) {
            const FileOpResult displaced = FileOperations::backupEntry(node.destination, node.backup);
            if(displaced != FileOpResult::SUCCESS) {
                result(report, task.node, displaced);
                children(task.node, true);
                return;
            }
        }
        // Never remove a colliding target before the replacement can exist.
        if(!merge && !QDir().mkdir(node.destination)) {
            FileOpResult outcome;
            outcome.detail = QStringLiteral("Could not create destination directory: ") + node.destination;
            if(!node.backup.isEmpty()) {
                const FileOpResult restored = FileOperations::restoreBackup(node.backup, node.destination);
                if(restored != FileOpResult::SUCCESS)
                    outcome.detail += QStringLiteral("; ") + restored.detail;
                node.backup.clear();
            }
            result(report, task.node, outcome);
            children(task.node, true);
            return;
        }
        if(merge) {
            node.modified = QFileInfo(node.destination).lastModified();
            node.accessed = QFileInfo(node.destination).lastRead();
        }
        tasks.push_back({task.node, true, false});
        children(task.node, false);
    }

    void execute(Report &report, const CancelToken &cancel) {
        const Task task = tasks.back();
        Node &node = nodes[size_t(task.node)];
        report.currentPath = node.source;
        if(task.finishDirectory) {
            tasks.pop_back();
            finishDirectory(report, task.node);
            return;
        }
        if(task.skip || node.preflight != FileOpResult::SUCCESS) {
            skipNode(report, task.node, task.skip ? FileOpResult(FileOpResult::NOTHING_TO_DO) : node.preflight,
                     task.skip || node.skipped);
            return;
        }
        const FileOpResult validation = validate(node);
        if(validation != FileOpResult::SUCCESS) {
            skipNode(report, task.node, validation);
            return;
        }
        if(!validatePlacement(report, task, node))
            return;
        const QFileInfo source(node.source);
        const QFileInfo destination(node.destination);
        const bool caseOnlyRename = mode == Mode::Rename &&
                                    source.absoluteFilePath() != destination.absoluteFilePath() &&
                                    equalPath(source.absoluteFilePath(), destination.absoluteFilePath());
        if(sameDestination(source, destination, node.kind, caseOnlyRename)) {
            skipNode(report, task.node, FileOpResult::NOTHING_TO_DO, true);
            return;
        }
        const EntryKind destinationKind = entryKind(destination);
        const bool merge = mode != Mode::Rename && node.kind == Directory && destinationKind == Directory;
        const bool collision = destinationKind != Missing && !merge && !caseOnlyRename;
        // This preflight decides whether to ask the user and applies their
        // answer. The filesystem can change while that answer is pending, so
        // Rust rechecks the entry immediately before its single-entry commit.
        if(collision && !resolveCollision(report, task, node, destinationKind))
            return;
        if(trySubtreeRename(report, task, node, destinationKind, cancel))
            return;
        const bool overwrite = collision && resolution == Resolution::Overwrite;
        confirmedNode = -1;
        resolution.reset();
        tasks.pop_back();
        commitTransfer(report, task, node, merge, collision, overwrite);
    }
    void executeRemoval(Report &report) {
        const Task task = tasks.back();
        tasks.pop_back();
        Node &node = nodes[size_t(task.node)];
        report.currentPath = node.source;
        if(task.skip || node.preflight != FileOpResult::SUCCESS) {
            result(report, task.node, task.skip ? FileOpResult(FileOpResult::NOTHING_TO_DO) : node.preflight,
                   task.skip);
            children(task.node, true);
            return;
        }
        FileOpResult outcome = validate(node);
        if(outcome != FileOpResult::SUCCESS) {
            result(report, task.node, outcome);
            if(!task.finishDirectory)
                children(task.node, true);
            return;
        }
        if(removalMode == RemovalMode::Permanent && node.kind == Directory && !task.finishDirectory) {
            tasks.push_back({task.node, true, false});
            children(task.node, false);
            return;
        }
        bool sourceRemoved = false;
        if(node.incomplete) {
            outcome = FileOpResult::OTHER_ERROR;
            outcome.detail = QStringLiteral("Some directory entries could not be removed.");
        } else if(removalMode == RemovalMode::Trash) {
            FileOperations::moveToTrash(node.source, outcome);
            sourceRemoved = outcome == FileOpResult::SUCCESS;
        } else {
            // Nonrecursive removal preserves entries added after the scan. Each
            // job removes at most one entry, so cancellation retains the rest.
            outcome = FileOperations::removeEntry(node.source, node.parent >= 0);
            sourceRemoved = outcome == FileOpResult::SUCCESS;
        }
        result(report, task.node, outcome, false, sourceRemoved);
    }

    void startOperation() {
        started = true;
        if(!removalMode && mode != Mode::Rename) {
            destinationDirectory = resolvedPath(destinationDirectory, destinationCheck);
            if(destinationDirectory.isEmpty() && destinationCheck == FileOpResult::SUCCESS) {
                destinationCheck = FileOpResult::DESTINATION_DOES_NOT_EXIST;
                destinationCheck.detail = QStringLiteral("The destination directory is empty.");
            }
        }
    }

    void advanceScan(Report &report, const CancelToken &cancel) {
        if(rootCursor < sources.size())
            scanRoot(report);
        else if(iterator || !directories.empty())
            scanDirectory(report, cancel);
        else {
            scanned = true;
            report.total = quint64(nodes.size());
        }
    }

    void prepareDestinations() {
        if(removalMode) {
            destinationPrepared = true;
            for(auto it = roots.rbegin(); it != roots.rend(); ++it)
                tasks.push_back({*it, false, false});
        } else {
            prepareDestination();
        }
    }

    void step(Report &report, const CancelToken &cancel, bool stopping, const std::optional<Resolution> &answer,
              const QString &newName) {
        if(stopping || cancel.requested()) {
            stop(report);
            return;
        }
        if(!started)
            startOperation();
        if(answer == Resolution::Rename)
            renameDestination(newName);
        else if(answer)
            resolution = answer;
        if(!scanned) {
            advanceScan(report, cancel);
            return;
        }
        report.total = quint64(nodes.size());
        if(!destinationPrepared) {
            prepareDestinations();
            return;
        }
        if(!tasks.empty()) {
            if(removalMode)
                executeRemoval(report);
            else
                execute(report, cancel);
        }
        report.done = tasks.empty();
    }
};

struct FileOpsService::Operation {
    OperationId id = 0;
    std::shared_ptr<WorkerState> state;
    Summary summary;
    quint64 total = 0;
    bool pending = false;
    bool cancelled = false;
    std::optional<Conflict> waiting;
    std::optional<Resolution> answer;
    QString newName;
    std::shared_ptr<Report> pendingReport;
    std::shared_ptr<Report> deliveringReport;
    std::map<int, Resolution> policies;
};

class FileOpsJob final : public PoolJob {
  public:
    FileOpsJob(FileOpsService *service, std::shared_ptr<FileOpsService::WorkerState> state, bool stopping,
               std::optional<FileOpsService::Resolution> answer, QString newName,
               std::shared_ptr<FileOpsService::Report> report)
        : m_service(service), m_state(std::move(state)), m_stopping(stopping), m_answer(answer),
          m_newName(std::move(newName)), m_report(std::move(report)) {
    }
    void run() override {
        // A job past the pool's pop MUST report even when already cancelled.
        m_state->step(*m_report, cancelToken(), m_stopping, m_answer, m_newName);
        m_report->ready.store(true, std::memory_order_release);
        QMetaObject::invokeMethod(m_service, "acceptReport", Qt::QueuedConnection);
    }

  private:
    FileOpsService *m_service;
    std::shared_ptr<FileOpsService::WorkerState> m_state;
    bool m_stopping;
    std::optional<FileOpsService::Resolution> m_answer;
    QString m_newName;
    std::shared_ptr<FileOpsService::Report> m_report;
};

FileOpsService::FileOpsService(WorkerPool &pool, QObject *parent) : QObject(parent), m_pool(pool) {
    qRegisterMetaType<Conflict>();
    qRegisterMetaType<ItemResult>();
    qRegisterMetaType<Summary>();
}

FileOpsService::~FileOpsService() {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    try {
        m_closing = true;
        // No worker ever waits for a conflict reply. Drain first: the pool may
        // silently discard a marked queued job without calling its run().
        auto drained = m_pool.drain(PoolOwner::FileOps);
        m_pool.cancel(PoolOwner::FileOps);
        m_pool.waitForOwner(PoolOwner::FileOps);
        if(m_operation && m_operation->state->started) {
            // Queued Qt deliveries die with their receiver. Retain the actual
            // reports so shutdown cannot silently lose a completed item's outcome,
            // or the only location of a displaced destination.
            const auto logReport = [](const std::shared_ptr<Report> &report) {
                if(!report)
                    return;
                for(size_t index = report->observedItems; index < report->items.size(); ++index) {
                    const ItemResult &item = report->items[index];
                    qInfo().noquote() << "[FileOpsService] shutdown:" << item.sourcePath << "->" << item.destinationPath
                                      << FileOperations::decodeResult(item.result);
                }
                report->observedItems = report->items.size();
            };
            logReport(m_operation->deliveringReport);
            logReport(m_operation->pendingReport);
            // Close the iterator and retain/report backups on a worker. Consume the
            // report directly after the barrier, without UI callbacks in a destructor.
            auto finalReport = std::make_shared<Report>();
            m_pool.submit(
                PoolOwner::FileOps, -1,
                std::make_unique<FileOpsJob>(this, m_operation->state, true, std::nullopt, QString(), finalReport));
            m_pool.waitForOwner(PoolOwner::FileOps);
            logReport(finalReport);
        }
    } catch(...) {
        qFatal("FileOpsService shutdown cleanup failed");
    }
}

FileOpsService::OperationId FileOpsService::start(const QStringList &sources, const QString &destinationDirectory,
                                                  Mode mode, const Options &options) {
    if(mode == Mode::Rename)
        return 0;
    auto state = std::make_shared<WorkerState>();
    state->sources = sources;
    state->destinationDirectory = destinationDirectory;
    state->mode = mode;
    state->options = options;
    return beginOperation(std::move(state));
}

FileOpsService::OperationId FileOpsService::startRemoval(const QStringList &sources, RemovalMode mode) {
    auto state = std::make_shared<WorkerState>();
    state->sources = sources;
    state->removalMode = mode;
    return beginOperation(std::move(state));
}

FileOpsService::OperationId FileOpsService::startRename(const QString &source, const QString &newName) {
    auto state = std::make_shared<WorkerState>();
    state->sources = {source};
    state->renameName = newName;
    state->mode = Mode::Rename;
    return beginOperation(std::move(state));
}

FileOpsService::OperationId FileOpsService::beginOperation(std::shared_ptr<WorkerState> state) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    if(m_closing || busy() || state->sources.isEmpty())
        return 0;
    m_operation = std::make_unique<Operation>();
    m_operation->id = ++m_nextOperationId;
    m_operation->state = std::move(state);
    const OperationId id = m_operation->id;
    submitNext();
    return id;
}

bool FileOpsService::busy() const {
    return bool(m_operation);
}

void FileOpsService::submitNext() {
    if(m_closing || !m_operation || m_operation->pending)
        return;
    m_operation->pending = true;
    const auto answer = m_operation->answer;
    m_operation->answer.reset();
    const QString newName = std::exchange(m_operation->newName, {});
    m_operation->pendingReport = std::make_shared<Report>();
    m_pool.submit(PoolOwner::FileOps, -1,
                  std::make_unique<FileOpsJob>(this, m_operation->state, m_operation->cancelled, answer, newName,
                                               m_operation->pendingReport));
}

void FileOpsService::cancel(OperationId operationId) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    if(!m_operation || (operationId && operationId != m_operation->id) || m_operation->cancelled)
        return;
    m_operation->cancelled = true;
    m_operation->waiting.reset();
    // A report may contain several already-committed entries (the native
    // directory rename reports its whole subtree atomically). Do not queue a
    // cancellation finalizer from an item callback: a nested event loop could
    // deliver it and retire the operation before this report is fully counted.
    if(m_operation->deliveringReport)
        return;
    auto drained = m_pool.drain(PoolOwner::FileOps);
    m_pool.cancel(PoolOwner::FileOps);
    if(!drained.empty()) {
        m_operation->pending = false;
        if(!m_operation->state->started) {
            finish();
            return;
        }
    }
    // If a job is running (or its report is queued), it always reports. If the
    // sole pending job was drained, a fresh unmarked finalizer closes the scan.
    if(!m_operation->pending)
        submitNext();
}

void FileOpsService::resolve(OperationId operationId, quint64 conflictId, Resolution resolution, bool all,
                             const QString &newName) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    if(!m_operation || m_operation->id != operationId || !m_operation->waiting ||
       m_operation->waiting->id != conflictId || m_operation->cancelled)
        return;
    if(resolution == Resolution::Rename && !safeBasename(newName))
        return;
    if(all && resolution != Resolution::Rename)
        m_operation->policies[conflictKind(*m_operation->waiting)] = resolution;
    m_operation->waiting.reset();
    m_operation->answer = resolution;
    m_operation->newName = resolution == Resolution::Rename ? newName : QString();
    submitNext();
}

void FileOpsService::acceptReport() {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    if(m_closing || !m_operation)
        return;
    const auto report = m_operation->pendingReport;
    if(!report || !report->ready.load(std::memory_order_acquire))
        return;
    QPointer<FileOpsService> guard(this);
    const OperationId id = m_operation->id;
    m_operation->pending = false;
    m_operation->total = report->total;
    m_operation->deliveringReport = report;
    m_operation->pendingReport.reset();
    for(const auto &item : report->items) {
        Summary &summary = m_operation->summary;
        ++summary.completed;
        if(item.skipped)
            ++summary.skipped;
        else if(item.result == FileOpResult::SOURCE_NOT_REMOVED ||
                (item.result == FileOpResult::SUCCESS && !item.result.detail.isEmpty()))
            ++summary.warnings;
        else if(item.result == FileOpResult::SUCCESS)
            ++summary.succeeded;
        else
            ++summary.failed;
        ++report->observedItems;
        emit itemFinished(id, item);
        if(!guard || !m_operation || m_operation->id != id)
            return;
    }
    m_operation->deliveringReport.reset();
    emit progress(id, m_operation->summary.completed, report->total, report->currentPath);
    if(!guard || !m_operation || m_operation->id != id)
        return;
    if(report->done) {
        m_operation->cancelled = m_operation->cancelled || report->cancelled;
        finish();
        return;
    }
    if(m_operation->cancelled) {
        submitNext();
        return;
    }
    if(report->conflict) {
        Conflict conflict = *report->conflict;
        conflict.id = ++m_nextConflictId;
        m_operation->waiting = conflict;
        const auto policy = m_operation->policies.find(conflictKind(conflict));
        if(policy != m_operation->policies.end())
            resolve(id, conflict.id, policy->second);
        else
            emit this->conflict(id, conflict);
        return;
    }
    submitNext();
}

void FileOpsService::finish() {
    const OperationId id = m_operation->id;
    Summary summary = m_operation->summary;
    summary.cancelled = m_operation->cancelled;
    m_operation.reset();
    emit finished(id, summary);
}
