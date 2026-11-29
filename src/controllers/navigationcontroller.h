#pragma once

// Core's navigation, as an object — see the .cpp header for the ownership
// map. The controller writes the navigation slice of State and calls the
// coordinator's kernel back through INavigationHost; it owns nothing about
// the display sink or the info projection.

#include <QObject>
#include <functional>
#include <memory>
#include <vector>

#include "settings.h" // ViewMode, SortingMode
#include "utils/folderend.h"
#include "utils/randomizer.h"
#include "utils/scheduler.h"

struct State;
class Image;
class DirectoryModel;
struct ListingFileChanges;
class DirectoryPresenter;
class ICoreView;
class IOverlayHost;

// what the controller needs back from the coordinator: the kernel functions
// that are Core's identity — the display sink, the info projection, the
// window shower. Core implements this; the controller never reaches into
// Core itself.
class INavigationHost {
  public:
    virtual ~INavigationHost() = default;
    virtual void guiSetImage(std::shared_ptr<Image> img) = 0;
    virtual void updateInfoString() = 0;
    virtual void showGui() = 0;
    // the view mode changed: the coordinator owns what follows from it (the
    // window dance, the keymap scope). Navigation writes the state; it does
    // not own its consumers.
    virtual void onViewModeChanged(ViewMode mode) = 0;
};

class NavigationController : public QObject {
    Q_OBJECT
  public:
    explicit NavigationController(State *state, INavigationHost *host, ICoreView *view, IOverlayHost *overlays,
                                  DirectoryPresenter &thumbPanelPresenter, DirectoryPresenter &folderViewPresenter,
                                  Scheduler &scheduler, QObject *parent = nullptr);
    // the listing materializes on first load — the model arrives then
    void attachModel(DirectoryModel *model);
    // the coordinator pushes settings-derived policy on settingsChanged
    void setFolderEndAction(FolderEndAction action);
    void applySlideshowSettings(int intervalMs, bool loop);
    void syncRandomizer();
    // Whether the slideshow loops. Read-only: the behavior under test is the
    // slideshow reacting to the setting, not a caller flipping it directly.
    bool slideshowLoops() const {
        return m_loopSlideshow;
    }
    // whether a slideshow tick is armed — the handle's own active(): "armed"
    // is the state the slideshow's contract speaks in
    bool slideshowTickArmed() const {
        return m_slideshowCall.active();
    }
    void reset();

    // The state the window is in, for the decisions that depend on it. Today
    // it is a fold of two stored properties (viewMode, slideshow), and the
    // fold is total because the transitions keep folderView+slideshow
    // unreachable: startSlideshow enters document view, enableFolderView and
    // the folder load path stop the clock first. Making the fold a name is
    // what lets a caller branch on the STATE instead of probing a timer.
    //
    // It answers only "what is on screen", never "what may this command do":
    // each command owns its own contract (crop needs one image on screen,
    // resize needs the result to be VISIBLE, flip writes either way).
    enum class InteractionState {
        FolderView,
        Document,
        Slideshow
    };
    InteractionState interactionState() const;
    // a load for the file on screen was started and neither its frame nor
    // its failure has arrived yet. Part of Core::isSettled(): the loader can
    // be idle while the finished job's queued delivery is still in flight.
    bool framePending() const {
        return m_framePending;
    }

    // Says why an edit cannot proceed, for the states that refuse one. The
    // decision is the caller's (`interactionState() == Slideshow`); this only
    // speaks, so the reason lives in one place. The clock's owner is the party
    // that would destroy the work (the next tick's unloadExcept), so it is the
    // party that explains itself.
    void refuseEdit() const;

  public slots:
    bool loadPath(const QString &path);
    // `named`: the file the user opened by path, carried to the engine's
    // membership decision (DirectoryManager::setDirectory)
    bool setDirectory(const QString &path, const QString &named = QString());
    void nextImage();
    void prevImage();
    void nextImageSlideshow();
    void jumpToFirst();
    void jumpToLast();
    void toggleSlideshow();
    void startSlideshow();
    void stopSlideshow();
    void toggleShuffle();
    void enableFolderView();
    void enableDocumentView();
    void toggleFolderView();
    void sortBy(SortingMode mode);
    void sortByName();
    void sortByTime();
    void sortBySize();
    void setFoldersDisplay(bool mode);
    void loadParentDir();
    void nextDirectory();
    // the two adjacent-folder commands; the bool is "land on the last file"
    void prevDirectory(bool selectLast);
    void prevDirectory();
    void onDirectoryViewFileActivated(const QString &filePath);
    void onPlaybackFinished();
    void onModelLoaded();
    void onModelItemReady(std::shared_ptr<Image> img, const QString &path, bool scaled);
    void onModelItemUpdated(const QString &filePath);
    void onModelSortingChanged(SortingMode mode);
    void onLoadFailed(const QString &path);
    void onLoadingFailed(const QString &path);
    void onDivergenceDetected(const QString &filePath);

  private slots:
    void enterMode(ViewMode mode);
    bool loadFileIndex(int index, bool async, bool preload);
    void startSlideshowTimer();
    // arms the tick, replacing any pending one: startSlideshowTimer can run
    // again before the previous tick fires (its own tail re-arms; a named-open
    // landing re-arms), and two pending ticks would advance the show twice
    void armSlideshowTick();
    bool navigationDenied();
    bool loadPathInternal(const QString &path);

  private:
    void onFilesReconciled(const ListingFileChanges &changes);
    // true when the folder key has to wait for the neighbours; `retry` runs it again
    bool awaitSiblings(std::function<void()> retry);
    // the neighbour the open answered with is gone: one re-open of the shown
    // folder (the engine reads the neighbours once per open) and the command
    // runs again against the fresh answer
    void refreshNeighboursAndRetry(std::function<void()> command);
    // A command that steps by listing row, issued while the named open's row is
    // still landing: queued, not guessed. The queue drains in order at adoption;
    // a refusal retires it (and reset, and a superseding open).
    void deferRowCommand(std::function<void()> command);
    void runDeferredRowCommands();
    // the named open's landing: the listing adopted the row (the neighbor
    // preload, the dwell re-arm, and the markers clearing before the deferred
    // queue drains) or refused it (retire the frame, say why the path is not
    // openable). A later choice of file or open retires this landing silently.
    void landNamedOpen(const QString &filePath);

    // the navigation slice of State this controller writes: currentFilePath,
    // directoryPath, viewMode, slideshow, shuffle, pendingListedToken,
    // delayModel, and the two hasActiveImage clears (reset, onFilesReconciled).
    // The rest of State is the coordinator's.
    State *m_state;
    INavigationHost *m_host;
    ICoreView *m_view;
    IOverlayHost *m_overlays;
    DirectoryPresenter &m_thumbPanelPresenter;
    DirectoryPresenter &m_folderViewPresenter;
    DirectoryModel *m_model = nullptr; // arrives via attachModel
    // deferred decisions (the full-res dwell) go through this, so a test can
    // fire them by hand instead of sleeping on the wall clock
    Scheduler &m_scheduler;

    // private state
    // the armed tick, if any; a stop cancels it, a re-arm replaces it
    ScheduledCall m_slideshowCall;
    // the interval applySlideshowSettings last set — it reaches the next arm,
    // not a tick already flying
    int m_slideshowIntervalMs = 0;
    // the tick's file was still decoding when the clock asked its type: the
    // arm waits for that file's imageReady (or loadFailed) instead of guessing
    bool m_armClockOnReady = false;
    bool m_framePending = false;
    // The cold open whose first frame runs before its listing lands. Set at
    // the open, cleared when the landing adopts or refuses the name; while it
    // is non-empty the path has no row, so commands that name a row refuse
    // (DirectoryModel) and a decode failure is not announced until the
    // landing's verdict decides what there is to say.
    QString m_namedOpenFile;
    bool m_namedFrameShown = false;
    bool m_namedLoadFailed = false;
    // Row-stepping commands that arrived before the named open's row landed.
    // They run at adoption, in arrival order; a refusal clears them unrun.
    std::vector<std::function<void()>> m_deferredRowCommands;
    // armed for the one neighbour recompute an adjacent-directory command may
    // take; cleared when the retried command has run and by reset, so a
    // superseding open cannot leave later commands without the recompute
    bool m_neighbourRefreshArmed = false;
    Randomizer m_randomizer;
    FolderEndAction m_folderEndAction;
    bool m_loopSlideshow;
};
