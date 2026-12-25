/*
 * This is sort-of a main controller of application.
 * It creates and initializes all components, then sets up gui and actions.
 * Most of communication between components go through here.
 *
 */

#include "core.h"
#include "components/animationsession.h"
#include "utils/stuff.h"
#include "utils/diagnostics.h"
#include <utility>

#include "utils/folderend.h"

#include "gui/windowshell.h"
#include "gui/overlayhost.h"
#include "gui/dialoghost.h"
#include "gui/crop/cropcontroller.h"

#include <QThread>
#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QScopeGuard>
#include <QDrag>
#include <QTemporaryFile>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>

#ifdef _WIN32
#include <tchar.h>
#endif

// the shared pool's size: decode, scale and thumbnails all run here, so the
// pool follows the hardware. Never below 2, so a stuck mpv frame grab cannot
// starve decoding.
static int workerPoolThreadCount() {
    return qMax(2, QThread::idealThreadCount());
}

Core::Core() : Core(Deps{}) {
}

Core::Core(const Deps &deps)
    : QObject(),
      // A borrowed pool is used as-is; otherwise Core owns one sized the way the
      // app always sized it. The unique_ptr is declared before the reference so
      // the member it points at outlives the reference's users.
      m_ownedPool(deps.pool ? nullptr : std::make_unique<WorkerPool>(workerPoolThreadCount())),
      m_pool(deps.pool ? *deps.pool : *m_ownedPool),
      m_ownedBridge(deps.bridge ? nullptr : std::make_unique<EngineBridge>(nullptr, EngineBridge::Metadata::OnDemand)),
      m_bridge(deps.bridge ? *deps.bridge : *m_ownedBridge), m_thumbnailer(m_pool),
      m_thumbPanelPresenter(m_thumbnailer), m_folderViewPresenter(m_thumbnailer) {
    loadTranslation();
    if(deps.headless) {
        // no window tree at all: the three seams are the whole surface. Their
        // completeness is guarded by the seam census at the end of this
        // constructor — deliberately not by an assert, which compiles out in
        // the Release build.
        m_ui = deps.ui;
        m_overlays = deps.overlays;
        m_view = deps.view;
        if(deps.directoryView)
            m_folderViewPresenter.setView(deps.directoryView);
        m_ownedDialogs = std::make_unique<DialogHost>(nullptr, nullptr);
        m_dialogs = m_ownedDialogs.get();
        m_crop = deps.crop; // optional: only crop-flow tests provide one
    } else {
        initGui();
        // the main window owns the dialogs and the interaction interface, so it
        // is the production provider of both; tests replace these pointers with
        // scripted fakes
        m_ui = m_mw;
        m_view = deps.view ? deps.view : m_mw;
        m_overlays = deps.overlays ? deps.overlays : m_mw->overlays();
        m_dialogs = m_mw->dialogs();
        m_crop = deps.crop ? deps.crop : m_mw->crop();
    }
    m_showPrint = deps.showPrint;
    m_applyWallpaper = deps.applyWallpaper;
    // the navigation object: both branches have set the seams it drives, so
    // it is constructed here, once — the listing arrives later, via attachModel
    m_ownedComponents->navigation = std::make_unique<NavigationController>(
        &m_state, this, m_view, m_overlays, m_thumbPanelPresenter, m_folderViewPresenter,
        deps.scheduler ? *deps.scheduler : QtScheduler::instance(), this);
    m_nav = m_ownedComponents->navigation.get();
    m_ownedComponents->fileOps = std::make_unique<FileOpsController>(m_state, m_selection, this, m_view, m_dialogs,
                                                                     m_ui, m_overlays, m_pool, this);
    m_fileOps = m_ownedComponents->fileOps.get();
    m_ownedComponents->transfer =
        std::make_unique<TransferController>(m_selection, *m_nav, *m_fileOps, m_dialogs, m_overlays, this);
    m_transfer = m_ownedComponents->transfer.get();
    m_ownedComponents->editing = std::make_unique<EditController>(m_state, m_selection, *m_nav, this, m_dialogs,
                                                                  m_overlays, m_crop, m_mw != nullptr, this);
    m_editing = m_ownedComponents->editing.get();
    // the seam census — deliberately NOT Q_ASSERT, which compiles out of the
    // Release build this tree ships. A seam wired in one construction branch
    // only (nav_, in its day) must stay loud in every build shape, and the
    // message must say which seam set to inspect. Crop and print display are
    // documented optional seams; every seam named below is mandatory.
    if(!m_ui || !m_view || !m_overlays || !m_dialogs || !m_nav || !m_fileOps || !m_transfer || !m_editing)
        qFatal("Core construction left a seam null (the census checks ui_, view_, overlays_, dialogs_, nav_, "
               "fileOps_, transfer_, editing_) — "
               "every seam must be wired in both construction branches");
    // the slideshow loop is a pure function of the state: slides advance by
    // timer, normal viewing loops. The relay rides the state binding and goes
    // through the view seam — the window's notifier keeps only the info
    // projection, this one owns the player request, so a headless Core
    // reaches the seam exactly the way production does.
    m_slideshowRelay = m_state.slideshow.addNotifier([this] {
        m_view->setLoopPlayback(!m_state.slideshow.value());
    });
    initComponents();
    connectComponents();
    initActions();
    readSettings();
    connect(settings, &Settings::settingsChanged, this, &Core::readSettings);

    QVersionNumber lastVersion = settings->lastVersion();
    if(settings->firstRun())
        onFirstRun();
    // 'different', not 'greater': the version line restarted at 0.1.0 when the
    // fork took its own name, so an upgrade from the inherited qimgv numbers
    // (0.9.x, 1.0.x) compares as a DOWNGRADE — and 'greater' would never fire
    // again. The adjustment machinery is keyed on lastVer and idempotent per
    // step, which is what makes any direction safe to run it in.
    else if(appVersion != lastVersion)
        onUpdate();
}

Core::~Core() {
    m_closing = true;
    ++m_printToken;
    m_printBusy = false;
    m_transfer->stopClipboard();
    // Retire the ownership graph as a unit while all borrowed Core members
    // are alive. OwnedComponents' member lifetimes order its internal edges.
    m_ownedComponents.reset();
    m_editing = nullptr;
    m_transfer = nullptr;
    m_nav = nullptr;
    m_fileOps = nullptr;
    m_mw = nullptr;
    // the translator lives on the application's translator list, so it has to
    // come off that list before it is freed — and it had no parent and no
    // destructor, so until now nothing ever freed it
    if(m_translator) {
        qApp->removeTranslator(m_translator);
        delete m_translator;
        m_translator = nullptr;
    }
}

void Core::readSettings() {
    // What this method re-reads is five navigation settings; the only one that
    // reaches an executor is folderViewMode, whose setShowDirs() repopulates
    // the view and makes it request thumbnails again. So the wait is scoped to
    // the Thumbnailer: Loader and Scaler jobs carry their own policy inside
    // them (LoadPolicy, ScalerRequest — the rule R4 exists to enforce), so none
    // of these five settings could change what an in-flight decode or scale
    // produces, and waiting for them was pure UI-thread cost.
    //
    // waitForOwner() blocks until the owner has nothing RUNNING and nothing
    // QUEUED, so on a deep thumbnail queue this waits the whole queue out. That
    // is conservative, not wrong: the repopulate below opens with
    // Thumbnailer::clearTasks(), which would drain the queue anyway, and this
    // path runs only when the user saves the settings dialog — never on a hot
    // loop — so the occasional wait is not a stutter anyone sees. The point the
    // wait buys is the one that matters: no thumbnail callback can land on the
    // view while it is being repopulated under a different index order.
    m_pool.waitForOwner(PoolOwner::Thumbnailer);
    m_nav->applySlideshowSettings(settings->slideshowInterval(), settings->loopSlideshow());
    m_nav->setFolderEndAction(settings->folderEndAction());
    bool showDirs = (settings->folderViewMode() == FV_EXT_FOLDERS);
    if(m_folderViewPresenter.showDirs() != showDirs)
        m_folderViewPresenter.setShowDirs(showDirs);
    if(m_state.shuffle)
        m_nav->syncRandomizer();
}

// The keymap's document scope follows the view mode. Navigation writes the
// state and the window renders it; the keymap is a third consumer, and this is
// where the coordinator hands it the same fact — headless Cores included,
// which is why it cannot live in MW's notifier.
void Core::onViewModeChanged(ViewMode mode) {
    actionManager->setDocumentActive(mode != MODE_FOLDERVIEW);
}

void Core::finishStartup() {
    if(!firstFramePending())
        showGui();
}

void Core::showGui() {
    if(!m_mw)
        return; // headless Core has nothing to show
    const auto elapsed = startupMs();
    const auto revealed = Diagnostics::nowUs();
    if(revealed)
        Diagnostics::record(Diagnostics::Metric::Startup, revealed - elapsed * 1000, 0, revealed);
    qInfo() << "[startup] gui revealed at" << elapsed << "ms";
    const auto showStart = Diagnostics::nowUs();
    m_view->showWindowDefault();
    Diagnostics::record(Diagnostics::Metric::WindowShow, showStart);
    // the heavy-UI trigger is the window's own first show (shownOnce, wired
    // in the MW constructor) — the processEvents + 50 ms guess this used to
    // run is gone, along with the TODO that called it unreliable
}

// create MainWindow and all widgets
void Core::initGui() {
    m_ownedComponents->window = std::make_unique<MW>(&m_state);
    m_mw = m_ownedComponents->window.get();
    m_mw->hide();
}

void Core::attachModel(DirectoryModel *_model) {
    m_model.reset(_model);
    m_thumbPanelPresenter.setModel(m_model);
    m_folderViewPresenter.setModel(m_model);
    bool showDirs = (settings->folderViewMode() == FV_EXT_FOLDERS);
    m_folderViewPresenter.setShowDirs(showDirs);
    m_nav->attachModel(_model);
    m_selection.attachModel(_model);
    m_fileOps->attachModel(_model);
    m_transfer->attachModel(_model);
    m_editing->attachModel(_model);
}

void Core::initComponents() {
    attachModel(new DirectoryModel(m_pool, m_bridge));
}

void Core::connectComponents() {

    connect(&m_folderViewPresenter, &DirectoryPresenter::draggedOut, m_transfer,
            qOverload<const QList<QString> &>(&TransferController::onDraggedOut));

    connect(&m_folderViewPresenter, &DirectoryPresenter::droppedInto, m_fileOps, &FileOpsController::interactiveMove);

    connect(scriptManager, &ScriptManager::error, this, [this](const QString &message) {
        m_overlays->showError(message);
    });
    connectOverlayRequests();

    connect(m_model->scaler.get(), &Scaler::scalingFinished, this, &Core::onScalingFinished);
    connect(&m_model->documents(), &DocumentOperations::draftWriteFailed, this, [this] {
        m_overlays->showError(tr("Could not update the draft on disk."));
    });
    connect(&m_model->documents(), &DocumentOperations::undoLimitReached, this, [this](const QString &path) {
        if(path != m_state.currentFilePath)
            return;
        const QPointer<Core> guard(this);
        const auto stamp = m_nav->presentationStamp();
        m_overlays->showMessage(tr("No earlier edits are available. Save or discard the remaining changes."));
        if(guard && m_nav->isPresentationCurrent(stamp) && m_model->documents().hasEdit(path))
            m_overlays->showSaveOverlay();
    });
    connect(&m_model->documents(), &DocumentOperations::draftDetached, this, [this] {
        m_overlays->showMessage(tr("The original is no longer available. Your edit was kept as a draft."));
    });

    if(m_mw)
        connectWindowComponents();
}

void Core::setOverlayHost(IOverlayHost *host) {
    if(!host)
        qFatal("Core::setOverlayHost requires a live host");
    if(m_overlays == host)
        return;
    for(const auto &connection : std::as_const(m_overlayConnections))
        disconnect(connection);
    m_overlayConnections.clear();
    m_overlays = host;
    m_nav->setOverlayHost(host);
    m_fileOps->setOverlayHost(host);
    m_transfer->setOverlayHost(host);
    m_editing->setOverlayHost(host);
    connectOverlayRequests();
}

void Core::connectOverlayRequests() {
    // Only the current document's applied draft can answer the prompt.
    const auto answer = [this](auto command) {
        return [this, command] {
            const QString &path = m_state.currentFilePath.value();
            const auto &docs = m_model->documents();
            if(m_state.viewMode.value() == MODE_DOCUMENT && docs.hasEdit(path) && !docs.editPending(path) &&
               !(m_crop && m_crop->isActive()))
                (m_editing->*command)();
        };
    };
    m_overlayConnections = {
        connect(m_overlays, &IOverlayHost::copyRequested, m_fileOps, &FileOpsController::copyCurrentFile),
        connect(m_overlays, &IOverlayHost::moveRequested, m_fileOps, &FileOpsController::moveCurrentFile),
        connect(m_overlays, &IOverlayHost::saveAsClicked, this, answer(&EditController::requestSavePath)),
        connect(m_overlays, &IOverlayHost::saveRequested, this, answer(&EditController::saveCurrentFile)),
        connect(m_overlays, &IOverlayHost::renameRequested, m_fileOps, &FileOpsController::renameCurrentSelection),
        connect(m_overlays, &IOverlayHost::discardEditsRequested, this, answer(&EditController::discardEdits)),
    };
}

// The window-connected bindings and relays: view binding, dialog host signals, and the
// window->Core legs. Headless Core skips the whole method — a windowless
// process has no drops, no drags, no folder-view clicks, no keys.
void Core::connectWindowComponents() {
    connect(m_mw, &MW::droppedIn, m_transfer, &TransferController::onDropIn);
    connect(m_mw, &MW::copyUrlsRequested, m_fileOps, &FileOpsController::interactiveCopy);
    connect(m_mw, &MW::moveUrlsRequested, m_fileOps, &FileOpsController::interactiveMove);
    connect(m_mw, &MW::sortingSelected, m_nav, &NavigationController::sortBy);
    connect(m_mw, &MW::showFoldersChanged, m_nav, &NavigationController::setFoldersDisplay);
    connect(m_mw, &MW::draggedOut, m_transfer, qOverload<>(&TransferController::onDraggedOut));
    connect(m_mw, &MW::playbackFinished, m_nav, &NavigationController::onPlaybackFinished);
    connect(m_mw, &MW::scalingRequested, this, &Core::scalingRequest);
    m_thumbPanelPresenter.setView(m_mw->getThumbnailPanel());
    m_folderViewPresenter.setView(m_mw->getFolderView());
    connect(m_mw->dialogs(), &DialogHost::opened, m_nav, &NavigationController::loadPath);
    connect(m_mw->crop(), &CropController::cropRequested, m_editing, &EditController::crop);
    connect(m_mw->dialogs(), &DialogHost::resizeRequested, m_editing, &EditController::resize);
}

void Core::initActions() {
    actionManager->setDocumentEditGuard(this, [this] {
        return m_nav->interactionState() == NavigationController::InteractionState::Document;
    });
    connect(actionManager, &ActionManager::documentEditRefused, m_nav, [this] {
        if(m_nav->interactionState() == NavigationController::InteractionState::Slideshow)
            m_nav->refuseEdit();
    });
    actionManager->connectAction("nextImage", m_nav, &NavigationController::nextImage);
    actionManager->connectAction("prevImage", m_nav, &NavigationController::prevImage);
    actionManager->connectAction("resize", m_editing, &EditController::showResizeDialog);
    actionManager->connectAction("flipH", m_editing, &EditController::flipH);
    actionManager->connectAction("flipV", m_editing, &EditController::flipV);
    actionManager->connectAction("rotateLeft", m_editing, &EditController::rotateLeft);
    actionManager->connectAction("rotateRight", m_editing, &EditController::rotateRight);
    actionManager->connectAction("crop", m_editing, &EditController::toggleCropPanel);
    actionManager->connectAction("setWallpaper", this, &Core::setWallpaper);
    actionManager->connectAction("open", m_fileOps, &FileOpsController::showOpenDialog);
    actionManager->connectAction("exit", this, &Core::close);
    actionManager->connectAction("removeFile", m_fileOps, &FileOpsController::removePermanent);
    actionManager->connectAction("moveToTrash", m_fileOps, &FileOpsController::moveToTrash);
    actionManager->connectAction("copyFile", this, [this] {
        m_overlays->triggerCopyOverlay();
    });
    actionManager->connectAction("quickCopy", m_fileOps, &FileOpsController::quickCopyToFixedDirectory);
    actionManager->connectAction("moveFile", this, [this] {
        m_overlays->triggerMoveOverlay();
    });
    actionManager->connectAction("jumpToFirst", m_nav, &NavigationController::jumpToFirst);
    actionManager->connectAction("jumpToLast", m_nav, &NavigationController::jumpToLast);
    // script actions are dynamic — no registered QAction exists for an
    // "s:<name>" binding, so the runScript carrier signal stays a plain
    // connect (R12's documented exception)
    connect(actionManager, &ActionManager::runScript, this, &Core::runScript);
    actionManager->connectAction("folderView", m_nav, &NavigationController::enableFolderView);
    actionManager->connectAction("documentView", m_nav, &NavigationController::enableDocumentView);
    actionManager->connectAction("toggleFolderView", m_nav, &NavigationController::toggleFolderView);
    actionManager->connectAction("reloadImage", m_fileOps, qOverload<>(&FileOpsController::reloadImage));
    actionManager->connectAction("copyFileClipboard", m_transfer, &TransferController::copyFileClipboard);
    actionManager->connectAction("copyPathClipboard", m_transfer, &TransferController::copyPathClipboard);
    actionManager->connectAction("renameFile", m_fileOps, &FileOpsController::showRenameDialog);
    actionManager->connectAction("sortByName", m_nav, &NavigationController::sortByName);
    actionManager->connectAction("sortByTime", m_nav, &NavigationController::sortByTime);
    actionManager->connectAction("sortBySize", m_nav, &NavigationController::sortBySize);
    actionManager->connectAction("toggleImageInfo", this, [this] {
        m_overlays->toggleImageInfoOverlay();
    });
    actionManager->connectAction("toggleShuffle", m_nav, &NavigationController::toggleShuffle);
    actionManager->connectAction("showInDirectory", m_fileOps, &FileOpsController::showInDirectory);
    actionManager->connectAction("toggleSlideshow", m_nav, &NavigationController::toggleSlideshow);
    actionManager->connectAction("goUp", m_nav, &NavigationController::loadParentDir);
    actionManager->connectAction("undoEdit", m_editing, &EditController::undoEdit);
    actionManager->connectAction("nextDirectory", m_nav, &NavigationController::nextDirectory);
    actionManager->connectAction("prevDirectory", m_nav, qOverload<>(&NavigationController::prevDirectory));
    actionManager->connectAction("print", this, &Core::print);
    actionManager->connectAction("toggleFullscreenInfoBar", this, &Core::toggleFullscreenInfoBar);
    actionManager->connectAction("pasteFile", m_transfer, &TransferController::openFromClipboard);
    // the folder grid's scope actions, landed on the proxy the same way the
    // viewer commands land on ViewerWidget
    if(m_mw)
        connectWindowActions();
}

// The window-connected actions, kept as one block: headless Core has no keys and skips the whole
// method — its tests call the slots directly. The connectAction calls stay
// in core.cpp because R12 reads this file's text for the connected list.
void Core::connectWindowActions() {
    // the projection's registration surface: a QAction's shortcuts are inert
    // until added to a widget (dispatch_probe_tests), so the whole registry
    // goes live on the main window here
    actionManager->attachWindowSurface(m_mw);
    actionManager->connectAction("fitWindow", m_mw->viewer(), &ViewerWidget::fitWindow);
    actionManager->connectAction("fitWidth", m_mw->viewer(), &ViewerWidget::fitWidth);
    actionManager->connectAction("fitNormal", m_mw->viewer(), &ViewerWidget::fitOriginal);
    actionManager->connectAction("nextFitMode", m_mw, &MW::cycleFitMode);
    actionManager->connectAction("toggleFitMode", m_mw, &MW::switchFitMode);
    actionManager->connectAction("toggleFullscreen", m_mw->shell(), &WindowShell::triggerFullScreen);
    actionManager->connectAction("lockZoom", m_mw->viewer(), &ViewerWidget::toggleLockZoom);
    actionManager->connectAction("lockView", m_mw->viewer(), &ViewerWidget::toggleLockView);
    actionManager->connectAction("zoomIn", m_mw->viewer(), &ViewerWidget::zoomIn);
    actionManager->connectAction("zoomOut", m_mw->viewer(), &ViewerWidget::zoomOut);
    actionManager->connectAction("zoomInCursor", m_mw->viewer(), &ViewerWidget::zoomInCursor);
    actionManager->connectAction("zoomOutCursor", m_mw->viewer(), &ViewerWidget::zoomOutCursor);
    actionManager->connectAction("scrollUp", m_mw->viewer(), &ViewerWidget::scrollUp);
    actionManager->connectAction("scrollDown", m_mw->viewer(), &ViewerWidget::scrollDown);
    actionManager->connectAction("scrollLeft", m_mw->viewer(), &ViewerWidget::scrollLeft);
    actionManager->connectAction("scrollRight", m_mw->viewer(), &ViewerWidget::scrollRight);
    actionManager->connectAction("openSettings", m_mw->dialogs(), &DialogHost::showSettings);
    actionManager->connectAction("closeFullScreenOrExit", m_mw->shell(), &WindowShell::closeFullScreenOrExit);
    actionManager->connectAction("pauseVideo", m_mw->viewer(), &ViewerWidget::pauseResumePlayback);
    actionManager->connectAction("seekVideoForward", m_mw->viewer(), &ViewerWidget::seekForward);
    actionManager->connectAction("seekVideoBackward", m_mw->viewer(), &ViewerWidget::seekBackward);
    actionManager->connectAction("frameStep", m_mw->viewer(), &ViewerWidget::frameStep);
    actionManager->connectAction("frameStepBack", m_mw->viewer(), &ViewerWidget::frameStepBack);
    actionManager->connectAction("contextMenu", m_mw, &MW::showContextMenu);
    actionManager->connectAction("toggleTransparencyGrid", m_mw->viewer(), &ViewerWidget::toggleTransparencyGrid);
    actionManager->connectAction("toggleScalingFilter", m_mw, &MW::toggleScalingFilter);
    actionManager->connectAction("toggleMute", m_mw->viewer(), &ViewerWidget::toggleMute);
    actionManager->connectAction("volumeUp", m_mw->viewer(), &ViewerWidget::volumeUp);
    actionManager->connectAction("volumeDown", m_mw->viewer(), &ViewerWidget::volumeDown);
    actionManager->connectAction("gridSelectNext", m_mw->getFolderView(), &FolderView::gridSelectNext);
    actionManager->connectAction("gridSelectPrev", m_mw->getFolderView(), &FolderView::gridSelectPrev);
    actionManager->connectAction("gridSelectAbove", m_mw->getFolderView(), &FolderView::gridSelectAbove);
    actionManager->connectAction("gridSelectBelow", m_mw->getFolderView(), &FolderView::gridSelectBelow);
    actionManager->connectAction("gridPageUp", m_mw->getFolderView(), &FolderView::gridPageUp);
    actionManager->connectAction("gridPageDown", m_mw->getFolderView(), &FolderView::gridPageDown);
    actionManager->connectAction("gridSelectFirst", m_mw->getFolderView(), &FolderView::gridSelectFirst);
    actionManager->connectAction("gridSelectLast", m_mw->getFolderView(), &FolderView::gridSelectLast);
    actionManager->connectAction("gridSelectAll", m_mw->getFolderView(), &FolderView::gridSelectAll);
    actionManager->connectAction("gridOpen", m_mw->getFolderView(), &FolderView::activateCurrent);
    // the folder view's Ctrl+V. Landed on the transfer controller, not the
    // grid: the destination is the model's directory and the work is
    // interactiveCopy, both of which the grid surface has no business owning.
    actionManager->connectAction("pasteFilesHere", m_transfer, &TransferController::pasteFilesToCurrentDirectory);
}

void Core::loadTranslation() {
    if(!m_translator)
        m_translator = new QTranslator;
    QString trPathFallback = QCoreApplication::applicationDirPath() + "/translations";
#ifdef TRANSLATIONS_PATH
    QString trPath = QString(TRANSLATIONS_PATH);
#else
    QString trPath = trPathFallback;
#endif
    QString localeName = settings->language();
    if(localeName == "system")
        localeName = QLocale::system().name();
    if(localeName.isEmpty() || localeName == "en_US") {
        QApplication::removeTranslator(m_translator);
        return;
    }
    QString trFile = trPath + "/" + localeName;
    QString trFileFallback = trPathFallback + "/" + localeName;
    if(!m_translator->load(trFile)) {
        qDebug() << "Could not load translation file: " << trFile;
        if(!m_translator->load(trFileFallback)) {
            qDebug() << "Could not load translation file: " << trFileFallback;
            return;
        }
    }
    QApplication::installTranslator(m_translator);
}

void Core::onUpdate() {

    qDebug() << "Updated: " << settings->lastVersion().toString() << ">" << appVersion.toString();
    m_overlays->showMessage(tr("Updated: ") + settings->lastVersion().toString() + " > " + appVersion.toString(), 4000);
    settings->setLastVersion(appVersion);
}

void Core::onFirstRun() {
    //mw->showSomeSortOfWelcomeScreen();
    m_overlays->showMessage(tr("Welcome to ") + qApp->applicationName() + tr(" version ") + appVersion.toString() + "!",
                            4000);
    settings->setFirstRun(false);
    settings->setLastVersion(appVersion);
}

void Core::close() {
    // Invalidate before entering any window close handlers (and before the
    // headless return): queued pixel deliveries must not print or copy later.
    m_closing = true;
    ++m_printToken;
    m_printBusy = false;
    m_transfer->stopClipboard();
    if(!m_mw)
        return; // headless: nothing to close
    m_mw->close();
}
// -----------------------------------------------------------------------------------

// -----------------------------------------------------------------------------------

void Core::toggleFullscreenInfoBar() {
    m_view->toggleFullscreenInfoBar();
}

// ---------------------------------------------------------------- image operations

// ---------------------------------------------------------------- image operations ^

//------------------------

void Core::runScript(const QString &scriptName) {
    if(m_model->listing().isEmpty())
        return;
    // a script needs the path, never the pixels: %file% is the only tag
    scriptManager->runScript(scriptName, m_selection.selectedPath());
}

// Linux implementation is KDE Plasma only (plasma-apply-wallpaperimage /
// qdbus) — deliberate fork scope, see the context menu entry.
// Pure dispatch: session -> program + arguments. An empty program means the
// session is unsupported. Arguments pass verbatim — QProcess takes them
// without a shell, so filenames with spaces or quotes survive intact.
QPair<QString, QStringList> Core::wallpaperCommand(const QString &session, const QString &path) {
    if(session.contains("plasma"))
        return {"plasma-apply-wallpaperimage", {path}};
    if(session.contains("gnome"))
        return {"gsettings", {"set", "org.gnome.desktop.background", "picture-uri", path}};
    return {};
}

void Core::setWallpaper() {
    if(m_model->listing().isEmpty() || m_selection.selectedPath().isEmpty())
        return;
    // the type comes from what the model holds, never a decode: a file that
    // does not decode is held by nothing, which is "not a static image" —
    // getImage() here decoded a broken file on the UI thread and dereferenced
    // the null it got back.
    auto img = m_model->cachedImage(m_selection.selectedPath());
    if(!img || img->type() != DocumentType::STATIC) {
        m_overlays->showMessage("Set wallpaper: file not supported");
        return;
    }
    if(m_applyWallpaper) {
        m_applyWallpaper(m_selection.selectedPath());
        return;
    }
#ifdef _WIN32
    // set fit mode (registry)
    LONG status;
    HKEY hKey;
    status = RegOpenKeyEx(HKEY_CURRENT_USER, TEXT("Control Panel\\Desktop"), 0, KEY_WRITE, &hKey);
    if((status == ERROR_SUCCESS) && (hKey != NULL)) {
        LPCTSTR value = TEXT("WallpaperStyle");
        LPCTSTR data = TEXT("10");
        status = RegSetValueEx(hKey, value, 0, REG_SZ, reinterpret_cast<const BYTE *>(data), _tcslen(data) + 1);
        RegCloseKey(hKey);
    }
    // set wallpaper path
    const std::wstring wall = m_selection.selectedPath().toStdWString();
    SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, const_cast<LPWSTR>(wall.c_str()),
                          SPIF_UPDATEINIFILE | SPIF_SENDWININICHANGE);
#else
    // detached: waiting for the command froze the UI thread for up to two
    // seconds on a value nobody reads
    const QString session = qgetenv("DESKTOP_SESSION").toLower();
    auto [program, args] = wallpaperCommand(session, m_selection.selectedPath());
    if(program.isEmpty()) {
        m_overlays->showMessage("Action is not supported in your desktop session (\"" + session + "\")", 3000);
        return;
    }
    QProcess::startDetached(program, args);
#endif
}

void Core::print() {
    if(m_closing || m_printBusy || (!m_mw && !m_showPrint) || !m_model || m_model->listing().isEmpty())
        return;
    const QString path = m_selection.selectedPath();
    if(path.isEmpty())
        return;
    // Both identities belong to the command, not the selection when a worker
    // answers. Navigation remains free while the original image is prepared.
    const QString pdfPath = QDir(m_model->listing().directoryPath()).filePath(QFileInfo(path).baseName() + ".pdf");
    const quint64 token = ++m_printToken;
    auto onPixels = [this, token, pdfPath](DocumentOperations::PixelResult result) {
        if(m_closing || token != m_printToken)
            return;
        // Keep busy through the display call, including a synchronous reentry
        // or nested modal event loop. A display seam may even destroy Core.
        const auto finish = qScopeGuard([self = QPointer<Core>(this), token] {
            if(self && self->m_printToken == token)
                self->m_printBusy = false;
        });
        if(result.state == FullPixelsJob::State::Cancelled)
            return;
        if(result.state == FullPixelsJob::State::Failed) {
            m_overlays->showError(tr("Could not open image"));
            return;
        }
        if(result.type != DocumentType::STATIC) {
            m_overlays->showError(tr("Can only print static images"));
            return;
        }
        if(!result.pixels || result.pixels->isNull()) {
            m_overlays->showError(tr("Could not open image"));
            return;
        }
        // Copy the callable before invoking it: the callback can tear down its
        // owning Core without destroying the std::function currently running.
        const auto showPrint = m_showPrint;
        if(showPrint) {
            showPrint(std::move(result.pixels), pdfPath);
        } else {
            // The parent owns early teardown; normal close deletes the dialog.
            // A stack dialog would be deleted twice if Core died inside exec.
            auto *dialog = new PrintDialog(m_mw);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setImage(std::move(result.pixels));
            dialog->setOutputPath(pdfPath);
            dialog->exec();
        }
    };
    m_printBusy = m_model->documents().requestFullPixels(path, this, std::move(onPixels));
}

void Core::scalingRequest(QSize size, ScalingFilter filter) {
    // visibility is the emitter's own timing now (requestScaling suppresses
    // while hidden and re-requests on show); what remains here is the state check
    if(m_state.hasActiveImage) {
        // what is on screen is held; nothing held means nothing to scale yet,
        // and the frame's arrival re-requests
        std::shared_ptr<Image> forScale = m_model->cachedImage(m_state.currentFilePath);
        if(forScale) {
            m_model->scaler->requestScaled(
                ScalerRequest(forScale, size, m_state.currentFilePath, filter, settings->smoothUpscaling()));
        }
    }
}

void Core::onScalingFinished(std::shared_ptr<const QImage> scaled, const ScalerRequest &req) {
    // Staleness is owned layer by layer, and each predicate here names its
    // own: existence — nothing is handed to a closed viewer; identity — a
    // result for any path but the one on screen is void (a switch cancels
    // the flight). The rest is deliberately NOT re-checked here: the scaler
    // serializes (one flight, newest-wins buffer), so ordering is never the
    // problem; zoom supersession belongs to the viewer, whose setScaledPixmap
    // drops any frame whose size no longer matches live zoom state — the only
    // guard able to compare against it. The old TODO asked for "a better fix";
    // the better fix turned out to already exist one layer down.
    //
    // The viewer takes a unique_ptr, so hand it one from a value instead of
    // passing a naked QPixmap* and hoping somebody deletes it.
    if(m_state.hasActiveImage && req.path == m_state.currentFilePath) {
        m_view->onScalingFinished(std::make_unique<const QImage>(*scaled));
    }
}

// reset state; clear cache; etc

QString Core::currentFilePath() const {
    return m_state.currentFilePath;
}

bool Core::firstFramePending() const {
    return m_state.delayModel;
}

bool Core::isSettled() const {
    // every async kind this gates is tracked through its queued UI delivery:
    // the pool retires load work only when its result lands on this thread,
    // and the edit/save and pixel legs count their own deliveries, including
    // a pixel callback's modal loop. framePending covers the one window those
    // cannot see — between a cache frame's display and the decode navigation
    // submitted behind it. The duplicate-print guard is separate and is not
    // used to gate navigation.
    return m_model && m_model->listing().isSettled() && !m_model->loaderBusy() && !m_nav->framePending() &&
           !m_nav->navigationPending() && !m_model->documents().editBusy() && !m_model->documents().pixelsBusy() &&
           !m_model->documents().exportBusy() && !m_fileOps->fileOperationBusy();
}

void Core::guiSetImage(std::shared_ptr<Image> img) {
    const auto publication = ++m_guiPublication;
    const QPointer<Core> guard(this);
    const auto stamp = m_nav->presentationStamp();
    const auto stillCurrent = [guard, stamp, publication] {
        return guard && guard->m_guiPublication == publication && guard->m_nav->isPresentationCurrent(stamp);
    };
    m_state.hasActiveImage = true;
    if(!stillCurrent())
        return;
    if(!img) {
        m_nav->onViewResult(nullptr);
        m_overlays->showMessage(tr("Error: could not load image."));
        return;
    }
    DocumentType type = img->type();
    bool delivered = type == ANIMATED || type == VIDEO;
    if(type == STATIC) {
        const auto started = Diagnostics::nowUs();
        // the display form, prepared on the worker: getImage()'s own format
        // may cost QPixmap::fromImage a full conversion pass on this thread
        auto *still = dynamic_cast<ImageStatic *>(img.get());
        auto pixels = still ? still->displayImage() : img->getImage();
        delivered = pixels && !pixels->isNull();
        m_view->showImage(std::move(pixels));
        Diagnostics::record(Diagnostics::Metric::StaticPresentation, started, img->decodeJobId);
    } else if(type == ANIMATED) {
        auto animated = dynamic_cast<ImageAnimated *>(img.get());
        m_view->showAnimation(std::make_shared<AnimationSession>(m_pool, animated->animationSource()));
    } else if(type == VIDEO) {
        auto video = dynamic_cast<Video *>(img.get());
        // workaround for mpv. If we play video while mainwindow is hidden we get black screen.
        // affects only initial startup (e.g. we open webm from file manager)
        showGui();
        if(!stillCurrent())
            return;
        m_view->showVideo(video->filePath());
    }
    if(!stillCurrent())
        return;
    m_nav->onViewResult(delivered ? img.get() : nullptr);
    img->isEdited() ? m_overlays->showSaveOverlay() : m_overlays->hideSaveOverlay();
    if(!stillCurrent())
        return;
    m_overlays->setExifInfo(img->getExifTags());
}

void Core::updateInfoString() {
    CurrentInfo ci;
    ci.index = m_model->listing().indexOfFile(m_state.currentFilePath);
    ci.fileCount = m_model->listing().fileCount();
    ci.fileName = m_model->listing().fileNameAt(ci.index);
    ci.filePath = m_model->listing().filePathAt(ci.index);
    ci.directoryPath = m_model->listing().directoryPath();
    ci.directoryName = ci.directoryPath.split("/").last();
    if(auto img = m_model->cachedImage(m_state.currentFilePath)) {
        ci.imageSize = img->originalSize();
        ci.fileSize = img->fileSize();
        ci.edited = img->isEdited();
    }
    ci.slideshow = m_state.slideshow;
    ci.shuffle = m_state.shuffle;
    // the assignment is the notification: MW re-derives its views from the
    // projection on change (issue #505 semantics live in onLoadFailed)
    m_state.currentInfo = ci;
}
