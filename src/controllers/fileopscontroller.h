#pragma once

// Core's file operations, as an object: delete and trash, rename, reload,
// copy and move (quick, current-file and interactive), reveal in the file
// manager, the open dialog. See the .cpp header for what it owns and what it
// only borrows.

#include <QList>
#include <QObject>
#include <QString>

#include "components/fileopsservice.h"
#include "gui/dialogs/dialogresult.h"
#include "utils/fileopresult.h" // FileOpResult
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <variant>

struct State;
class DirectoryModel;
struct SelectionContext;
class INavigationHost;
class ICoreView;
class IOverlayHost;
class IUserInteractions;
class DialogHost;
class WorkerPool;

class FileOpsController : public QObject {
    Q_OBJECT
  public:
    // Every seam is borrowed. ui and overlays are the two a caller may replace
    // after construction (Core::setUserInteractions / setOverlayHost), so the
    // controller takes them by setter too and Core forwards each replacement:
    // a copy taken once at construction would keep answering to the old one.
    FileOpsController(const State &state, const SelectionContext &selection, INavigationHost *host, ICoreView *view,
                      DialogHost *dialogs, IUserInteractions *ui, IOverlayHost *overlays, WorkerPool &pool,
                      QObject *parent = nullptr);
    // the listing materializes on first load — the model arrives then
    void attachModel(DirectoryModel *model);
    void setUserInteractions(IUserInteractions *ui);
    void setOverlayHost(IOverlayHost *overlays);
    bool fileOperationBusy() const;

  public slots:
    // what a keystroke, an overlay or a drop ends up invoking — the
    // ActionManager and the signal connects in core.cpp land here directly
    void removePermanent();
    void moveToTrash();
    void reloadImage();
    void reloadImage(const QString &filePath);
    void renameCurrentSelection(const QString &newName);
    void showRenameDialog();
    void showOpenDialog();
    void showInDirectory();
    void quickCopyToFixedDirectory();
    void copyCurrentFile(const QString &destDirectory);
    void moveCurrentFile(const QString &destDirectory);
    void interactiveCopy(const QList<QString> &paths, const QString &destDirectory);
    void interactiveMove(const QList<QString> &paths, const QString &destDirectory);
    void cancelFileOperation();

  private:
    enum class MediaRelease {
        Unneeded,
        UpdatesDisabled,
        Closed
    };
    struct Transfer {
        Transfer(FileOpsService::Mode requestedMode, bool isQuickCopy = false)
            : mode(requestedMode), quickCopy(isQuickCopy) {
        }

        FileOpsService::Mode mode;
        bool quickCopy;
    };
    struct Removal {
        Removal(FileOpsService::RemovalMode requestedMode, quint64 requestedTotal)
            : mode(requestedMode), total(requestedTotal) {
        }

        FileOpsService::RemovalMode mode;
        quint64 total;
        quint64 succeeded = 0;
    };
    using OperationKind = std::variant<Transfer, Removal>;
    struct ActiveUiOperation {
        ActiveUiOperation(FileOpsService::OperationId operationId, quint64 startedGeneration,
                          OperationKind operationKind, QString sourcePath)
            : id(operationId), generation(startedGeneration), kind(std::move(operationKind)),
              source(std::move(sourcePath)) {
        }

        FileOpsService::OperationId id;
        quint64 generation;
        OperationKind kind;
        QString source;
        QStringList failureReport;
        MediaRelease mediaRelease = MediaRelease::Unneeded;
        bool sourceRemoved = false;
    };

    void prepareOperation(FileOpsService::OperationId operationId, OperationKind kind, const QString &source,
                          bool releaseCurrent);
    bool hasActiveOperation(FileOpsService::OperationId operationId) const;
    void startRemoval(const QStringList &paths, FileOpsService::RemovalMode mode);
    void reportBatchRemoval(const QString &doneVerb, quint64 total, quint64 successCount) const;
    using IdleCheck = std::function<bool()>;
    bool finishMediaRelease(const ActiveUiOperation &operation, const IdleCheck &stillIdle);
    bool finishOperationDialogs(const IdleCheck &stillIdle);
    void reportRemovalFinished(const Removal &removal, const FileOpsService::Summary &summary,
                               const QStringList &failureReport);
    void reportTransferFinished(const Transfer &transfer, const FileOpsService::Summary &summary,
                                const QStringList &failureReport);
    void startFileOperation(const QList<QString> &paths, const QString &destination, Transfer transfer,
                            const FileOpsService::Options &options = {}, bool releaseCurrent = false);
    void onFileOperationProgress(FileOpsService::OperationId operationId, quint64 completed, quint64 total,
                                 const QString &currentPath, quint64 discovered);
    void onFileOperationConflict(FileOpsService::OperationId operationId, const FileOpsService::Conflict &conflict);
    void onFileOperationItem(FileOpsService::OperationId operationId, const FileOpsService::ItemResult &item);
    void onFileOperationFinished(FileOpsService::OperationId operationId, const FileOpsService::Summary &summary);

    const State &m_state;
    const SelectionContext &m_selection;
    INavigationHost *m_host;
    ICoreView *m_view;
    DialogHost *m_dialogs;
    IUserInteractions *m_ui;
    IOverlayHost *m_overlays;
    FileOpsService m_fileOps;
    std::optional<ActiveUiOperation> m_activeUiOperation;
    quint64 m_startedGeneration = 0;
    DirectoryModel *m_model = nullptr; // arrives via attachModel
};
