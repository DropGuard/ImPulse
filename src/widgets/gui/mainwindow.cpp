#include "appstate.h"
#include "gui/panels/infobar/infobarproxy.h"
#include "gui/overlays/fullscreeninfooverlayproxy.h"
#include "gui/titles.h"
#include <utility>
#include "mainwindow.h"
#include "components/animationsession.h"
#include "gui/windowshell.h"
#include "gui/overlayhost.h"
#include "gui/dialoghost.h"
#include "gui/crop/cropcontroller.h"
#include "gui/dialogs/filereplacedialog.h"
#include <QDialogButtonBox>
#include <QPlainTextEdit>
#include <QVBoxLayout>
#include <QCloseEvent>
#include <QLabel>
#include <QProgressDialog>
#include <QPushButton>

import impulse.titles;
import impulse.diagnostics;
import impulse.input;

namespace {
// QProgressDialog normally hides and resets as soon as Cancel is pressed.
// A file operation must remain visible while the current item finishes.
class FileOperationProgressDialog : public QProgressDialog {
  public:
    explicit FileOperationProgressDialog(QWidget *parent) : QProgressDialog(parent) {
        disconnect(this, &QProgressDialog::canceled, this, nullptr);
        auto *button = new QPushButton(tr("Cancel"), this);
        setCancelButton(button);
        // QProgressDialog's default connection immediately calls cancel(),
        // which hides the dialog. Translate the same gesture into its
        // notification instead so it remains visible until the operation ends.
        disconnect(button, nullptr, this, nullptr);
        connect(button, &QPushButton::clicked, this, [this] {
            emit canceled();
        });
        m_cancelButton = button;
        setWindowModality(Qt::NonModal);
        setAutoClose(false);
        setAutoReset(false);
        setMinimumDuration(0);
    }

    QPushButton *cancelButton() const {
        return m_cancelButton;
    }

  protected:
    void closeEvent(QCloseEvent *event) override {
        event->ignore();
        emit canceled();
    }

    void reject() override {
        emit canceled();
    }

  private:
    QPushButton *m_cancelButton = nullptr;
};
} // namespace

// Keep this aggregate without default initializers so -Wmissing-field-initializers
// catches omissions in createUi(). The constructor checks for explicit nulls.
struct MW::Ui {
    ViewerWidget *viewer;
    InfoBarProxy *infoBarWindowed;
    DocumentWidget *doc;
    DialogHost *dialog;
    FolderView *folderView;
    CentralWidget *central;
    std::unique_ptr<FullscreenInfoOverlayProxy> infoBarFullscreen;
    SidePanel *sidePanel;
};

MW::MW(State *state, QWidget *parent) : FloatingWidgetContainer(parent), m_appState(state) {
    setAttribute(Qt::WA_TranslucentBackground, true);
    m_layout.setContentsMargins(0, 0, 0, 0);
    m_layout.setSpacing(0);

    setMinimumSize(10, 10);

    // do not steal focus when clicked
    // this is just a container. accept key events only
    // via passthrough from child widgets
    setFocusPolicy(Qt::NoFocus);

    this->setLayout(&m_layout);

    setWindowTitle(QGuiApplication::applicationDisplayName() + " " + QCoreApplication::applicationVersion());

    this->setMouseTracking(true);
    this->setAcceptDrops(true);
    this->setAccessibleName("mainwindow");
    m_windowShell = new WindowShell(this);
    adoptUi(createUi());
    // The viewer has already applied the configured fit mode at construction.
    const auto syncInspectMode = [this] {
        actionManager->setInspectMode(m_viewerWidget->inspecting());
        // A zoom step can pass through free zoom and snap back to fit-window.
        // Only advertise the mode that survives the gesture.
        QMetaObject::invokeMethod(m_viewerWidget, &ViewerWidget::updateInspectHint, Qt::QueuedConnection);
    };
    m_fitModeObserver = m_viewerWidget->observeFitMode(syncInspectMode);
    syncInspectMode();
    m_overlayHost = new OverlayHost(this, m_viewerWidget, m_docWidget);
    m_cropController = new CropController(this, state, m_viewerWidget, m_sidePanel, m_docWidget);

    connect(settings, &Settings::settingsChanged, this, &MW::readSettings);
    connect(m_windowShell, &WindowShell::fullscreenStateChanged, this, &MW::adaptToWindowState);

    readSettings();
    m_windowShell->restoreWindowGeometry();

    // the projection drives the views: any rewrite of the snapshot
    // re-derives title/info bars/overlay names (issue #505 semantics live
    // in onLoadFailed), and the folder view re-derives its directory the
    // same way. addNotifier, never onValueChanged: the latter returns
    // a temporary QPropertyChangeHandler whose functor lives inside the
    // handler object — moving it into a bare QPropertyObserver member leaves
    // the trampoline reading adjacent member bytes as the lambda, i.e. calling
    // refreshInfoViews with a tagged null as `this` (titleFollowsTheProjection
    // SIGSEGV, 18420f70 follow-up). Notifiers own their functor; they die with
    // this window, before the State they watch does. The wiring is the one
    // non-const touch of State — it goes through the constructor parameter,
    // because appState itself is stored const.
    m_infoObserver = state->currentInfo.addNotifier([this] {
        refreshInfoViews();
    });
    m_slideshowObserver = state->slideshow.addNotifier([this] {
        // the player request left for the Core seam (view_->setLoopPlayback);
        // this binding keeps only the window's own projection
        refreshInfoViews();
    });
    m_shuffleObserver = state->shuffle.addNotifier([this] {
        refreshInfoViews();
    });
    m_directoryObserver = state->directoryPath.addNotifier([this] {
        m_folderView->setDirectoryPath(m_appState->directoryPath.value());
        refreshInfoViews();
    });
    // the mode dance: the view switch and its surface cleanup, run by the
    // window on the state's change. The slideshow loop relay rides its own
    // binding above.
    m_viewModeObserver = state->viewMode.addNotifier([this, state = m_appState] {
        const bool folder = state->viewMode.value() == MODE_FOLDERVIEW;
        // the keymap's document scope follows the same state the view does:
        // one truth, two consumers
        actionManager->setDocumentActive(!folder);
        folder ? enableFolderView() : enableDocumentView();
    });
    // The seam census, the same shape Core's constructor carries and for the
    // same reason: this constructor is a forty-line hand-written dependency
    // sequence, and nothing but the census checks that every step produced
    // what the next one assumes. It exists because one did not — DialogHost
    // was created after the connect that handed it out, which bound a null
    // receiver and left the folder view's home and root buttons inert for the
    // life of the feature (01e704f3's era; named from a startup warning nobody
    // read). qFatal, not Q_ASSERT: the Release build this tree ships must also
    // fail loudly.
    //
    // This catches the "forgot to create it" half only. Sequencing and
    // wiring-the-wrong-object are still the author's judgment — see the
    // create/wire split this constructor is a step toward.
    if(!m_windowShell || !m_viewerWidget || !m_infoBarWindowed || !m_docWidget || !m_dialogHost || !m_folderView ||
       !m_centralWidget || !m_infoBarFullscreen || !m_sidePanel || !m_overlayHost || !m_cropController)
        qFatal("MW construction left a child null — the census checks windowShell, viewerWidget, "
               "infoBarWindowed, docWidget, dialogHost, folderView, centralWidget, infoBarFullscreen, "
               "sidePanel, overlayHost and cropController");
}

/*                                                             |--[ImageViewer]
 *                        |--[DocumentWidget]--[ViewerWidget]--|
 * [MW]--[CentralWidget]--|                                    |--[VideoPlayer]
 *                        |--[FolderView]
 *
 *  (not counting floating widgets)
 *  ViewerWidget exists for input handling reasons (correct overlay hover handling)
 */
MW::~MW() {
    // Drop the controller callback before the QObject tree destroys the dialog.
    dismissFileReplacement();
    hideFileOperationProgress();
}

MW::Ui MW::createUi() {
    // Everything this window owns, in the one order the dependencies allow:
    // the creation order used to be interleaved with the wiring across forty
    // lines of the constructor, and that is where DialogHost came to be created
    // after the connect that handed it out.
    //
    // What the return value buys is correctness under this tree's contract,
    // not a hard error: an omitted field is -Wmissing-field-initializers (in
    // -Wextra, and the build holds zero warnings), and a dependency written in
    // the wrong order names a local that does not exist yet, which IS a hard
    // error. Passing an explicit nullptr to one of them still compiles, and
    // that is what the constructor's runtime census remains for.
    auto *uiViewer = new ViewerWidget(this);
    auto *uiInfoBarWindowed = new InfoBarProxy(this);
    auto *uiDoc = new DocumentWidget(uiViewer, uiInfoBarWindowed);
    auto *uiDialog = new DialogHost(this, uiDoc);
    auto *uiFolderView = new FolderView(this);
    auto *uiCentral = new CentralWidget(uiDoc, uiFolderView, this);
    auto uiInfoBarFullscreen = std::make_unique<FullscreenInfoOverlayProxy>(uiViewer);
    auto *uiSidePanel = new SidePanel(this);

    // the wires that only need what this function built. The ones that
    // involve `this` as a signal's receiver and `uiDialog`/`uiViewer` as senders
    // live here too — they are part of the same graph.
    connect(uiFolderView, &FolderView::sortingSelected, this, &MW::sortingSelected);
    connect(uiFolderView, &FolderView::directorySelected, uiDialog, &DialogHost::opened);
    connect(uiFolderView, &FolderView::copyUrlsRequested, this, &MW::copyUrlsRequested);
    connect(uiFolderView, &FolderView::moveUrlsRequested, this, &MW::moveUrlsRequested);
    connect(uiFolderView, &FolderView::showFoldersChanged, this, &MW::showFoldersChanged);
    connect(uiViewer, &ViewerWidget::scalingRequested, this, &MW::scalingRequested);
    connect(uiViewer, &ViewerWidget::draggedOut, this, qOverload<>(&MW::draggedOut));
    connect(uiViewer, &ViewerWidget::playbackFinished, this, &MW::playbackFinished);
    connect(this, &MW::setLoopPlayback, uiViewer, &ViewerWidget::setLoopPlayback);
    // the heavy panels ride the window's own first show; queued, so the setup
    // runs after the show and layout pass have completed
    connect(this, &MW::shownOnce, this, &MW::setupFullUi, Qt::QueuedConnection);
    // every field named at one site, in dependency order
    return Ui{uiViewer,   uiInfoBarWindowed, uiDoc, uiDialog, uiFolderView, uiCentral, std::move(uiInfoBarFullscreen),
              uiSidePanel};
}

void MW::adoptUi(Ui ui) {
    // the single place the members are filled. The parent tree owns every
    // widget; these observe (see the rule comment in the header).
    m_viewerWidget = ui.viewer;
    m_infoBarWindowed = ui.infoBarWindowed;
    m_docWidget = ui.doc;
    m_dialogHost = ui.dialog;
    m_folderView = ui.folderView;
    m_centralWidget = ui.central;
    m_infoBarFullscreen = std::move(ui.infoBarFullscreen);
    m_sidePanel = ui.sidePanel;

    m_layout.addWidget(m_centralWidget);
    m_layout.addWidget(m_sidePanel);
    // the document view's keys are its own, not the global table's: they ride
    // QShortcuts parented here, active exactly while this subtree is visible
    // and focused (CentralWidget shows page 0 and focuses the focusProxy, so
    // "visible" and "focusable" are the same condition).
    actionManager->attachDocumentSurface(m_docWidget);
    // the notifier below only fires on CHANGE; the initial mode is a state
    // too, and the resolver needs to agree with it from the first keystroke
    actionManager->setDocumentActive(m_appState->viewMode.value() != MODE_FOLDERVIEW);
}

// The heavy-UI trigger: fired exactly once, from the first show. The flag
// keeps it at one fire even though setupFullUi is idempotent by its guards.
void MW::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    if(!m_shownOnceFired) {
        m_shownOnceFired = true;
        emit shownOnce();
    }
}

void MW::setupFullUi() {
    m_cropController->setupCropPanel();
    m_docWidget->allowPanelInit();
    m_docWidget->setupMainPanel();
    m_infoBarWindowed->init();
    m_infoBarFullscreen->init();
}

void MW::enableFolderView() {
    m_cropController->hideCropPanel();
    m_overlayHost->hideTransientOverlays();
    m_docWidget->hideFloatingPanel();
    m_centralWidget->showFolderView();
    refreshInfoViews();
}

void MW::enableDocumentView() {
    m_centralWidget->showDocumentView();
    refreshInfoViews();
}

ViewMode MW::currentViewMode() {
    return m_centralWidget->currentViewMode();
}

void MW::fitWindow() {
    if(m_viewerWidget->interactionEnabled()) {
        viewer()->fitWindow();
    } else {
        m_overlayHost->showMessage("Zoom temporary disabled");
    }
}

void MW::fitWidth() {
    if(m_viewerWidget->interactionEnabled()) {
        viewer()->fitWidth();
    } else {
        m_overlayHost->showMessage("Zoom temporary disabled");
    }
}

void MW::fitOriginal() {
    if(m_viewerWidget->interactionEnabled()) {
        viewer()->fitOriginal();
    } else {
        m_overlayHost->showMessage("Zoom temporary disabled");
    }
}

// Shift+Space: cycle Window -> Width -> Original -> Window
void MW::cycleFitMode() {
    if(m_viewerWidget->fitMode() == FIT_WINDOW)
        m_viewerWidget->setFitMode(FIT_WIDTH);
    else if(m_viewerWidget->fitMode() == FIT_WIDTH)
        m_viewerWidget->setFitMode(FIT_ORIGINAL);
    else
        m_viewerWidget->setFitMode(FIT_WINDOW);
}

void MW::closeImage() {
    m_viewerWidget->closeImage();
}

// todo: fix flicker somehow
// ideally it should change img & resize in one go
void MW::showImage(std::shared_ptr<const QImage> image) {
    if(settings->autoResizeWindow())
        m_windowShell->preShowResize(image->size());
    const auto conversion = Diagnostics::nowUs();
    // The worker has already prepared premultiplied display pixels. Avoid Qt's
    // full-image opacity scan and RGB32 conversion on the UI thread.
    auto pixmap = std::make_unique<QPixmap>(QPixmap::fromImage(*image, Qt::NoOpaqueDetection));
    Diagnostics::record(Diagnostics::Metric::PixmapConversion, conversion);
    const auto update = Diagnostics::nowUs();
    m_viewerWidget->showImage(std::move(pixmap));
    Diagnostics::record(Diagnostics::Metric::ViewerUpdate, update);
    m_cropController->updateCropPanelData();
}

void MW::showAnimation(const std::shared_ptr<AnimationSession> &animation) {
    if(!animation || !animation->source() || !animation->source()->firstFrame)
        return;
    if(settings->autoResizeWindow())
        m_windowShell->preShowResize(animation->source()->firstFrame->size());
    m_viewerWidget->showAnimation(animation);
    m_cropController->updateCropPanelData();
}

void MW::showVideo(const QString &file) {
    if(settings->autoResizeWindow())
        m_windowShell->preShowResize(QSize()); // tmp. find a way to get this though mpv BEFORE playback
    m_viewerWidget->showVideo(file);
}

// viewer command one-liners: ActionManager's connects land here and each
// re-fires the same-named (or renamed) ViewerWidget signal directly.
void MW::showContextMenu() {
    m_viewerWidget->showContextMenu();
}

void MW::onSortingChanged(SortingMode mode) {
    m_folderView->onSortingChanged(mode);
    if(m_centralWidget->currentViewMode() == ViewMode::MODE_DOCUMENT) {
        switch(mode) {
        case SortingMode::SORT_NAME: m_overlayHost->showMessage("Sorting: By Name"); break;
        case SortingMode::SORT_NAME_DESC: m_overlayHost->showMessage("Sorting: By Name (desc.)"); break;
        case SortingMode::SORT_TIME: m_overlayHost->showMessage("Sorting: By Time"); break;
        case SortingMode::SORT_TIME_DESC: m_overlayHost->showMessage("Sorting: By Time (desc.)"); break;
        case SortingMode::SORT_SIZE: m_overlayHost->showMessage("Sorting: By File Size"); break;
        case SortingMode::SORT_SIZE_DESC: m_overlayHost->showMessage("Sorting: By File Size (desc.)"); break;
        }
    }
}

void MW::toggleLockZoom() {
    viewer()->toggleLockZoom();
    if(m_viewerWidget->lockZoomEnabled())
        m_overlayHost->showMessage(tr("Zoom locked"));
    else
        m_overlayHost->showMessage(tr("Zoom unlocked"));
    refreshInfoViews();
}

void MW::toggleLockView() {
    viewer()->toggleLockView();
    if(m_viewerWidget->lockViewEnabled())
        m_overlayHost->showMessage(tr("Zoom and position locked"));
    else
        m_overlayHost->showMessage(tr("Zoom and position unlocked"));
    refreshInfoViews();
}

void MW::toggleFullscreenInfoBar() {
    if(!this->isFullScreen())
        return;
    m_showInfoBarFullscreen = !m_showInfoBarFullscreen;
    if(m_showInfoBarFullscreen)
        m_infoBarFullscreen->showWhenReady();
    else
        m_infoBarFullscreen->hide();
}
// ICoreView adaptations of the QWidget bits the interface covers
void MW::repaintView() {
    repaint();
}

void MW::setUpdatesEnabled(bool enabled) {
    QWidget::setUpdatesEnabled(enabled);
}

void MW::showWindowDefault() {
    shell()->showDefault();
}

void MW::toggleScalingFilter() {
    ScalingFilter configuredFilter = settings->scalingFilter();
    if(m_viewerWidget->scalingFilter() == configuredFilter) {
        setFilterNearest();
    } else {
        setFilter(configuredFilter);
    }
}

void MW::setFilterNearest() {
    m_overlayHost->showMessage("Filter: nearest", 600);
    viewer()->setFilterNearest();
}

void MW::setFilterBilinear() {
    m_overlayHost->showMessage("Filter: bilinear", 600);
    viewer()->setFilterBilinear();
}

void MW::setFilter(ScalingFilter filter) {
    QString filterName;
    switch(filter) {
    case QI_FILTER_NEAREST: filterName = "nearest"; break;
    case ScalingFilter::QI_FILTER_BILINEAR: filterName = "bilinear"; break;
    case QI_FILTER_BILINEAR_SHARPEN: filterName = "smooth + sharpen"; break;
    case QI_FILTER_HIGH_QUALITY: filterName = "high quality"; break;
    case QI_FILTER_HIGH_QUALITY_SHARPEN: filterName = "high quality + sharpen"; break;
    default: filterName = "configured " + QString::number(static_cast<int>(filter)); break;
    }
    m_overlayHost->showMessage("Filter " + filterName, 600);
    viewer()->setScalingFilter(filter);
}

void MW::onScalingFinished(std::unique_ptr<const QImage> scaled) {
    // the paint-device conversion happens here, on the GUI thread
    m_viewerWidget->onScalingFinished(std::make_unique<QPixmap>(QPixmap::fromImage(*scaled)));
}

//#############################################################
//######################### EVENTS ############################
//#############################################################

void MW::mouseMoveEvent(QMouseEvent *event) {
    event->ignore();
}

void MW::wheelEvent(QWheelEvent *event) {
    event->accept();
    actionManager->processEvent(event);
}

void MW::mousePressEvent(QMouseEvent *event) {
    event->accept();
    if(event->button() == Qt::RightButton)
        m_ignoreRightRelease = false;
    actionManager->processEvent(event);
}

void MW::mouseReleaseEvent(QMouseEvent *event) {
    event->accept();
    if(event->button() == Qt::RightButton && m_ignoreRightRelease) {
        m_ignoreRightRelease = false;
        return;
    }
    actionManager->processEvent(event);
}

void MW::mouseDoubleClickEvent(QMouseEvent *event) {
    event->accept();
    // The first click has already been delivered. Only repeat the press if
    // this button has no double-click binding of its own.
    const auto action = actionManager->actionForToken(ShortcutBuilder::fromEvent(event));
    if(!action.isEmpty()) {
        m_ignoreRightRelease = event->button() == Qt::RightButton;
        actionManager->invokeAction(action);
        return;
    }
    QMouseEvent press(QEvent::MouseButtonPress, event->position(), event->globalPosition(), event->button(),
                      event->buttons(), event->modifiers());
    actionManager->processEvent(&press);
}

void MW::closeEvent(QCloseEvent *event) {
    QPointer<MW> guard(this);
    event->accept();
    emit closeRequested(event);
    if(!guard || !event->isAccepted())
        return;
    // Abort pending conflicts only when the application is actually closing.
    if(m_fileReplacementReplyActive)
        finishFileReplacement(m_fileReplacementDialog, {false, false, true});
    if(!guard)
        return;
    m_windowShell->saveWindowGeometry();
    m_windowShell->saveCurrentDisplay();
    m_overlayHost->saveCopySettings();
}

void MW::dragEnterEvent(QDragEnterEvent *event) {
    dragMoveEvent(event);
}

void MW::dragMoveEvent(QDragMoveEvent *event) {
    // An edit can begin after the drag has already entered the window.
    if(actionManager->action("open")->isEnabled() && event->mimeData()->hasUrls())
        event->acceptProposedAction();
    else
        event->ignore();
}

void MW::dropEvent(QDropEvent *event) {
    if(!actionManager->action("open")->isEnabled()) {
        event->ignore();
        return;
    }
    emit droppedIn(event->mimeData(), event->source());
}

void MW::resizeEvent(QResizeEvent *event) {
    FloatingWidgetContainer::resizeEvent(event);
}

DialogResult MW::fileReplaceDialog(const QString &src, const QString &dst, FileReplaceMode mode, bool multiple) {
    return m_dialogHost->fileReplaceDialog(src, dst, mode, multiple);
}

void MW::requestFileReplacement(const QString &source, const QString &target, FileReplaceMode mode, bool multiple,
                                std::function<void(DialogResult)> reply) {
    QPointer<MW> window(this);
    const quint64 generation = ++m_fileReplacementGeneration;
    dismissFileReplacement();
    // Hiding an old question can synchronously reenter or destroy its owner.
    if(!window || generation != m_fileReplacementGeneration)
        return;

    auto *dialog = new FileReplaceDialog(this);
    dialog->setObjectName(QStringLiteral("fileReplacementDialog"));
    dialog->setWindowModality(Qt::NonModal);
    dialog->setSource(source);
    dialog->setDestination(target);
    dialog->setMode(mode);
    dialog->setMulti(multiple);
    dialog->setAllowRename(true);
    m_fileReplacementDialog = dialog;
    m_fileReplacementReply = std::move(reply);
    m_fileReplacementReplyActive = true;
    connect(dialog, &QDialog::finished, this, [this, dialog] {
        finishFileReplacement(dialog, dialog->getResult());
    });
    connect(dialog, &QObject::destroyed, this, [this, generation] {
        if(generation != m_fileReplacementGeneration || !m_fileReplacementReplyActive)
            return;
        m_fileReplacementDialog.clear();
        m_fileReplacementReplyActive = false;
        auto callback = std::move(m_fileReplacementReply);
        m_fileReplacementReply = {};
        if(callback)
            callback({false, false, true});
    });
    // open() imposes window modality; show() also avoids nested event pumping.
    dialog->show();
}

void MW::finishFileReplacement(FileReplaceDialog *dialog, DialogResult result) {
    if(m_fileReplacementDialog != dialog || !m_fileReplacementReplyActive)
        return;
    m_fileReplacementDialog.clear();
    m_fileReplacementReplyActive = false;
    auto reply = std::move(m_fileReplacementReply);
    m_fileReplacementReply = {};
    dialog->deleteLater();
    // Delivery is last: the recipient may synchronously delete this window.
    if(reply)
        reply(std::move(result));
}

void MW::dismissFileReplacement() {
    QPointer<FileReplaceDialog> dialog = m_fileReplacementDialog;
    m_fileReplacementDialog.clear();
    m_fileReplacementReplyActive = false;
    m_fileReplacementReply = {};
    if(dialog) {
        disconnect(dialog, nullptr, this, nullptr);
        // Discard the callback before reject() can synchronously emit finished.
        dialog->reject();
        if(dialog)
            dialog->deleteLater();
    }
}

void MW::showFileOperationReport(const QString &summary, const QStringList &details) {
    auto *dialog = new QDialog(this);
    dialog->setObjectName(QStringLiteral("fileOperationReport"));
    dialog->setWindowTitle(tr("File operation report"));
    dialog->setWindowModality(Qt::NonModal);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    auto *layout = new QVBoxLayout(dialog);
    auto *text = new QPlainTextEdit(dialog);
    text->setReadOnly(true);
    QString report = summary;
    if(!details.isEmpty())
        report += QStringLiteral("\n\n") + details.join(QLatin1Char('\n'));
    text->setPlainText(report);
    layout->addWidget(text);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog->resize(680, 360);
    dialog->show();
}

// the view is a projection: everything shown is re-derived here from the
// state Core owns and this window's own modes — nothing is stored
void MW::refreshInfoViews() {
    const CurrentInfo &info = m_appState->currentInfo.value();
    QString states = titleStateSuffix(info.slideshow, info.shuffle, m_viewerWidget->lockZoomEnabled(),
                                      m_viewerWidget->lockViewEnabled());

    m_overlayHost->setRenameOverlayName(info.fileName);

    QString windowTitle = assembleWindowTitle(m_centralWidget->currentViewMode() == MODE_FOLDERVIEW, info,
                                              m_viewerWidget->lockZoomEnabled(), m_viewerWidget->lockViewEnabled(),
                                              settings->windowTitleExtendedInfo(), !settings->infoBarWindowed(),
                                              qApp->applicationName(), tr("Folder view"));

    if(m_centralWidget->currentViewMode() == MODE_FOLDERVIEW || info.fileName.isEmpty()) {
        m_infoBarFullscreen->setInfo("", tr("No file opened."), "");
        m_infoBarWindowed->setInfo("", tr("No file opened."), "");
    } else {
        const auto [pos, res, size] = titleSegments(info);
        m_infoBarFullscreen->setInfo(pos, info.fileName + (info.edited ? "  *" : ""), res + "  " + size);
        m_infoBarWindowed->setInfo(pos, info.fileName + (info.edited ? "  *" : ""), res + "  " + size + states);
    }
    setWindowTitle(windowTitle);
}

ViewerWidget *MW::viewer() {
    return m_viewerWidget;
}

CropController *MW::crop() {
    return m_cropController;
}

DialogHost *MW::dialogs() {
    return m_dialogHost;
}

OverlayHost *MW::overlays() {
    return m_overlayHost;
}

WindowShell *MW::shell() {
    return m_windowShell;
}

FolderView *MW::getFolderView() {
    return m_folderView;
}

ThumbnailStrip *MW::getThumbnailPanel() {
    return m_docWidget->thumbPanel();
}

// todo: this is crap

bool MW::showConfirmation(const QString &title, const QString &msg) {
    return m_dialogHost->showConfirmation(title, msg);
}

void MW::showFileOperationProgress(const QString &operation, const QString &path, int completed, int total,
                                   bool cancelling, std::function<void()> cancel) {
    if(!m_fileOperationProgress) {
        auto *dialog = new FileOperationProgressDialog(this);
        dialog->setObjectName(QStringLiteral("fileOperationProgress"));
        auto *label = new QLabel(dialog);
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        dialog->setLabel(label);
        dialog->setMinimumWidth(360);
        m_fileOperationProgress = dialog;
        m_fileOperationCancelButton = dialog->cancelButton();
        // The parent owns the dialog; this guarded observer also makes the
        // connection harmless if the window disappears during cancellation.
        connect(dialog, &QProgressDialog::canceled, this, [window = QPointer<MW>(this)] {
            if(window)
                window->cancelFileOperation();
        });
    }
    if(!m_fileOperationActive) {
        m_fileOperationProgress->reset();
        m_fileOperationCancelling = false;
        m_fileOperationActive = true;
    }
    m_fileOperationPath = path;
    m_fileOperationCompleted = qMax(0, completed);
    m_fileOperationTotal = qMax(0, total);
    // A progress delivery already queued before Cancel must not re-enable it.
    m_fileOperationCancelling = m_fileOperationCancelling || cancelling;
    m_cancelFileOperation = m_fileOperationCancelling ? std::function<void()>{} : std::move(cancel);
    m_fileOperationProgress->setWindowTitle(operation);
    refreshFileOperationProgress();
    m_fileOperationProgress->show();
}

void MW::refreshFileOperationProgress() {
    if(!m_fileOperationProgress || !m_fileOperationActive)
        return;
    QString status = m_fileOperationTotal == 0
                         ? tr("Scanning…")
                         : tr("%1 / %2 items").arg(m_fileOperationCompleted).arg(m_fileOperationTotal);
    if(m_fileOperationCancelling)
        status.prepend(tr("Finishing current item…") + QLatin1Char('\n'));
    if(!m_fileOperationPath.isEmpty())
        status.append(QLatin1Char('\n') + m_fileOperationPath);
    m_fileOperationProgress->setLabelText(status);
    m_fileOperationProgress->setRange(0, m_fileOperationTotal);
    // QProgressDialog only pumps events for a modal dialog. This one is
    // explicitly NonModal, including during its indeterminate scan.
    m_fileOperationProgress->setValue(qMin(m_fileOperationCompleted, m_fileOperationTotal));
    if(m_fileOperationCancelButton)
        m_fileOperationCancelButton->setEnabled(!m_fileOperationCancelling);
}

void MW::cancelFileOperation() {
    if(!m_fileOperationActive || m_fileOperationCancelling)
        return;
    m_fileOperationCancelling = true;
    auto cancel = std::move(m_cancelFileOperation);
    m_cancelFileOperation = {};
    refreshFileOperationProgress();
    // The callback may synchronously hide this dialog, start another operation,
    // or destroy the window. Do not access any members after invoking it.
    if(cancel)
        cancel();
}

void MW::hideFileOperationProgress() {
    m_fileOperationActive = false;
    m_fileOperationCancelling = false;
    m_cancelFileOperation = {};
    if(m_fileOperationProgress) {
        m_fileOperationProgress->reset();
        m_fileOperationProgress->hide();
    }
}

void MW::readSettings() {
    m_showInfoBarFullscreen = settings->infoBarFullscreen();
    m_showInfoBarWindowed = settings->infoBarWindowed();
    adaptToWindowState();
}

// changes ui elements according to fullscreen state
void MW::adaptToWindowState() {
    m_docWidget->hideFloatingPanel();
    if(isFullScreen()) { //-------------------------------------- fullscreen ---
        m_windowShell->applyFullscreenBackground();
        m_infoBarWindowed->hide();

        if(m_showInfoBarFullscreen)
            m_infoBarFullscreen->showWhenReady();
        else
            m_infoBarFullscreen->hide();

        m_overlayHost->updateControlsOverlay();
    } else { //------------------------------------------------------ window ---
        m_windowShell->applyWindowedBackground();
        m_infoBarFullscreen->hide();

        if(m_showInfoBarWindowed)
            m_infoBarWindowed->show();
        else
            m_infoBarWindowed->hide();

        m_overlayHost->hideControlsOverlay();
    }
    m_folderView->onFullscreenModeChanged(isFullScreen());
    m_docWidget->onFullscreenModeChanged(isFullScreen());
    m_viewerWidget->onFullscreenModeChanged(isFullScreen());
}

void MW::paintEvent(QPaintEvent *event) {
    QPainter p(this);
    p.fillRect(rect(), Qt::black);
    FloatingWidgetContainer::paintEvent(event);
}

void MW::leaveEvent(QEvent *event) {
    QWidget::leaveEvent(event);
    m_docWidget->hideFloatingPanel(true);
}

// block native tab-switching so we can use it in shortcuts
//bool MW::focusNextPrevChild(bool) {
//    return false;
//}
