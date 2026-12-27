#pragma once

// Core's editing, as an object: the in-memory transforms (rotate, flip,
// resize, crop), the crop panel toggle, the save contract that commits an
// edit, undo and discard. See the .cpp header for what it owns and
// what it only borrows.

#include <QObject>
#include <QPointer>
#include <QRect>
#include <QSize>
#include <QString>
#include <functional>
#include <memory>

#include "components/directorymodel.h"
#include "navigationcontroller.h"

class QImage;
struct State;
class DirectoryModel;
struct SelectionContext;
class NavigationController;
class INavigationHost;
class DialogHost;
class IOverlayHost;
class ICropSurface;

class EditController : public QObject {
    Q_OBJECT
  public:
    // Every seam is borrowed; crop is optional (null headless without a crop
    // fake). overlays is replaceable after construction (Core::setOverlayHost),
    // so it has a setter Core forwards to. `windowed` says whether Core built
    // a window: only a window can parent the save-as dialog.
    // It is fixed for Core's lifetime, so it is a value, not a query.
    EditController(const State &state, const SelectionContext &selection, NavigationController &nav,
                   INavigationHost *host, DialogHost *dialogs, IOverlayHost *overlays, ICropSurface *crop,
                   bool windowed, QObject *parent = nullptr);
    // the listing materializes on first load — the model arrives then
    void attachModel(DirectoryModel *model);
    void setOverlayHost(IOverlayHost *overlays);
    bool allowClose();

  public slots:
    // what a keystroke, an overlay, the crop surface or the resize dialog ends
    // up invoking — the connects in core.cpp land here directly
    void rotateLeft();
    void rotateRight();
    void flipH();
    void flipV();
    void resize(QSize size);
    void crop(QRect rect);
    void toggleCropPanel();
    void showResizeDialog();
    void discardEdits();
    void saveCurrentFile();
    void saveCurrentFileAs(const QString &destPath);
    void requestSavePath();
    void undoEdit();

  private:
    void rotateByDegrees(int degrees);
    std::function<void()> guardCommand(const QString &path, std::function<void()> command);
    void onEditFailed();
    void saveFile(const QString &filePath, const QString &newPath);
    void finishSave(const QPointer<EditController> &self, NavigationController::PresentationStamp stamp,
                    QString selection, const QString &filePath, const QString &newPath,
                    DocumentOperations::SaveResult result);
    void applyEdit(DocumentOperations::EditTransform transform);
    void requestDetachedEdit();
    void offerDetachedEdit();
    void askAboutDetachedEdit(const DetachedEdit &edit, bool retry);
    enum class DetachedPrompt {
        Idle,
        Pending,
        Asking,
        Saving
    };
    DetachedPrompt m_detachedPrompt = DetachedPrompt::Idle;

    const State &m_state;
    const SelectionContext &m_selection;
    NavigationController &m_nav;
    INavigationHost *m_host;
    DialogHost *m_dialogs;
    IOverlayHost *m_overlays;
    ICropSurface *m_crop;
    const bool m_windowed;
    DirectoryModel *m_model = nullptr; // arrives via attachModel
};
