#pragma once

#include "utils/fileoperations.h"

#include <QObject>
#include <QStringList>
#include <memory>

class WorkerPool;
class FileOpsJob;
class FileOperationRunner;

// The GUI-thread coordinator for file operations. FileOperationRunner owns the
// worker-side directory scan, task graph and resumable execution state; this
// service owns scheduling, conflict interaction, progress, cancellation and
// result delivery. Rust owns each file/link transaction. Waiting for a conflict
// holds no worker thread.
class FileOpsService : public QObject {
    Q_OBJECT

  public:
    using OperationId = quint64;
    enum class Mode {
        Copy,
        Move,
        Rename
    };
    Q_ENUM(Mode)
    enum class RemovalMode {
        Permanent,
        Trash
    };
    Q_ENUM(RemovalMode)
    enum class Resolution {
        Overwrite,
        Skip,
        Rename
    };
    Q_ENUM(Resolution)

    struct Options {
        bool createDestination = false;
        bool skipExisting = false;
        bool regularFileOnly = false;
    };
    struct Conflict {
        quint64 id = 0;
        QString sourcePath;
        QString destinationPath;
        bool sourceDirectory = false;
        bool destinationDirectory = false;
        bool sourceSymlink = false;
        bool destinationSymlink = false;
    };
    struct ItemResult {
        QString sourcePath;
        QString destinationPath;
        FileOpResult result;
        bool skipped = false;
        bool selectedRoot = true;
        // The caller's spelling, extended by child names during a tree scan.
        // sourcePath has physically resolved ancestors for filesystem access.
        QString requestedSourcePath;
        bool sourceRemoved = false;
    };
    struct Summary {
        quint64 completed = 0;
        quint64 succeeded = 0;
        quint64 skipped = 0;
        quint64 failed = 0;
        quint64 warnings = 0;
        bool cancelled = false;
    };

    explicit FileOpsService(WorkerPool &pool, QObject *parent = nullptr);
    ~FileOpsService() override;

    // Sources are copied/moved beneath destinationDirectory, retaining names.
    // Existing real directories merge automatically, keeping destination stamps;
    // collisions of other entry kinds require a resolution unless skipExisting.
    // Returns zero while busy or for an empty request. All other outcomes are
    // asynchronous, including invalid paths and an unavailable destination.
    OperationId start(const QStringList &sources, const QString &destinationDirectory, Mode mode,
                      const Options &options);
    OperationId start(const QStringList &sources, const QString &destinationDirectory, Mode mode) {
        return start(sources, destinationDirectory, mode, Options{});
    }
    // Permanent removal scans first, then removes entries bottom-up. Trash
    // delegates each selected root to the system without traversing its tree.
    // Both share the transfer busy state, progress, cancellation and reporting;
    // removal ItemResults have an empty destinationPath.
    OperationId startRemoval(const QStringList &sources, RemovalMode mode);
    // Rename a single entry beneath its current parent. Filesystem access is
    // deferred to the worker; directories are neither scanned nor merged.
    OperationId startRename(const QString &source, const QString &newName);
    bool busy() const;
    // Zero means the current operation. Cancellation retains completed items.
    void cancel(OperationId operationId = 0);
    // all applies only to the current operation and the same source/target
    // entry kinds (regular file, directory, symlink). Rename uses a basename
    // beneath the same parent and never applies to all. Invalid names and stale
    // replies are ignored; an occupied new name asks another conflict.
    void resolve(OperationId operationId, quint64 conflictId, Resolution resolution, bool all = false,
                 const QString &newName = {});

  signals:
    // During the cancellable scan discovered grows while total remains zero.
    // Once the plan is fixed both counts equal its size.
    void progress(FileOpsService::OperationId operationId, quint64 completed, quint64 total, const QString &currentPath,
                  quint64 discovered);
    void conflict(FileOpsService::OperationId operationId, const FileOpsService::Conflict &conflict);
    void itemFinished(FileOpsService::OperationId operationId, const FileOpsService::ItemResult &result);
    void finished(FileOpsService::OperationId operationId, const FileOpsService::Summary &summary);

  private:
    friend class FileOpsJob;
    struct Operation;
    OperationId beginOperation(std::shared_ptr<FileOperationRunner> state);
    void submitNext();
    Q_SLOT void acceptReport();
    void finish();

    WorkerPool &m_pool;
    std::unique_ptr<Operation> m_operation;
    OperationId m_nextOperationId = 0;
    quint64 m_nextConflictId = 0;
    bool m_closing = false;
};

Q_DECLARE_METATYPE(FileOpsService::Conflict)
Q_DECLARE_METATYPE(FileOpsService::ItemResult)
Q_DECLARE_METATYPE(FileOpsService::Summary)
