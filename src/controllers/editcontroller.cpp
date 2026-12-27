/*
 * EditController routes commands to the displayed document and owns the
 * prompt for edits that have lost their source row. DocumentOperations
 * retains those pixels until a successful export or explicit discard.
 */

#include "editcontroller.h"
#include <utility>

#include "appstate.h"
#include "navigationcontroller.h"
#include "components/directorymodel.h"
#include "gui/dialoghost.h"
#include "gui/icropsurface.h"
#include "gui/ioverlayhost.h"
#include "settings.h"

#include <QImage>
#include <QPointer>

import impulse.files;
import impulse.selection;
import impulse.pixels;

EditController::EditController(const State &state, const SelectionContext &selection, NavigationController &nav,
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
    if(m_windowed) {
        connect(&m_model->documents(), &DocumentOperations::draftDetached, this, &EditController::requestDetachedEdit);
        // A save already writing these pixels can resolve the detachment.
        connect(&m_model->documents(), &DocumentOperations::saveStateChanged, this, &EditController::offerDetachedEdit,
                Qt::QueuedConnection);
    }
}

bool EditController::allowClose() {
    const auto &docs = m_model->documents();
    if(m_detachedPrompt == DetachedPrompt::Saving || docs.saveBusy()) {
        m_overlays->showMessage(tr("Saving… Please wait."));
        return false;
    }
    if(docs.editBusy()) {
        m_overlays->showMessage(tr("Please wait for the edit to finish."));
        return false;
    }
    if(!docs.detachedEdits().isEmpty()) {
        requestDetachedEdit();
        return false;
    }
    if(docs.hasEdit(m_state.currentFilePath)) {
        m_overlays->showSaveOverlay();
        return false;
    }
    return true;
}

void EditController::requestDetachedEdit() {
    if(m_detachedPrompt != DetachedPrompt::Idle)
        return;
    m_detachedPrompt = DetachedPrompt::Pending;
    // Let the directory finish selecting its replacement row first.
    QMetaObject::invokeMethod(this, &EditController::offerDetachedEdit, Qt::QueuedConnection);
}

void EditController::offerDetachedEdit() {
    auto &docs = m_model->documents();
    if(m_detachedPrompt != DetachedPrompt::Pending || docs.saveBusy())
        return;
    const auto edits = docs.detachedEdits();
    if(edits.isEmpty()) {
        m_detachedPrompt = DetachedPrompt::Idle;
        return;
    }
    m_detachedPrompt = DetachedPrompt::Asking;
    const QPointer<EditController> guard(this);
    if(!docs.hasEdit(m_state.currentFilePath))
        m_overlays->hideSaveOverlay();
    if(guard)
        askAboutDetachedEdit(edits.constFirst(), false);
}

void EditController::askAboutDetachedEdit(const DetachedEdit &edit, bool retry) {
    using Action = DialogHost::DetachedAction;
    m_dialogs->askAboutDetachedEdit(
        edit.sourcePath, retry, [guard = QPointer<EditController>(this), edit](Action action, const QString &path) {
            if(!guard)
                return;
            guard->m_detachedPrompt = DetachedPrompt::Idle;
            auto &documents = guard->m_model->documents();
            if(action == Action::Discard) {
                if(documents.discardDetachedEdit(edit.id))
                    guard->requestDetachedEdit();
            } else if(action == Action::Save) {
                guard->m_detachedPrompt = DetachedPrompt::Saving;
                documents.exportDetachedEdit(edit.id, path, guard, [guard, edit](bool saved) {
                    if(saved) {
                        guard->m_detachedPrompt = DetachedPrompt::Idle;
                        guard->requestDetachedEdit();
                        guard->m_overlays->showMessageSuccess(tr("File saved"));
                    } else {
                        guard->m_detachedPrompt = DetachedPrompt::Asking;
                        guard->askAboutDetachedEdit(edit, true);
                    }
                });
            }
        });
}

void EditController::onEditFailed() {
    m_overlays->showError(tr("Could not edit this image"));
}

// Commands waiting on a worker must still address the same presentation.
std::function<void()> EditController::guardCommand(const QString &path, std::function<void()> command) {
    const auto stamp = m_nav.presentationStamp();
    return [self = QPointer<EditController>(this), stamp, path, command = std::move(command)] {
        if(self && self->m_nav.isPresentationCurrent(stamp) && Selection::path(self->m_selection) == path)
            command();
    };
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
    if(!m_windowed || (m_crop && m_crop->isActive()))
        return;
    const QString path = m_state.currentFilePath;
    const auto img = m_nav.displayedImage(path);
    if(!img || !m_model->documents().hasEdit(path) || m_model->cachedImage(path) != img)
        return;
    const QPointer<EditController> guard(this);
    const auto stamp = m_nav.presentationStamp();
    const QString suggested = FileOperations::nextFreeVariantPath(path);
    const QString destination = m_dialogs->getSaveFileName(suggested);
    if(!guard || !guard->m_nav.isPresentationCurrent(stamp) || Selection::path(guard->m_selection) != path)
        return;
    if(destination.isEmpty())
        return;
    if(m_nav.displayedImage(path) != img || m_model->cachedImage(path) != img ||
       m_model->documents().editPending(path)) {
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
    auto img = m_nav.displayedImage(Selection::path(m_selection));
    if(img)
        m_dialogs->showResizeDialog(img->isScaledResult() ? img->originalSize() : img->size());
}

void EditController::applyEdit(DocumentOperations::EditTransform transform) {
    if(m_model->listing().isEmpty())
        return;
    switch(m_nav.interactionState()) {
    case NavigationController::InteractionState::Slideshow: m_nav.refuseEdit(); return;
    case NavigationController::InteractionState::FolderView: return;
    case NavigationController::InteractionState::Document: break;
    }
    const QString path = m_state.currentFilePath;
    if(path.isEmpty())
        return;
    const QPointer<EditController> guard(this);
    const auto stamp = m_nav.presentationStamp();
    const auto stillCurrent = [guard, stamp] {
        return guard && guard->m_nav.isPresentationCurrent(stamp);
    };
    const bool accepted = m_model->documents().editImage(path, std::move(transform), m_nav.displayedImage(path));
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
    applyEdit(ImageLib::flippedH);
}

void EditController::flipV() {
    applyEdit(ImageLib::flippedV);
}

void EditController::rotateByDegrees(int degrees) {
    applyEdit([degrees](const auto &pixels) {
        return ImageLib::rotated(pixels, degrees);
    });
}

void EditController::resize(QSize size) {
    applyEdit([size](const auto &pixels) {
        return ImageLib::scaled(pixels, size, QI_FILTER_HIGH_QUALITY);
    });
}

void EditController::crop(QRect rect) {
    if(const auto frame = m_nav.displayedImage(m_state.currentFilePath); frame && frame->isScaledResult()) {
        // The overlay selects preview pixels. Map both exclusive edges so
        // adjacent selections meet and the last pixel reaches the far edge.
        const auto preview = frame->size();
        const auto full = frame->originalSize();
        const auto toFull = [preview, full](QPoint edge) {
            return QPoint(qRound(double(edge.x()) * full.width() / preview.width()),
                          qRound(double(edge.y()) * full.height() / preview.height()));
        };
        const QPoint one(1, 1);
        rect = QRect(toFull(rect.topLeft()), toFull(rect.bottomRight() + one) - one);
    }
    applyEdit([rect](const auto &pixels) {
        return ImageLib::cropped(pixels, rect);
    });
}

void EditController::finishSave(const QPointer<EditController> &self, NavigationController::PresentationStamp stamp,
                                QString selection, const QString &filePath, const QString &newPath,
                                DocumentOperations::SaveResult result) {
    const auto stillCurrent = [&] {
        return self && self->m_nav.isPresentationCurrent(stamp) && Selection::path(self->m_selection) == selection;
    };
    if(!stillCurrent())
        return;
    if(result == DocumentOperations::SaveResult::SourceChanged) {
        self->m_overlays->showError(self->m_model->documents().hasEdit(filePath)
                                        ? tr("The original changed. Keep your edit by saving to a new PNG file.")
                                        : tr("The original changed. The file was not overwritten."));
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
        selection = Selection::path(self->m_selection);
    }
    self->m_overlays->showMessageSuccess(tr("File saved"));
    if(!stillCurrent())
        return;
    self->m_host->updateInfoString();
}

void EditController::saveFile(const QString &filePath, const QString &newPath) {
    if(m_crop && m_crop->isActive())
        return;
    auto stamp = m_nav.presentationStamp();
    QString selection = Selection::path(m_selection);
    m_model->documents().saveFile(
        filePath, newPath,
        [self = QPointer<EditController>(this), stamp, selection, filePath, newPath](auto result) mutable {
            if(self)
                self->finishSave(self, stamp, selection, filePath, newPath, result);
        },
        m_nav.displayedImage(filePath));
}
void EditController::saveCurrentFile() {
    const auto path = Selection::path(m_selection);
    if(!path.isEmpty())
        saveFile(path, path);
}

void EditController::saveCurrentFileAs(const QString &destPath) {
    if(m_model->listing().isEmpty())
        return;
    const QString path = Selection::path(m_selection);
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
    const QString path = Selection::path(m_selection);
    m_model->documents().afterEdits(path, guardCommand(path, [this, path] {
                                        const QPointer<EditController> guard(this);
                                        const auto stamp = m_nav.presentationStamp();
                                        m_model->documents().discardEdit(path);
                                        if(guard && guard->m_nav.isPresentationCurrent(stamp))
                                            m_overlays->hideSaveOverlay();
                                    }));
}
