#pragma once

// Core's navigation, as an object — see the .cpp header for the ownership
// map. The controller writes the navigation slice of State and calls the
// coordinator's kernel back through INavigationHost; it owns nothing about
// the display sink or the info projection.

#include <QObject>
#include <deque>
#include <functional>
#include <memory>
#include <utility>
#include <variant>

#include "settings.h" // ViewMode, SortingMode
#include "utils/randomizer.h"
#include "utils/scheduler.h"

struct State;
class Image;
class NavigationTrace;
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
    void setOverlayHost(IOverlayHost *overlays) {
        m_overlays = overlays;
    }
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
    // Projection and clock ticks query silently. Explicit commands recheck
    // at execution time and explain a refusal through the overlay host.
    bool canNavigate() const {
        return navigationAvailability() == NavigationAvailability::Available;
    }
    bool allowNavigation() const;
    // a load for the file on screen was started and neither its frame nor
    // its failure has arrived yet. Part of Core::isSettled(): the loader can
    // be idle while the finished job's queued delivery is still in flight.
    bool framePending() const {
        return m_framePending;
    }

    // A row or neighbour decision is still waiting for its listing. A frame
    // may already be visible, but relative navigation has not landed yet.
    bool navigationPending() const;

    // Currency for a single presentation, shared with the display sink and
    // edit dialogs. Relative row changes can reuse an open generation, so the
    // revision also retires a flow that goes away from a path and back to it.
    struct PresentationStamp {
        PresentationStamp(quint64 openGeneration, quint64 presentationRevision, QString filePath)
            : generation(openGeneration), revision(presentationRevision), path(std::move(filePath)) {
        }

        quint64 generation;
        quint64 revision;
        QString path;
    };
    PresentationStamp presentationStamp() const;
    bool isPresentationCurrent(const PresentationStamp &stamp) const;
    // The host can show a frame before the listing arrives. Keep that
    // frame independently of cache eviction and same-path reloads.
    void setDisplayedImage(std::shared_ptr<Image> image);
    std::shared_ptr<Image> displayedImage(const QString &path) const;
    // The host has validated its publication. Null denotes a failed frame.
    void onViewResult(const Image *image);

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
    bool loadPathInternal(const QString &path);

  private:
    enum class NavigationAvailability {
        Available,
        Saving,
        UncommittedWork
    };
    NavigationAvailability navigationAvailability() const;
    using TracePtr = std::shared_ptr<NavigationTrace>;
    static TracePtr makeOpenTrace(qint64 startUs, bool isFile);
    enum class RelativeAction {
        NextImage,
        PrevImage,
        FirstImage,
        LastImage,
        NextDirectory,
        PrevDirectory,
        PrevDirectoryLast
    };
    struct RelativeCommand {
        explicit RelativeCommand(RelativeAction requestedAction) : action(requestedAction) {
        }
        RelativeAction action;
        TracePtr trace;
        // A stale adjacent path gets one fresh sibling snapshot, per command.
        enum class Neighbours {
            Cached,
            Refreshed
        } neighbours = Neighbours::Cached;
    };
    struct NamedOpen {
        QString path;
        TracePtr trace;
        // Decoding and the listing race; only the listing decides admission.
        // A shown preview can still receive a later decode failure.
        enum class Frame {
            Waiting,
            Shown,
            Failed,
            ShownFailed
        } frame = Frame::Waiting;
        bool frameShown() const {
            return frame == Frame::Shown || frame == Frame::ShownFailed;
        }
        bool loadFailed() const {
            return frame == Frame::Failed || frame == Frame::ShownFailed;
        }
        void markFrameShown() {
            frame = loadFailed() ? Frame::ShownFailed : Frame::Shown;
        }
        void markLoadFailed() {
            frame = frameShown() ? Frame::ShownFailed : Frame::Failed;
        }
    };
    struct DirectoryLanding {
        bool selectLast = false;
        QString origin;
        RelativeCommand command;
    };
    struct SiblingWait {};
    using OpenLanding = std::variant<std::monostate, NamedOpen, DirectoryLanding, SiblingWait>;
    struct OpenIntent {
        // Every new wait or explicit open invalidates callbacks already in a
        // DirectoryManager delivery batch, which cancelListed cannot retract.
        quint64 generation = 0;
        qint64 listedToken = 0;
        OpenLanding landing;
        std::deque<RelativeCommand> commands;
    };

    struct PresentationCommit {
        PresentationCommit(PresentationStamp presentation, std::shared_ptr<Image> frame)
            : stamp(std::move(presentation)), image(std::move(frame)) {
        }

        PresentationStamp stamp;
        std::shared_ptr<Image> image;
        bool reveal = false;
        bool finishLoad = false;
        bool armClock = false;
        bool scaled = false;
    };
    // Private transitions precede publication; every notifying effect below
    // must recheck the stamp before touching this controller again.
    PresentationStamp beginPresentation(const QString &path, bool framePending, const TracePtr &trace = {});
    bool loadRow(int index, bool preload, const TracePtr &trace);
    void publishPresentation(PresentationCommit commit);
    bool publishPresentationEffects(const PresentationCommit &commit, const std::function<bool()> &stillCurrent);
    void onFilesReconciled(const ListingFileChanges &changes);
    // Internal directory transitions keep the remaining relative commands.
    // Public setDirectory/reset retire them when another open supersedes them.
    bool changeDirectory(const QString &path, const QString &named = QString());
    bool resetDirectory();
    enum class Retirement {
        Superseded,
        Cancelled
    };
    bool retireIntent(Retirement reason);
    void awaitLanding(OpenLanding landing);
    void finishLanding(quint64 generation);
    void openAdjacentDirectory(const QString &path, RelativeCommand command, bool selectLast);
    void submitCommand(RelativeAction action);
    void waitForSiblings(const RelativeCommand &command);
    void runCommands();
    void executeCommand(RelativeCommand command);
    void executeDirectoryCommand(RelativeCommand command, bool forward, bool selectLast);
    // Adopt or refuse the named path before relative commands can use its row.
    void landNamedOpen(const NamedOpen &open);
    void adoptNamedOpen(const NamedOpen &open, const PresentationStamp &stamp);
    void refuseNamedOpen(const NamedOpen &open, PresentationStamp stamp);

    // the navigation slice of State this controller writes: currentFilePath,
    // directoryPath, viewMode, slideshow, shuffle,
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
    std::shared_ptr<Image> m_displayedImage;
    quint64 m_displayedEntryId = 0;
    quint64 m_presentationRevision = 0;
    TracePtr m_delivery;
    OpenIntent m_openIntent;
    // Execution guard only: a reentrant key appends to the same FIFO.
    bool m_drainingCommands = false;
    Randomizer m_randomizer;
    FolderEndAction m_folderEndAction;
    bool m_loopSlideshow;
};
