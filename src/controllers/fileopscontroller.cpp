/*
 * Core's file operations, as an object: delete and trash, rename, reload,
 * copy and move (quick, current-file and interactive, files and directory
 * trees), reveal in the file manager, the open dialog. It owns the active
 * operation's UI context, reads State and the selection, acts on the model,
 * and asks the user through the dialog and overlay seams. The coordinator's kernel — the
 * display sink and the info projection — is NOT owned: a failed move or
 * remove restores the image through INavigationHost. The listing
 * materializes on first load, so the model arrives via attachModel.
 *
 * A QObject because showInDirectory parents its DBus watcher here, and
 * because the action and signal connects in core.cpp land on its slots.
 */

#include "fileopscontroller.h"

#include "appstate.h"
#include "selectionquery.h"
#include "navigationcontroller.h" // INavigationHost
#include "components/directorymodel.h"
#include "components/workerpool/workerpool.h"
#include "gui/icoreview.h"
#include "gui/ioverlayhost.h"
#include "gui/iuserinteractions.h"
#include "gui/dialoghost.h"
#include "settings.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QUrl>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QPointer>
#include <algorithm>
#include <limits>
#include <utility>

namespace {
#ifdef Q_OS_WIN
constexpr auto pathSensitivity = Qt::CaseInsensitive;
#else
constexpr auto pathSensitivity = Qt::CaseSensitive;
#endif

QString cleanPath(const QString &path) {
    return QDir::cleanPath(path);
}

bool samePath(const QString &left, const QString &right) {
    return cleanPath(left).compare(cleanPath(right), pathSensitivity) == 0;
}

bool sameOrBelow(const QString &path, const QString &directory) {
    const QString candidate = cleanPath(path);
    const QString root = cleanPath(directory);
    const QString prefix = root.endsWith(QLatin1Char('/')) ? root : root + QLatin1Char('/');
    return samePath(candidate, root) || candidate.startsWith(prefix, pathSensitivity);
}
} // namespace

FileOpsController::FileOpsController(const State &state, const SelectionQuery &selection, INavigationHost *host,
                                     ICoreView *view, DialogHost *dialogs, IUserInteractions *ui,
                                     IOverlayHost *overlays, WorkerPool &pool, QObject *parent)
    : QObject(parent), m_state(state), m_selection(selection), m_host(host), m_view(view), m_dialogs(dialogs), m_ui(ui),
      m_overlays(overlays), m_fileOps(pool, this) {
    connect(&m_fileOps, &FileOpsService::progress, this, &FileOpsController::onFileOperationProgress);
    connect(&m_fileOps, &FileOpsService::conflict, this, &FileOpsController::onFileOperationConflict);
    connect(&m_fileOps, &FileOpsService::itemFinished, this, &FileOpsController::onFileOperationItem);
    connect(&m_fileOps, &FileOpsService::finished, this, &FileOpsController::onFileOperationFinished);
}

void FileOpsController::attachModel(DirectoryModel *model) {
    m_model = model;
}

void FileOpsController::setUserInteractions(IUserInteractions *ui) {
    m_ui = ui;
}

void FileOpsController::setOverlayHost(IOverlayHost *overlays) {
    m_overlays = overlays;
}

void FileOpsController::removePermanent() {
    if(m_fileOps.busy()) {
        m_overlays->showMessage(tr("Another file operation is already running."));
        return;
    }
    const auto paths = m_selection.currentSelection();
    if(!paths.count())
        return;
    // unconditional: the confirmDelete setting is gone — an unrecoverable
    // action never runs silently, whatever the config carries
    QString msg;
    if(paths.count() > 1)
        msg = tr("Delete ") + QString::number(paths.count()) + tr(" items permanently?");
    else
        msg = tr("Delete item permanently?");
    if(!m_ui->showConfirmation(tr("Delete permanently"), msg))
        return;
    startRemoval(paths, FileOpsService::RemovalMode::Permanent);
}

void FileOpsController::moveToTrash() {
    if(m_fileOps.busy()) {
        m_overlays->showMessage(tr("Another file operation is already running."));
        return;
    }
    const auto paths = m_selection.currentSelection();
    if(!paths.count())
        return;
    if(settings->confirmTrash()) {
        QString msg;
        if(paths.count() > 1)
            msg = tr("Move ") + QString::number(paths.count()) + tr(" items to trash?");
        else
            msg = tr("Move item to trash?");
        if(!m_ui->showConfirmation(tr("Move to trash"), msg))
            return;
    }
    startRemoval(paths, FileOpsService::RemovalMode::Trash);
}

void FileOpsController::reloadImage() {
    reloadImage(m_selection.selectedPath());
}

void FileOpsController::reloadImage(const QString &filePath) {
    if(m_model->listing().isEmpty())
        return;
    m_model->reload(filePath);
}

void FileOpsController::renameCurrentSelection(const QString &newName) {
    const QString oldPath = m_selection.selectedPath();
    if(!m_model->listing().fileCount() || newName.isEmpty() || oldPath.isEmpty())
        return;
    // The watcher follows successful renames just as it follows external moves.
    const auto image = samePath(oldPath, m_state.currentFilePath) ? m_model->cachedImage(oldPath) : nullptr;
    const bool releaseCurrent = image && (image->type() == ANIMATED || image->type() == VIDEO);
    startFileOperation({oldPath}, newName, FileOpsService::Mode::Rename, {}, tr("Rename"), releaseCurrent);
}

void FileOpsController::startRemoval(const QStringList &paths, FileOpsService::RemovalMode mode) {
    if(paths.isEmpty())
        return;
    // A modal confirmation can run a nested event loop and start other work.
    if(m_fileOps.busy()) {
        m_overlays->showMessage(tr("Another file operation is already running."));
        return;
    }
    const QString source = m_state.currentFilePath;
    const QString title =
        mode == FileOpsService::RemovalMode::Permanent ? tr("Delete permanently") : tr("Move to trash");
    const auto pathContainsCurrent = [&source](const QString &path) {
        return sameOrBelow(source, path);
    };
    bool releaseCurrent = false;
    if(m_model && std::any_of(paths.cbegin(), paths.cend(), pathContainsCurrent)) {
        const auto image = m_model->cachedImage(source);
        releaseCurrent = image && (image->type() == ANIMATED || image->type() == VIDEO);
    }
    // The first worker only scans. It cannot reach a mutation until its report
    // is accepted here, after the current decoder has released its file.
    const auto id = m_fileOps.startRemoval(paths, mode);
    if(!prepareOperation(id, Removal{mode, quint64(paths.size())}, source, title, releaseCurrent))
        return;
    onFileOperationProgress(id, 0, 0, {});
}

bool FileOpsController::prepareOperation(FileOpsService::OperationId operationId, OperationKind kind,
                                         const QString &source, const QString &title, bool releaseCurrent) {
    if(operationId == 0)
        return false;
    m_activeUiOperation.emplace(ActiveUiOperation{operationId, ++m_startedGeneration, std::move(kind), source, title,
                                                  releaseCurrent ? MediaRelease::Requested : MediaRelease::Unneeded});
    return releaseCurrentImage(operationId);
}

bool FileOpsController::hasActiveOperation(FileOpsService::OperationId operationId) const {
    return m_activeUiOperation && m_activeUiOperation->id == operationId;
}

bool FileOpsController::releaseCurrentImage(FileOpsService::OperationId operationId) {
    if(!m_activeUiOperation || m_activeUiOperation->id != operationId)
        return false;
    if(m_activeUiOperation->mediaRelease != MediaRelease::Requested)
        return true;
    QPointer<FileOpsController> guard(this);
    m_activeUiOperation->mediaRelease = MediaRelease::UpdatesDisabled;
    m_view->setUpdatesEnabled(false);
    if(!guard || !m_activeUiOperation || m_activeUiOperation->id != operationId)
        return false;
    if(!samePath(m_state.currentFilePath, m_activeUiOperation->source)) {
        m_activeUiOperation->mediaRelease = MediaRelease::Unneeded;
        m_view->setUpdatesEnabled(true);
        return guard && guard->hasActiveOperation(operationId);
    }
    // closeImage tears down before notifying observers. Commit that release
    // before entering it, so a synchronous cancellation can restore the media.
    m_activeUiOperation->mediaRelease = MediaRelease::Closed;
    m_view->closeImage();
    return guard && guard->hasActiveOperation(operationId);
}

// A batch reports both its successes and its refusals in one message — a
// second call would replace the first — error-styled whenever anything failed,
// so the success styling keeps meaning "all of it worked".
void FileOpsController::reportBatchRemoval(const QString &doneVerb, quint64 total, quint64 successCount) const {
    const quint64 failedCount = total - successCount;
    if(failedCount == 0)
        m_overlays->showMessageSuccess(doneVerb + QString::number(successCount) + tr(" files"));
    else
        m_overlays->showError(doneVerb + QString::number(successCount) + tr(" files, ") + QString::number(failedCount) +
                              tr(" failed"));
}

void FileOpsController::showOpenDialog() {
    m_dialogs->showOpenDialog(m_model->listing().directoryPath());
}

void FileOpsController::showInDirectory() {
    if(!m_model)
        return;
#if defined(__linux__) || defined(__FreeBSD__)
    // org.freedesktop.FileManager1 is the whole mechanism: the session's
    // real file manager shows and selects, whatever it is — on the author's
    // machine the name is owned by a running dolphin while the activation
    // file launches nautilus, so no application-side guess can track it.
    // The mime query cannot be trusted either: when this app is itself the
    // inode/directory default it answers "impulse", and the hardcoded
    // fallback ladder then made folder view recurse into itself — twice.
    // An empty selection reveals the directory itself (selected in its
    // parent); a session without the contract gets a message, not a list
    // of guessed binaries.
    QString reveal =
        m_selection.selectedPath().isEmpty() ? m_model->listing().directoryPath() : m_selection.selectedPath();
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.FileManager1"), QStringLiteral("/org/freedesktop/FileManager1"),
        QStringLiteral("org.freedesktop.FileManager1"), QStringLiteral("ShowItems"));
    // QStringList, not QList<QUrl>: QtDBus has no marshaller for the latter,
    // the call died before reaching the bus
    msg.setArguments({QStringList{QUrl::fromLocalFile(reveal).toString()}, QString()});
    auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(msg), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        w->deleteLater();
        QDBusPendingReply<> reply = *w;
        if(reply.isError())
            m_overlays->showMessage(tr("No file manager is available to reveal the file"));
    });
#elif defined(_WIN32)
    // _WIN32, not __WIN32: the latter is not a macro any compiler defines, so
    // this branch never compiled and every platform fell through to the
    // QDesktopServices fallback below.
    QStringList args;
    args << "/select," << QDir::toNativeSeparators(m_selection.selectedPath());
    QProcess::startDetached("explorer", args);
#else
    QDesktopServices::openUrl(QUrl::fromLocalFile(m_model->listing().directoryPath()));
#endif
}

// upstream issue #636, promoted from the author's own external script: one
// keypress copies the current file into the configured folder — no dialog,
// no clobbering. Unconfigured, it says so instead of guessing.
void FileOpsController::quickCopyToFixedDirectory() {
    const QString source = m_selection.selectedPath();
    if(source.isEmpty())
        return;
    const QString destDir = settings->quickCopyDirectory();
    if(destDir.isEmpty()) {
        m_overlays->showMessage(tr("Set the quick copy folder in settings first"));
        return;
    }
    FileOpsService::Options options;
    options.createDestination = true;
    options.skipExisting = true;
    options.regularFileOnly = true;
    startFileOperation({source}, destDir, FileOpsService::Mode::Copy, options, tr("Quick copy"), false, true);
}

void FileOpsController::interactiveCopy(const QList<QString> &paths, const QString &destDirectory) {
    if(paths.isEmpty())
        return;
    startFileOperation(paths, destDirectory, FileOpsService::Mode::Copy, {}, tr("Copy"));
}

void FileOpsController::interactiveMove(const QList<QString> &paths, const QString &destDirectory) {
    if(paths.isEmpty())
        return;
    startFileOperation(paths, destDirectory, FileOpsService::Mode::Move, {}, tr("Move"));
}

void FileOpsController::moveCurrentFile(const QString &destDirectory) {
    const QString source = m_selection.selectedPath();
    if(source.isEmpty())
        return;
    startFileOperation({source}, destDirectory, FileOpsService::Mode::Move, {}, tr("Move"), true);
}

void FileOpsController::copyCurrentFile(const QString &destDirectory) {
    const QString source = m_selection.selectedPath();
    if(source.isEmpty())
        return;
    startFileOperation({source}, destDirectory, FileOpsService::Mode::Copy, {}, tr("Copy"));
}

FileOpsService::OperationId FileOpsController::startFileOperation(const QList<QString> &paths,
                                                                  const QString &destination, FileOpsService::Mode mode,
                                                                  const FileOpsService::Options &options,
                                                                  const QString &title, bool releaseCurrent,
                                                                  bool quickCopy) {
    if(paths.isEmpty())
        return 0;
    if(m_fileOps.busy()) {
        m_overlays->showMessage(tr("Another file operation is already running."));
        return 0;
    }
    const auto id = mode == FileOpsService::Mode::Rename
                        ? m_fileOps.startRename(paths.constFirst(), destination)
                        : m_fileOps.start(QStringList(paths), destination, mode, options);
    return prepareOperation(id, Transfer{mode, quickCopy}, paths.constFirst(), title,
                            releaseCurrent && samePath(paths.constFirst(), m_state.currentFilePath))
               ? id
               : 0;
}

void FileOpsController::onFileOperationProgress(FileOpsService::OperationId operationId, quint64 completed,
                                                quint64 total, const QString &currentPath) {
    if(!m_activeUiOperation || m_activeUiOperation->id != operationId || !m_ui)
        return;
    // Removal reports its outcome through overlays, without a progress dialog.
    if(std::holds_alternative<Removal>(m_activeUiOperation->kind))
        return;
    const int done = int(std::min<quint64>(completed, quint64(std::numeric_limits<int>::max())));
    const int count = int(std::min<quint64>(total, quint64(std::numeric_limits<int>::max())));
    const QString title = m_activeUiOperation->title;
    QPointer<FileOpsController> guard(this);
    m_ui->showFileOperationProgress(title, currentPath, done, count, false, [guard, operationId] {
        if(guard && guard->hasActiveOperation(operationId))
            guard->cancelFileOperation();
    });
}

void FileOpsController::onFileOperationConflict(FileOpsService::OperationId operationId,
                                                const FileOpsService::Conflict &conflict) {
    if(!m_activeUiOperation || m_activeUiOperation->id != operationId || !m_ui)
        return;
    FileReplaceMode mode = FILE_TO_FILE;
    if(conflict.sourceDirectory && conflict.destinationDirectory)
        mode = DIR_TO_DIR;
    else if(conflict.sourceDirectory)
        mode = DIR_TO_FILE;
    else if(conflict.destinationDirectory)
        mode = FILE_TO_DIR;
    const auto *transfer = std::get_if<Transfer>(&m_activeUiOperation->kind);
    const bool allowRename = !transfer || transfer->mode != FileOpsService::Mode::Rename;
    QPointer<FileOpsController> guard(this);
    m_ui->requestFileReplacement(
        conflict.sourcePath, conflict.destinationPath, mode, allowRename,
        [guard, operationId, conflictId = conflict.id](const DialogResult &answer) {
            if(!guard || !guard->hasActiveOperation(operationId))
                return;
            if(answer.cancel) {
                guard->m_fileOps.cancel(operationId);
                return;
            }
            const auto resolution = !answer.newName.isEmpty() ? FileOpsService::Resolution::Rename
                                                              : (answer.yes ? FileOpsService::Resolution::Overwrite
                                                                            : FileOpsService::Resolution::Skip);
            guard->m_fileOps.resolve(operationId, conflictId, resolution, answer.all, answer.newName);
        });
}

void FileOpsController::onFileOperationItem(FileOpsService::OperationId operationId,
                                            const FileOpsService::ItemResult &item) {
    if(!m_activeUiOperation || m_activeUiOperation->id != operationId)
        return;
    auto &operation = *m_activeUiOperation;
    auto *removal = std::get_if<Removal>(&operation.kind);
    if(!item.skipped && item.result == FileOpResult::SUCCESS && removal && item.selectedRoot)
        ++removal->succeeded;
    if(item.sourceRemoved && operation.mediaRelease == MediaRelease::Closed &&
       (samePath(item.requestedSourcePath, operation.source) ||
        (removal && removal->mode == FileOpsService::RemovalMode::Trash &&
         sameOrBelow(operation.source, item.requestedSourcePath))))
        operation.sourceRemoved = true;
    const bool warning = item.result == FileOpResult::SOURCE_NOT_REMOVED ||
                         (item.result == FileOpResult::SUCCESS && !item.result.detail.isEmpty());
    if((item.result != FileOpResult::SUCCESS && !item.skipped) || warning) {
        const QString paths =
            removal ? item.sourcePath : item.sourcePath + QStringLiteral(" -> ") + item.destinationPath;
        operation.failureReport.append(paths + QStringLiteral(": ") + FileOperations::decodeResult(item.result));
    }
}

bool FileOpsController::finishMediaRelease(const ActiveUiOperation &operation, const IdleCheck &stillIdle) {
    m_view->setUpdatesEnabled(true);
    if(!stillIdle())
        return false;
    // Skip, no-op, cancellation and SOURCE_NOT_REMOVED leave the source
    // available. Restore it only if navigation still points at that file.
    if(operation.mediaRelease == MediaRelease::Closed && !operation.sourceRemoved &&
       samePath(m_state.currentFilePath, operation.source)) {
        if(auto held = m_model ? m_model->cachedImage(operation.source) : nullptr)
            m_host->guiSetImage(held);
        else if(m_model)
            m_model->load(operation.source, true);
        if(!stillIdle())
            return false;
        m_host->updateInfoString();
        if(!stillIdle())
            return false;
    }
    m_view->repaintView();
    return stillIdle();
}

bool FileOpsController::finishOperationDialogs(const IdleCheck &stillIdle) {
    if(!m_ui)
        return true;
    m_ui->dismissFileReplacement();
    if(!stillIdle())
        return false;
    m_ui->hideFileOperationProgress();
    return stillIdle();
}

void FileOpsController::reportRemovalFinished(const Removal &removal, const FileOpsService::Summary &summary,
                                              const QStringList &failureReport) {
    if(summary.cancelled) {
        m_overlays->showMessage(
            removal.mode == FileOpsService::RemovalMode::Permanent
                ? tr("Deletion cancelled. Removed: %1 entries; completed deletions cannot be undone.")
                      .arg(summary.succeeded)
                : tr("Move to trash cancelled. Moved to trash: %1 items.").arg(removal.succeeded));
    } else if(removal.total > 1) {
        reportBatchRemoval(removal.mode == FileOpsService::RemovalMode::Permanent ? tr("Removed: ")
                                                                                  : tr("Moved to trash: "),
                           removal.total, removal.succeeded);
    } else if(removal.succeeded == 1) {
        m_overlays->showMessageSuccess(removal.mode == FileOpsService::RemovalMode::Permanent ? tr("File removed")
                                                                                              : tr("Moved to trash"));
    } else if(!failureReport.isEmpty()) {
        m_overlays->showError(failureReport.constFirst());
    }
}

void FileOpsController::reportTransferFinished(const Transfer &transfer, const FileOpsService::Summary &summary,
                                               const QStringList &failureReport) {
    if(!failureReport.isEmpty()) {
        if(m_ui)
            m_ui->showFileOperationReport(tr("File operation completed with warnings or failures."), failureReport);
    } else if(transfer.quickCopy && summary.skipped > 0 && summary.succeeded == 0) {
        m_overlays->showMessage(tr("Already in the quick copy folder"));
    } else if(summary.cancelled) {
        m_overlays->showMessage(tr("File operation cancelled."));
    } else if(summary.failed == 0 && summary.skipped > 0 && summary.succeeded == 0) {
        m_overlays->showMessage(tr("File operation skipped."));
    } else if(summary.failed == 0 && summary.succeeded > 0) {
        QString message;
        switch(transfer.mode) {
        case FileOpsService::Mode::Copy: message = tr("File copied."); break;
        case FileOpsService::Mode::Move: message = tr("File moved."); break;
        case FileOpsService::Mode::Rename: message = tr("File renamed."); break;
        }
        m_overlays->showMessageSuccess(message);
    }
}

void FileOpsController::onFileOperationFinished(FileOpsService::OperationId operationId,
                                                const FileOpsService::Summary &summary) {
    if(!m_activeUiOperation || m_activeUiOperation->id != operationId)
        return;

    // Retire every private field before entering UI callbacks. A replacement
    // operation can also finish inside one callback, so idle alone is not enough.
    const ActiveUiOperation operation = std::move(*m_activeUiOperation);
    m_activeUiOperation.reset();
    QPointer<FileOpsController> guard(this);
    const auto stillIdle = [&guard, generation = operation.generation] {
        return guard && !guard->m_activeUiOperation && guard->m_startedGeneration == generation;
    };
    const QStringList &failureReport = operation.failureReport;

    if(operation.mediaRelease == MediaRelease::UpdatesDisabled || operation.mediaRelease == MediaRelease::Closed) {
        if(!finishMediaRelease(operation, stillIdle))
            return;
    }
    if(!finishOperationDialogs(stillIdle))
        return;
    if(const auto *removal = std::get_if<Removal>(&operation.kind)) {
        reportRemovalFinished(*removal, summary, failureReport);
        if(stillIdle() && !failureReport.isEmpty() && m_ui)
            m_ui->showFileOperationReport(summary.cancelled ? tr("File operation cancelled with failures.")
                                                            : tr("File operation completed with warnings or failures."),
                                          failureReport);
        return;
    }
    reportTransferFinished(std::get<Transfer>(operation.kind), summary, failureReport);
}
void FileOpsController::cancelFileOperation() {
    if(m_activeUiOperation)
        m_fileOps.cancel(m_activeUiOperation->id);
}

bool FileOpsController::fileOperationBusy() const {
    return m_fileOps.busy();
}

void FileOpsController::showRenameDialog() {
    if(m_fileOps.busy()) {
        m_overlays->showMessage(tr("Another file operation is already running."));
        return;
    }
    if(m_model->listing().isEmpty())
        return;
    QFileInfo fi(m_selection.selectedPath());
    m_overlays->toggleRenameOverlay(fi.fileName());
}
