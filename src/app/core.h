#pragma once

#include <QObject>

#include <functional>
#include <memory>
#include <QDebug>
#include <QMutex>
#include <QClipboard>
#include <QMimeData>
#include <QFileSystemModel>
#include <QDesktopServices>
#include <QTranslator>
#include <QProperty>
#include <QLocale>
#include "appversion.h"
#include "settings.h"
#include "appstate.h"
#include "components/workerpool/workerpool.h"
#include "gui/iuserinteractions.h"
#include "gui/icoreview.h"
#include "gui/icropsurface.h"
#include "navigationcontroller.h"
#include "fileopscontroller.h"
#include "selectionquery.h"
#include "transfercontroller.h"
#include "editcontroller.h"
#include "gui/dialoghost.h"
#include "gui/ioverlayhost.h"
#include "components/directorymodel.h"
#include "components/directorymanager/enginebridge.h"
#include "components/thumbnailer/thumbnailer.h"
#include "components/directorypresenter.h"
#include "components/scriptmanager/scriptmanager.h"
#include "gui/mainwindow.h"
#include "utils/randomizer.h"
#include "gui/dialogs/printdialog.h"

#ifdef __GLIBC__
#include <malloc.h>
#endif

class Core : public QObject, public INavigationHost {
    Q_OBJECT
  public:
    // What Core is built from. Every field defaults to the production choice, so
    // `Core()` still assembles a full app; a test names the ones it wants to
    // control and leaves the rest.
    //
    // This exists because the constructor used to hard-code the whole graph --
    // the engine bridge was a process-wide singleton reached for in the member
    // init list, the pool size came from the global settings, and the dialog
    // provider was whatever MainWindow happened to be. A test that wanted any
    // one of those had to build all of them, which is why the Core suites were
    // thousands of lines: every test paid for an application.
    struct Deps {
        // null -> a pool sized from the settings, as production does
        WorkerPool *pool = nullptr;
        // null -> an engine owned by Core. A supplied bridge is borrowed and
        // must outlive Core and any retained model, watch state included.
        EngineBridge *bridge = nullptr;
        // null -> the one MainWindow builds. Supplying one detaches Core from
        // the widget tree for every path that only talks to the overlays.
        IOverlayHost *overlays = nullptr;
        // headless construction: no window tree at all. Requires ui, overlays
        // and view to be supplied — the three seams are the whole surface.
        bool headless = false;
        // null -> the window in production. Required when headless.
        IUserInteractions *ui = nullptr;
        // null -> the window itself (production). The display sink, the mode
        // legs, and the visibility query.
        ICoreView *view = nullptr;
        // optional: only tests exercising crop flows need to provide one —
        // toggleCropPanel guards on it, everything else never touches it
        ICropSurface *crop = nullptr;
        // Optional borrowed selection view for headless folder-selection
        // clients; it must outlive Core and has no widget event connections.
        IDirectoryView *directoryView = nullptr;
        // optional display sink: headless tests record immutable full pixels;
        // production opens the window-parented PrintDialog when this is empty
        std::function<void(std::shared_ptr<const QImage>, const QString &)> showPrint;
        // empty -> the platform desktop operation. Wallpaper tests must supply
        // a recording sink: offscreen rendering and DESKTOP_SESSION do not
        // isolate Windows registry writes or SystemParametersInfoW.
        std::function<void(const QString &)> applyWallpaper;
        // null -> the event loop's timers (QtScheduler). Tests that pin a
        // time-based decision supply a scheduler they fire by hand, instead
        // of sleeping on the wall clock and measuring the gap.
        Scheduler *scheduler = nullptr;
    };

    // The no-argument form is the production assembly. Kept as a separate
    // overload rather than a defaulted parameter: a defaulted `Deps` needs a
    // default constructor, and spelling it out twice is how the two drift.
    Core();
    explicit Core(const Deps &deps);
    ~Core() override;
    // Complete main's startup: an outstanding first frame owns the reveal.
    void finishStartup();
    void showGui() override;
    void onViewModeChanged(ViewMode mode) override;
    // the file on screen; the state Core owns and every navigation decision reads
    QString currentFilePath() const;
    bool firstFramePending() const;
    // Nothing asked of the model is outstanding and no deferred hop is armed.
    // Exists so a caller can wait instead of sleeping; it answers no question
    // about what the listing contains, so it cannot substitute for an assert.
    bool isSettled() const;

    // ---------------------------------------------------------------------
    // Seams the tests and the scripted dialogs use. These were three
    // `friend class` declarations, which meant a test could reach private state
    // only by being named in the production header -- the ownership rule in
    // reverse. Each is the narrowest thing that lets a caller answer a
    // question, and each says why it exists.
    //
    // The dialog provider: production points this at MainWindow, a test at a
    // scripted fake. Set after construction because the provider is the window
    // in production, and the window does not exist until initGui ran.
    //
    // A replacement reaches every controller that asks through the seam: they
    // borrow it, so a pointer copied once at construction would keep answering
    // to the provider this replaced.
    void setUserInteractions(IUserInteractions *ui) {
        m_ui = ui;
        m_fileOps->setUserInteractions(ui);
    }
    IUserInteractions *userInteractions() const {
        return m_ui;
    }
    // Replaces both the command source and notification destination. The
    // borrowed host must outlive its attachment, including pending callbacks.
    void setOverlayHost(IOverlayHost *host);
    IOverlayHost *overlayHost() const {
        return m_overlays;
    }
    // The executor Core runs on: borrowed from Deps, or the one Core owns. A
    // test that supplied a pool reads it back here to submit against the same
    // one, rather than reaching into the member.
    WorkerPool &executor() {
        return m_pool;
    }

    // The window tree. Public because the widget-driven tests need it, and
    // because hiding it behind a friend declaration was the only thing making
    // it private in the first place -- MainWindow is part of Core's observable
    // surface, not an implementation detail.
    MW *mainWindow() const {
        return m_mw;
    }

    // The directory model Core drives. Exposed read-only: a caller may inspect
    // it, not replace it (attachModel is the one writer, and it is private).
    const std::shared_ptr<DirectoryModel> &directoryModel() const {
        return m_model;
    }
    // The projection Core maintains -- what the title bar and overlays render.
    // Read-only for the same reason.
    const State &viewState() const {
        return m_state;
    }
    // Whether the slideshow loops. Read-only: the behavior under test is the
    // slideshow reacting to the setting, not a caller flipping it directly.
    bool slideshowLoops() const {
        return m_nav->slideshowLoops();
    }
    // "The selection" every command acts on. Public because every command that
    // acts on it is public and this is how a caller confirms what one acted on.
    const SelectionQuery &selection() const {
        return m_selection;
    }
    // The file operations. A caller drives them here the way a key press or an
    // overlay does; the controller is a QObject child of Core.
    FileOpsController &fileOps() const {
        return *m_fileOps;
    }
    // The clipboard and drag-and-drop, driven the same way.
    TransferController &transfer() const {
        return *m_transfer;
    }
    // The edits and the save contract, driven the same way.
    EditController &editing() const {
        return *m_editing;
    }

    // The folder view's presenter, for the tests that drive grid commands and
    // assert on what the view was told. Read-only for the same reason as the
    // model.
    DirectoryPresenter &folderPresenter() {
        return m_folderViewPresenter;
    }

    // Whether a slideshow tick is armed. Tests assert on it because "a tick is
    // armed" is the observable half of "a slideshow is running"; stopping it is
    // the behavior under test, not something a caller may do directly.
    bool slideshowTickArmed() const {
        return m_nav->slideshowTickArmed();
    }

  public slots:
    void updateInfoString() override;
    // the navigation commands forward to the owning controller — the slots
    // remain Core's public verbs: the keystroke path lands here via the
    // core.cpp wiring, and the tests drive them exactly the way a key press
    // does
    bool loadPath(const QString &path) {
        return m_nav->loadPath(path);
    }

  private:
    QElapsedTimer m_t;

    void initGui();
    void initComponents();
    void connectComponents();
    void connectOverlayRequests();
    QList<QMetaObject::Connection> m_overlayConnections;
    void connectWindowComponents();
    void initActions();
    void connectWindowActions();
    void loadTranslation();
    void onUpdate();
    void onFirstRun();

    // ui stuff
    MW *m_mw = nullptr; // alias of OwnedComponents::window; null headless

    // The one executor Loader/Scaler/Thumbnailer run on, injected into every
    // component that needs it.
    //
    // A Deps pool is borrowed, otherwise Core owns one: `ownedPool` is empty in
    // the borrowed case, and `pool` is the reference every component was built
    // with. Declared before the components so that in the owned case the pool's
    // destruction -- the only place the workers are joined -- happens after each
    // of them has drained and waited.
    std::unique_ptr<WorkerPool> m_ownedPool;
    WorkerPool &m_pool;
    // Like the pool, the engine is borrowed from Deps or owned here. Its users
    // are destroyed first, and its threads join before QApplication teardown.
    std::unique_ptr<EngineBridge> m_ownedBridge;
    EngineBridge &m_bridge;

    // the dialog answers, through the interface MW implements; tests inject a
    // scripted fake here to drive the interactive command machines. Non-owning:
    // it points at mw in production and is set in initGui
    IUserInteractions *m_ui = nullptr;
    // where Core's display sink and mode legs go: the window in production, a
    // recording stub in a headless test. Not owned.
    ICoreView *m_view = nullptr;
    // the crop surface: the window's controller in production, a scripted
    // fake in tests that exercise crop flows. Optional — null headless.
    ICropSurface *m_crop = nullptr;
    // the dialog host: the window's in production, a parent-less one in a
    // headless test. Borrow/own — the window owns its own.
    DialogHost *m_dialogs = nullptr;
    std::unique_ptr<DialogHost> m_ownedDialogs;
    // Optional print display seam, shared by both construction branches. The
    // busy interval includes the display call's nested modal event loop; this
    // duplicate-print guard is not a navigation gate.
    std::function<void(std::shared_ptr<const QImage>, const QString &)> m_showPrint;
    std::function<void(const QString &)> m_applyWallpaper;
    quint64 m_printToken = 0;
    bool m_printBusy = false;
    bool m_closing = false;

    // where Core's messages and overlay commands go: MainWindow's OverlayHost in
    // production, a scripted host in a test that does not want a window. Not
    // owned -- the Deps-provided host outlives Core, and the production one is
    // a child of the window tree Core deletes.
    IOverlayHost *m_overlays = nullptr;

    State m_state;
    // A newer frame of the same target retires an in-progress UI publication.
    quint64 m_guiPublication = 0;

    // Non-owning aliases for wiring and command dispatch. OwnedComponents below
    // owns the graph; QObject parenting only supplies connections/context.
    NavigationController *m_nav = nullptr;
    FileOpsController *m_fileOps = nullptr;
    TransferController *m_transfer = nullptr;
    EditController *m_editing = nullptr;

    // the slideshow→player loop relay, bound once in the constructor: every
    // slideshow flip reaches the view seam — the window's player in
    // production, the recording stub in a headless test. Declared after
    // State, so it dies before the state it watches.
    QPropertyNotifier m_slideshowRelay;

    // components
    std::shared_ptr<DirectoryModel> m_model;

    // White-box seam for the navigation test: the direction-aware preload
    // decision lives in loadFileIndex() and is only observable through the
    // model's cache, which is deliberately not part of Core's public API.

    // the one Thumbnailer in the process, shared by both presenters (rule R9).
    // Declared after pool_ and before the presenters, so destruction runs
    // presenters → thumbnailer → pool_ and the pool outlives its drain
    Thumbnailer m_thumbnailer;

    DirectoryPresenter m_thumbPanelPresenter, m_folderViewPresenter;
    // reads State and the folder presenter; declared after both
    SelectionQuery m_selection{m_state, m_folderViewPresenter};

    // Dependencies precede their borrowers. Destruction is automatically
    // editing -> transfer -> navigation -> fileOps (drain) -> window.
    // Keep the graph after Core's borrowed state/components: it also unwinds
    // safely if construction throws. Core releases it as one unit before its
    // own members and the owned pool can be destroyed.
    struct OwnedComponents {
        std::unique_ptr<MW> window;
        std::unique_ptr<FileOpsController> fileOps;
        std::unique_ptr<NavigationController> navigation;
        std::unique_ptr<TransferController> transfer;
        std::unique_ptr<EditController> editing;
    };
    std::unique_ptr<OwnedComponents> m_ownedComponents = std::make_unique<OwnedComponents>();

    QTranslator *m_translator = nullptr;

    void attachModel(DirectoryModel *_model);
    void guiSetImage(std::shared_ptr<Image> img) override;

  public slots:
    // ---------------------------------------------------------------------
    // Core's commands. These are what a keystroke ends up invoking -- the
    // ActionManager connects land here -- so they are part of Core's surface,
    // not its internals.
    //
    // They used to be private, reachable only through `friend class TestCoreNav`
    // and its successors. That made the tests the only callers who were not
    // allowed to be callers: every one of them drives a command exactly the way
    // a key press does. A friend declaration was the cost of not saying so.
    // the two adjacent-folder commands; the bool is "land on the last file"
    void prevDirectory(bool selectLast) {
        m_nav->prevDirectory(selectLast);
    }
    void prevDirectory() {
        m_nav->prevDirectory();
    }
    void startSlideshow() {
        m_nav->startSlideshow();
    }
    void stopSlideshow() {
        m_nav->stopSlideshow();
    }
    void nextImage() {
        m_nav->nextImage();
    }
    void prevImage() {
        m_nav->prevImage();
    }
    void nextImageSlideshow() {
        m_nav->nextImageSlideshow();
    }
    void jumpToFirst() {
        m_nav->jumpToFirst();
    }
    void jumpToLast() {
        m_nav->jumpToLast();
    }
    void setWallpaper();
    void toggleShuffle() {
        m_nav->toggleShuffle();
    }
    void enableFolderView() {
        m_nav->enableFolderView();
    }
    void toggleFolderView() {
        m_nav->toggleFolderView();
    }
    void toggleSlideshow() {
        m_nav->toggleSlideshow();
    }
    void nextDirectory() {
        m_nav->nextDirectory();
    }
    // The wallpaper command dispatch, as a pure function of (session, path):
    // what the audit test pins. Public because it is the seam for that test and
    // hiding it behind a friend declaration was the only thing making it
    // private.
    static QPair<QString, QStringList> wallpaperCommand(const QString &session, const QString &path);

  private slots:
    void readSettings();
    void close();
    void scalingRequest(QSize, ScalingFilter);
    void onScalingFinished(std::shared_ptr<const QImage> scaled, const ScalerRequest &req);
    void toggleFullscreenInfoBar();
    void runScript(const QString &);
    void sortByName() {
        m_nav->sortByName();
    }
    void sortByTime() {
        m_nav->sortByTime();
    }
    void sortBySize() {
        m_nav->sortBySize();
    }
    void print();
};
