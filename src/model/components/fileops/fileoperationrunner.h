#pragma once

#include "components/fileopsservice.h"

#include <QString>
#include <QStringList>
#include <atomic>
#include <memory>
#include <optional>
#include <vector>

class CancelToken;

// Worker-side directory planning and execution for one file operation. The Qt
// FileOpsService owns scheduling, conflict replies and delivery; this class owns
// only the scan/execute state produced on a worker thread. One instance is
// shared by the service and the short-lived pool jobs it submits.
class FileOperationRunner {
  public:
    struct Report {
        std::atomic_bool ready{false};
        quint64 discovered = 0;
        quint64 total = 0; // zero until the scan has finished
        QString currentPath;
        std::vector<FileOpsService::ItemResult> items;
        size_t observedItems = 0; // GUI-side accounting, also read during shutdown
        std::optional<FileOpsService::Conflict> conflict;
        bool done = false;
        bool cancelled = false;
    };

    static std::shared_ptr<FileOperationRunner> transfer(const QStringList &sources,
                                                         const QString &destinationDirectory, FileOpsService::Mode mode,
                                                         const FileOpsService::Options &options);
    static std::shared_ptr<FileOperationRunner> removal(const QStringList &sources, FileOpsService::RemovalMode mode);
    static std::shared_ptr<FileOperationRunner> rename(const QString &source, const QString &newName);
    static bool safeBasename(const QString &name);
    static int conflictKind(const FileOpsService::Conflict &conflict);

    bool hasSources() const;
    bool hasStarted() const;
    void step(Report &report, const CancelToken &cancel, bool stopping,
              const std::optional<FileOpsService::Resolution> &answer, const QString &newName);

  private:
    FileOperationRunner();
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
