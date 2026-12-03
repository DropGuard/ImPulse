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
#include "utils/fileoperations.h" // FileOpResult
#include <memory>
#include <optional>

struct State;
class DirectoryModel;
class SelectionQuery;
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
    FileOpsController(const State &state, const SelectionQuery &selection, INavigationHost *host, ICoreView *view,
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
    void startRemoval(const QStringList &paths, FileOpsService::RemovalMode mode);
    void outputError(const FileOpResult &error) const;
    void reportBatchRemoval(const QString &doneVerb, quint64 total, quint64 successCount) const;
    FileOpsService::OperationId startFileOperation(const QList<QString> &paths, const QString &destDirectory,
                                                   FileOpsService::Mode mode, const FileOpsService::Options &options,
                                                   const QString &title, bool currentMove = false,
                                                   bool quickCopy = false);
    void onFileOperationProgress(FileOpsService::OperationId operationId, quint64 completed, quint64 total,
                                 const QString &currentPath);
    void onFileOperationConflict(FileOpsService::OperationId operationId, const FileOpsService::Conflict &conflict);
    void onFileOperationItem(FileOpsService::OperationId operationId, const FileOpsService::ItemResult &item);
    void onFileOperationFinished(FileOpsService::OperationId operationId, const FileOpsService::Summary &summary);

    const State &m_state;
    const SelectionQuery &m_selection;
    INavigationHost *m_host;
    ICoreView *m_view;
    DialogHost *m_dialogs;
    IUserInteractions *m_ui;
    IOverlayHost *m_overlays;
    FileOpsService m_fileOps;
    FileOpsService::OperationId m_activeOperation = 0;
    FileOpsService::Mode m_activeMode = FileOpsService::Mode::Copy;
    std::optional<FileOpsService::RemovalMode> m_removalMode;
    quint64 m_removalTotal = 0;
    quint64 m_removalSucceeded = 0;
    bool m_currentImageClosed = false;
    bool m_currentSourceRemoved = false;
    bool m_quickCopy = false;
    QString m_activeTitle;
    QString m_activeSource;
    QStringList m_failureReport;
    DirectoryModel *m_model = nullptr; // arrives via attachModel
};
