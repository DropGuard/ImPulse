/*
 * Core's editing, as an object: the edit contract (edit_template), the
 * in-memory transforms, the crop panel toggle, the save contract that commits
 * the edited image, discard and edit recovery. Owns no state of its own: it
 * reads State and the selection, edits through the model, asks navigation
 * whether the interaction state allows an edit (and lets it explain a
 * refusal), and speaks through the overlay, dialog and crop seams. The
 * coordinator's info projection is NOT owned: it is called back through
 * INavigationHost. The listing materializes on first load, so the model
 * arrives via attachModel.
 */

#include "editcontroller.h"
#include <utility>

#include "appstate.h"
#include "selectionquery.h"
#include "navigationcontroller.h"
#include "components/directorymodel.h"
#include "gui/dialoghost.h"
#include "gui/icropsurface.h"
#include "gui/ioverlayhost.h"
#include "settings.h"
#include "utils/fileoperations.h"
#include "utils/imagelib.h"

#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QPointer>
#include <QStringList>
#include <QUuid>

EditController::EditController(const State &state, const SelectionQuery &selection, NavigationController &nav,
                               INavigationHost *host, DialogHost *dialogs, IOverlayHost *overlays, ICropSurface *crop,
                               bool windowed, QObject *parent)
    : QObject(parent), m_state(state), m_selection(selection), m_nav(nav), m_host(host), m_dialogs(dialogs),
      m_overlays(overlays), m_crop(crop), m_windowed(windowed) {
}

void EditController::attachModel(DirectoryModel *model) {
    m_model = model;
    // an edit computes on the pool, so its failure arrives after the keystroke
    connect(&m_model->documents(), &DocumentOperations::editFailed, this, &EditController::onEditFailed);
    connect(&m_model->documents(), &DocumentOperations::saveStateChanged, this, [this] {
        m_overlays->setSaving(m_model->documents().saveBusy());
    });
}

void EditController::onEditFailed() {
    m_overlays->showError(tr("Could not edit this image"));
}

// A command issued behind a keystroke acts on its result. The guard is for
// the queue the model keeps: it is not this object's to outlive.
void EditController::afterEdits(const QString &path, std::function<void()> command) {
    const auto stamp = m_nav.presentationStamp();
    m_model->documents().afterEdits(
        path, [self = QPointer<EditController>(this), stamp, path, command = std::move(command)] {
            if(self && self->m_nav.isPresentationCurrent(stamp) && self->m_selection.selectedPath() == path)
                command();
        });
}

void EditController::setOverlayHost(IOverlayHost *overlays) {
    m_overlays = overlays;
}

void EditController::rotateLeft() {
    rotateByDegrees(-90);
}

void EditController::rotateRight() {
    rotateByDegrees(90);
}

void EditController::toggleCropPanel() {
    if(!m_crop)
        return; // headless without a crop fake: nothing to toggle
    if(m_model->listing().isEmpty())
        return;
    // the folder view cannot reach this (no binding, and the panel refuses it
    // silently anyway); a running clock can, and it would move the image out
    // from under a selection in progress
    if(m_nav.interactionState() == NavigationController::InteractionState::Slideshow) {
        m_nav.refuseEdit();
        return;
    }
    if(m_crop->isActive() || m_state.hasActiveImage)
        m_crop->toggle();
}

void EditController::requestSavePath() {
    if(!m_windowed || m_model->listing().isEmpty())
        return;
    // the dialog opens on the landed edit: one still computing would change
    // the image under it and the guard below would refuse the save
    const QString path = m_selection.selectedPath();
    afterEdits(path, [this, path] {
        askSavePath(path);
    });
}

void EditController::askSavePath(const QString &path) {
    // an edited image earns a fresh target: Save As's quick path writes a
    // copy, and the original survives until Ctrl+S deliberately says
    // otherwise — the same law that keeps the disk off the bare keys
    const QPointer<EditController> guard(this);
    const auto stamp = m_nav.presentationStamp();
    const auto img = m_model->cachedImage(path);
    const QString suggested = (img && img->isEdited()) ? FileOperations::nextFreeVariantPath(path) : path;
    const QString destination = m_dialogs->getSaveFileName(suggested);
    if(!guard || !guard->m_nav.isPresentationCurrent(stamp) || guard->m_selection.selectedPath() != path)
        return;
    if(destination.isEmpty())
        return;
    if(m_model->cachedImage(path) != img) {
        m_overlays->showError(tr("The selected image changed while the save dialog was open. Try again."));
        return;
    }
    saveFile(path, destination);
}

void EditController::showResizeDialog() {
    if(m_model->listing().isEmpty())
        return;
    // the gate is here as well as in resize(): the dialog is modal but exec()
    // blocks only input, never the slideshow clock — a tick would fire behind
    // it and the edit would land on an image the user is no longer looking at
    if(m_nav.interactionState() == NavigationController::InteractionState::Slideshow) {
        m_nav.refuseEdit();
        return;
    }
    // the image on screen is held; resizing one still decoding waits for it
    auto img = m_model->cachedImage(m_selection.selectedPath());
    if(img)
        m_dialogs->showResizeDialog(img->size());
}

// The edit contract: a transform applied to the selection, in memory. There is
// no "save" variant and no action name any more — the folder view's
// flush-immediately mode retired
// with the view-scoped keymap, because a thumbnail cannot show the result of a
// transform and writing behind an invisible confirmation is a silent rewrite.
// The disk is reached only by Ctrl+S / Ctrl+Shift+S, the same chords in both
// views, and `saveFile` is their contract.
template <typename... Args>
void EditController::edit_template(
    const std::function<std::unique_ptr<const QImage>(std::shared_ptr<const QImage>, Args...)> &editFunc,
    Args &&...as) {
    if(m_model->listing().isEmpty())
        return;
    // the edit contract is a property of the interaction state, not of this
    // call: a slideshow has no single image to edit — the clock moves on by
    // itself and the next tick's unloadExcept would discard whatever we wrote.
    // Checking the state (not "is the timer running") is what makes the rule
    // survive a future change to how the clock is stored.
    switch(m_nav.interactionState()) {
    case NavigationController::InteractionState::Slideshow:
        // refused BEFORE the save confirmation: asking "save the change?"
        // about an edit we are about to refuse would be a lie
        m_nav.refuseEdit();
        return;
    case NavigationController::InteractionState::FolderView:
        // refused silently: the folder view binds no edit, so a caller that
        // gets here skipped the keymap (invokeAction checks no scope). A
        // thumbnail cannot show a transform, and editing the selection meant a
        // synchronous full decode plus two whole-file digests per selected
        // file on the UI thread.
        return;
    case NavigationController::InteractionState::Document: break;
    }
    // the edit target is the image on screen, never a selection: only that
    // image can show the result and be saved by Ctrl+S
    const QString path = m_state.currentFilePath;
    if(path.isEmpty())
        return;
    // the transform runs on the pool, after this frame is gone: it owns copies
    DocumentOperations::EditTransform transform = [editFunc, as...](std::shared_ptr<const QImage> pixels) mutable {
        return editFunc(std::move(pixels), as...);
    };
    const QPointer<EditController> guard(this);
    const auto stamp = m_nav.presentationStamp();
    const auto stillCurrent = [guard, stamp] {
        return guard && guard->m_nav.isPresentationCurrent(stamp);
    };
    const bool accepted = m_model->documents().editImage(path, transform);
    if(!stillCurrent())
        return;
    if(!accepted) {
        m_overlays->showError(tr("Could not edit this image"));
        if(!stillCurrent())
            return;
    }
    m_host->updateInfoString();
}

void EditController::flipH() {
    edit_template({ImageLib::flippedH});
}

void EditController::flipV() {
    edit_template({ImageLib::flippedV});
}

void EditController::rotateByDegrees(int degrees) {
    edit_template({ImageLib::rotated}, degrees);
}

void EditController::resize(QSize size) {
    // the command stands on its own: DialogHost::resizeRequested connects
    // straight here. The clock is refused with feedback here; the folder view
    // is refused silently by edit_template, like every other edit.
    if(m_nav.interactionState() == NavigationController::InteractionState::Slideshow) {
        m_nav.refuseEdit();
        return;
    }
    edit_template({ImageLib::scaled}, size, QI_FILTER_HIGH_QUALITY);
}

// The crop key and its surface live in the document view's keymap; should a
// caller reach this from the folder view anyway, edit_template refuses it.
void EditController::crop(QRect rect) {
    edit_template({ImageLib::cropped}, rect);
}

void EditController::cropAndSave(QRect rect) {
    const QPointer<EditController> guard(this);
    const auto stamp = m_nav.presentationStamp();
    edit_template({ImageLib::cropped}, rect);
    if(!guard || !guard->m_nav.isPresentationCurrent(stamp))
        return;
    const QString path = m_selection.selectedPath();
    saveFile(path, path, false);
}

void EditController::finishSave(const QPointer<EditController> &self, NavigationController::PresentationStamp stamp,
                                QString selection, const QString &filePath, const QString &newPath, bool showSuccess,
                                DocumentOperations::SaveResult result) {
    const auto stillCurrent = [&] {
        return self && self->m_nav.isPresentationCurrent(stamp) && self->m_selection.selectedPath() == selection;
    };
    if(!stillCurrent())
        return;
    if(result == DocumentOperations::SaveResult::SourceChanged) {
        self->m_overlays->showError(tr("The original changed. Keep your edit by saving to a new PNG file."));
        return;
    }
    if(result != DocumentOperations::SaveResult::Saved) {
        self->m_overlays->showError(tr("Could not save file"));
        return;
    }
    if(!self->m_model->documents().hasEdit(filePath)) {
        self->m_overlays->hideSaveOverlay();
        if(!stillCurrent())
            return;
    }
    // Model ownership of the saved draft is already resolved. Only a
    // still-current UI follows the new path and publishes.
    if(self->m_state.currentFilePath == filePath && newPath != filePath &&
       self->m_model->listing().containsFile(newPath) && self->m_state.viewMode.value() == MODE_DOCUMENT) {
        const bool followed = self->m_nav.loadPath(newPath);
        if(!followed || self.isNull())
            return;
        // The successful follow deliberately advances the target. Adopt it
        // only after its guarded navigation has returned.
        stamp = self->m_nav.presentationStamp();
        if(stamp.path != newPath)
            return;
        selection = self->m_selection.selectedPath();
    }
    if(showSuccess) {
        self->m_overlays->showMessageSuccess(tr("File saved"));
        if(!stillCurrent())
            return;
    }
    self->m_host->updateInfoString();
}

void EditController::saveFile(const QString &filePath, const QString &newPath, bool showSuccess) {
    auto stamp = m_nav.presentationStamp();
    QString selection = m_selection.selectedPath();
    m_model->documents().saveFile(
        filePath, newPath,
        [self = QPointer<EditController>(this), stamp, selection, filePath, newPath, showSuccess](auto result) mutable {
            if(self)
                self->finishSave(self, stamp, selection, filePath, newPath, showSuccess, result);
        });
}
void EditController::saveCurrentFile() {
    saveCurrentFileAs(m_selection.selectedPath());
}

void EditController::saveCurrentFileAs(const QString &destPath) {
    if(m_model->listing().isEmpty())
        return;
    const QString path = m_selection.selectedPath();
    saveFile(path, destPath);
}

void EditController::undoEdit() {
    const QString path = m_state.currentFilePath;
    if(!path.isEmpty())
        m_model->documents().undoEdit(path);
}

void EditController::discardEdits() {
    if(m_model->listing().isEmpty())
        return;
    // a keystroke still computing is discarded too: the discard waits for it
    const QString path = m_selection.selectedPath();
    afterEdits(path, [this, path] {
        const QPointer<EditController> guard(this);
        const auto stamp = m_nav.presentationStamp();
        m_model->documents().discardEdit(path);
        if(guard && guard->m_nav.isPresentationCurrent(stamp))
            m_overlays->hideSaveOverlay();
    });
}

void EditController::recoverEdits() {
    if(!m_windowed)
        return;
    const auto edits = m_model->documents().recoverableEdits();
    if(edits.isEmpty()) {
        m_overlays->showMessage(tr("No edits to recover."));
        return;
    }
    QStringList labels;
    for(const auto &edit : edits)
        labels.append(tr("%1 — %2").arg(edit.sourcePath, edit.id.toString(QUuid::WithoutBraces).left(8)));
    const QPointer<EditController> guard(this);
    const auto stamp = m_nav.presentationStamp();
    const auto stillCurrent = [guard, stamp] {
        return guard && guard->m_nav.isPresentationCurrent(stamp);
    };
    const int index = m_dialogs->chooseEditDraft(labels);
    if(!stillCurrent() || index < 0 || index >= edits.size())
        return;
    const auto draft = edits.at(index);
    const QFileInfo original(draft.sourcePath);
    const QString directory = original.absoluteDir().exists() ? original.absolutePath() : QDir::homePath();
    const QString suggested = QDir(directory).filePath(original.completeBaseName() + tr("-recovered.png"));
    const QString destination = m_dialogs->getRecoveryFileName(suggested);
    if(!stillCurrent() || destination.isEmpty())
        return;
    // Export owns its worker operation and resolves draft consumption even
    // after this UI retires. Only the report's presentation is conditional.
    m_model->documents().exportRecoveredEdit(draft.id, destination, this, [guard, stamp](bool recovered) {
        if(!guard || !guard->m_nav.isPresentationCurrent(stamp))
            return;
        if(recovered)
            guard->m_overlays->showMessageSuccess(tr("Edit recovered to a new file."));
        else
            guard->m_overlays->showError(tr("Could not export the draft. Choose a new PNG file."));
    });
}
