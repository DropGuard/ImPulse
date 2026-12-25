#include "gui/crop/cropcontroller.h"

// the complete State, for the view-mode gate
#include "appstate.h"

#include "gui/crop/croppanel.h"
#include "gui/crop/cropoverlay.h"
#include "gui/panels/sidepanel/sidepanel.h"
#include "gui/viewers/viewerwidget.h"

CropController::CropController(MW *windowArg, const State *stateArg, ViewerWidget *viewerArg, SidePanel *sidePanelArg,
                               DocumentWidget *docWidgetArg)
    : QObject(windowArg), m_window(windowArg), m_state(stateArg), m_viewer(viewerArg), m_sidePanel(sidePanelArg),
      m_docWidget(docWidgetArg) {
}

void CropController::setupCropPanel() {
    if(m_cropPanel)
        return;
    m_cropOverlay = new CropOverlay(m_viewer);
    m_cropPanel = new CropPanel(m_cropOverlay, m_window);
    connect(m_cropPanel, &CropPanel::cancel, this, &CropController::hideCropPanel);
    connect(m_cropPanel, &CropPanel::crop, this, &CropController::hideCropPanel);
    connect(m_cropPanel, &CropPanel::crop, this, &CropController::cropRequested);
}

void CropController::showCropPanel() {
    if(m_state->viewMode.value() == MODE_FOLDERVIEW)
        return;

    // the crop wiring is live from initActions, but the panel is built in
    // setupFullUi — which Core schedules 50ms after showGui. An early trigger
    // used to dereference the null pair (cropPanelSurvivesAnEarlyTrigger).
    if(!m_cropPanel)
        setupCropPanel();

    if(!isActive()) {
        m_active = true;
        emit activeChanged(true);
        m_docWidget->hideFloatingPanel();
        m_sidePanel->setWidget(m_cropPanel);
        m_sidePanel->show();
        m_cropOverlay->show();
        // The overlay is inside the document shortcut scope. The side
        // panel's editors take focus only on explicit input.
        m_cropOverlay->setFocus();

        // the user's zoom is the frame they picked — it stays. updateCropPanelData
        // pushes the viewer's geometry (scale, draw rect, real size) into the
        // overlay, and while cropping the zoom/scroll relays are physically
        // disconnected (setInteractionEnabled), so the pushed geometry cannot
        // go stale. The old fit window here was a reset disguised as a guard.
        m_viewer->setCanvasInputPolicy(CanvasInputPolicy::Framing);
        // feed the panel current image info
        updateCropPanelData();
    }
}

bool CropController::isActive() const {
    return m_active;
}

void CropController::toggle() {
    if(!isActive())
        showCropPanel();
    else
        hideCropPanel();
}

void CropController::hideCropPanel() {
    if(!isActive())
        return;
    const auto *focus = m_window->focusWidget();
    const bool restoreViewer = focus == m_cropOverlay || m_cropPanel->isAncestorOf(focus);
    // Hiding a focused editor can immediately transfer focus to the viewer.
    // Restore the draft prompt before that transfer.
    m_active = false;
    emit activeChanged(false);
    m_sidePanel->hide();
    m_cropOverlay->hide();
    m_viewer->setCanvasInputPolicy(CanvasInputPolicy::All);
    if(restoreViewer)
        m_viewer->setFocus();
}

void CropController::updateCropPanelData() {
    if(isActive()) {
        // the overlay pulls its geometry from the viewer itself; the panel's
        // size readout is a label, so it still gets pushed
        m_cropPanel->setImageRealSize(m_viewer->sourceSize());
        m_cropOverlay->onImageChanged();
    }
}
