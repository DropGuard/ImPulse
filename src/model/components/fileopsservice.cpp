#include "fileopsservice.h"
#include <QDebug>

#include "components/fileops/fileoperationrunner.h"
#include "components/workerpool/workerpool.h"

#include <QMetaObject>
#include <QPointer>
#include <QThread>
#include <algorithm>
#include <atomic>
#include <deque>
#include <map>
#include <optional>
#include <utility>
#include <vector>

import impulse.files;
import impulse.runtime;

using Report = FileOperationRunner::Report;

namespace {
using ConflictKey = std::pair<FileOperationPaths::EntryKind, FileOperationPaths::EntryKind>;

ConflictKey policyKey(const FileOpsService::Conflict &conflict) {
    using FileOperationPaths::conflictKind;
    return {conflictKind(conflict.sourceSymlink, conflict.sourceDirectory),
            conflictKind(conflict.destinationSymlink, conflict.destinationDirectory)};
}
} // namespace

struct FileOpsService::Operation {
    OperationId id = 0;
    std::shared_ptr<FileOperationRunner> state;
    Summary summary;
    quint64 total = 0;
    bool pending = false;
    bool cancelled = false;
    std::optional<Conflict> waiting;
    std::optional<Resolution> answer;
    QString newName;
    std::shared_ptr<FileOperationRunner::Report> pendingReport;
    std::shared_ptr<FileOperationRunner::Report> deliveringReport;
    std::map<ConflictKey, Resolution> policies;
};

class FileOpsJob final : public PoolJob {
  public:
    FileOpsJob(FileOpsService *service, std::shared_ptr<FileOperationRunner> state, bool stopping,
               std::optional<FileOpsService::Resolution> answer, QString newName,
               std::shared_ptr<FileOperationRunner::Report> report)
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
    std::shared_ptr<FileOperationRunner> m_state;
    bool m_stopping;
    std::optional<FileOpsService::Resolution> m_answer;
    QString m_newName;
    std::shared_ptr<FileOperationRunner::Report> m_report;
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
        if(m_operation && m_operation->state->hasStarted()) {
            // Queued Qt deliveries die with their receiver. Retain the actual
            // reports so shutdown cannot silently lose a completed item's outcome,
            // or the only location of a displaced destination.
            const auto logReport = [](const std::shared_ptr<FileOperationRunner::Report> &report) {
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
            auto finalReport = std::make_shared<FileOperationRunner::Report>();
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
    return beginOperation(FileOperationRunner::transfer(sources, destinationDirectory, mode, options));
}

FileOpsService::OperationId FileOpsService::startRemoval(const QStringList &sources, RemovalMode mode) {
    return beginOperation(FileOperationRunner::removal(sources, mode));
}

FileOpsService::OperationId FileOpsService::startRename(const QString &source, const QString &newName) {
    return beginOperation(FileOperationRunner::rename(source, newName));
}

FileOpsService::OperationId FileOpsService::beginOperation(std::shared_ptr<FileOperationRunner> state) {
    ThreadContract::requireOwner(this, Q_FUNC_INFO);
    if(m_closing || busy() || !state || !state->hasSources())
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
    m_operation->pendingReport = std::make_shared<FileOperationRunner::Report>();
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
        if(!m_operation->state->hasStarted()) {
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
    if(resolution == Resolution::Rename && !FileOperationPaths::safeBasename(newName))
        return;
    if(all && resolution != Resolution::Rename)
        m_operation->policies[policyKey(*m_operation->waiting)] = resolution;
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
    emit progress(id, m_operation->summary.completed, report->total, report->currentPath, report->discovered);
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
        const auto policy = m_operation->policies.find(policyKey(conflict));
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
