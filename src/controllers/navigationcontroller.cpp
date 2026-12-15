/*
 * Core's navigation, as an object: the path and index walk, the directory
 * boundary, the slideshow clock, the mode transitions, and the model
 * reactions that keep the current image pinned to the listing. Owns the
 * slideshow timer, the shuffle randomizer, the folder-end policy and the
 * loop flag; writes the navigation slice of State (currentFilePath,
 * directoryPath, viewMode, slideshow, shuffle,
 * delayModel, two hasActiveImage clears). The coordinator's kernel — the
 * display sink, the info projection, the window shower — is NOT owned:
 * the controller calls it back through INavigationHost. The listing
 * materializes on first load, so the model arrives via attachModel.
 */

#include "navigationcontroller.h"

#include "appstate.h"
#include "components/directorymodel.h"
#include "components/directorypresenter.h"
#include "components/directorymanager/directorymanager.h" // ListingFileChanges
#include "gui/icoreview.h"
#include "gui/ioverlayhost.h"
#include <QPointer>
#include <QScopeGuard>
#include <algorithm>
#include <utility>

#include "utils/diagnostics.h"
#include "utils/directorytrace.h"
#include "utils/folderend.h"
#include "utils/schedlog.h"

#include <QTimer>
#include <QFileInfo>

// How long a file must hold the view before its full-res upgrade starts. The
// dwell is the structural fix for flight-time upgrade zombies (see
// onModelItemReady): a flip inside the window means the upgrade never starts,
// rather than starting and being cancelled.
inline constexpr int UpgradeDwellMs = 400;

// A command can move through the FIFO, a sibling retry, a directory landing
// and a frame callback. Only traced commands allocate this shared lifetime.
// Dropping the last owner also covers no-ops and destruction inside a notify.
struct NavigationController::Trace {
    using Metric = Diagnostics::Metric;
    using Event = Diagnostics::Event;

    explicit Trace(Metric metric, qint64 start) : delivery(metric), startUs(start) {
        Diagnostics::mark(delivery == Metric::OpenDelivery ? Event::OpenSubmitted : Event::NavigationSubmitted, id);
    }

    ~Trace() {
        finish(Event::NavigationCancelled);
        stopDirectoryWatch();
    }

    void watchQueue() {
        if(std::exchange(watchingDelivery, false))
            Diagnostics::unwatch(delivery, id);
        Diagnostics::watch(Metric::NavigationQueue, startUs, id);
    }

    void execute() {
        Diagnostics::unwatch(Metric::NavigationQueue, id);
        if(!std::exchange(executed, true)) {
            Diagnostics::record(Metric::NavigationQueue, startUs, id);
            Diagnostics::mark(Event::NavigationExecuting, id);
        }
    }

    void watchDelivery() {
        if(!std::exchange(watchingDelivery, true))
            Diagnostics::watch(delivery, startUs, id);
    }

    void watchDirectory() {
        waitingForDirectory = true;
        Diagnostics::watch(Metric::DirectoryReady, startUs, id);
    }

    void stopDirectoryWatch() {
        if(std::exchange(waitingForDirectory, false))
            Diagnostics::unwatch(Metric::DirectoryReady, id);
    }

    void directoryReady() {
        stopDirectoryWatch();
        Diagnostics::record(Metric::DirectoryReady, startUs, id);
    }

    void finish(Event event, quint64 jobId = 0) {
        if(std::exchange(finished, true))
            return;
        if(delivery == Metric::NavigationDelivery && !watchingDelivery)
            Diagnostics::unwatch(Metric::NavigationQueue, id);
        if(watchingDelivery)
            Diagnostics::unwatch(delivery, id);
        if(event == Event::ViewDelivered)
            Diagnostics::record(delivery, startUs, id);
        Diagnostics::mark(event, id, jobId);
    }

    const Metric delivery;
    const qint64 startUs;
    const quint64 id = Diagnostics::nextId();
    bool executed = false;
    bool watchingDelivery = false;
    bool waitingForDirectory = false;
    bool finished = false;
};

NavigationController::TracePtr NavigationController::makeOpenTrace(qint64 startUs, bool isFile) {
    if(!startUs || !isFile)
        return {};
    auto trace = std::make_shared<Trace>(Diagnostics::Metric::OpenDelivery, startUs);
    trace->watchDelivery();
    trace->watchDirectory();
    return trace;
}

NavigationController::NavigationController(State *stateArg, INavigationHost *hostArg, ICoreView *viewArg,
                                           IOverlayHost *overlaysArg, DirectoryPresenter &thumbPresenterArg,
                                           DirectoryPresenter &folderPresenterArg, Scheduler &schedulerArg,
                                           QObject *parent)
    : QObject(parent), m_state(stateArg), m_host(hostArg), m_view(viewArg), m_overlays(overlaysArg),
      m_thumbPanelPresenter(thumbPresenterArg), m_folderViewPresenter(folderPresenterArg), m_scheduler(schedulerArg),
      m_folderEndAction(FOLDER_END_NO_ACTION), m_loopSlideshow(false) {
    // the presenter reactions, likewise owned here: the presenters arrive as
    // constructor collaborators, so their connects live with the controller —
    // a standalone construction is fully live without coordinator-side wiring
    connect(&m_thumbPanelPresenter, &DirectoryPresenter::fileActivated, this,
            &NavigationController::onDirectoryViewFileActivated);
    connect(&m_thumbPanelPresenter, &DirectoryPresenter::dirActivated, this, &NavigationController::loadPath);
    connect(&m_folderViewPresenter, &DirectoryPresenter::fileActivated, this,
            &NavigationController::onDirectoryViewFileActivated);
    connect(&m_folderViewPresenter, &DirectoryPresenter::dirActivated, this, &NavigationController::loadPath);
}

void NavigationController::attachModel(DirectoryModel *m) {
    m_model = m;
    // the model reactions, owned by the controller that serves them: with
    // this attachment the controller is fully live — no coordinator-side
    // wiring is needed for anything navigation reacts to
    connect(&m_model->listing(), &DirectoryManager::loaded, this, &NavigationController::onModelLoaded);
    connect(&m_model->listing(), &DirectoryManager::loadingFailed, this, &NavigationController::onLoadingFailed);
    connect(m_model, &DirectoryModel::imageReady, this, &NavigationController::onModelItemReady);
    connect(m_model, &DirectoryModel::imageUpdated, this, &NavigationController::onModelItemUpdated);
    connect(m_model, &DirectoryModel::sortingChanged, this, &NavigationController::onModelSortingChanged);
    connect(m_model, &DirectoryModel::loadFailed, this, &NavigationController::onLoadFailed);
    connect(m_model, &DirectoryModel::filesReconciled, this, &NavigationController::onFilesReconciled);
    connect(m_model, &DirectoryModel::divergenceDetected, this, &NavigationController::onDivergenceDetected);
    if(m_state->shuffle)
        syncRandomizer();
}

void NavigationController::setFolderEndAction(FolderEndAction action) {
    m_folderEndAction = action;
}

void NavigationController::applySlideshowSettings(int intervalMs, bool loop) {
    m_slideshowIntervalMs = intervalMs;
    m_loopSlideshow = loop;
}

void NavigationController::toggleShuffle() {
    const QPointer<NavigationController> guard(this);
    const auto stamp = presentationStamp();
    const bool shuffle = !m_state->shuffle;
    if(shuffle)
        syncRandomizer();
    m_state->shuffle = shuffle;
    if(!guard || !guard->isPresentationCurrent(stamp) || guard->m_state->shuffle.value() != shuffle)
        return;
    m_overlays->showMessage(shuffle ? tr("Shuffle mode: ON") : tr("Shuffle mode: OFF"));
    if(guard && guard->isPresentationCurrent(stamp))
        m_host->updateInfoString();
}

void NavigationController::toggleSlideshow() {
    const QPointer<NavigationController> guard(this);
    const bool wasRunning = m_state->slideshow;
    if(wasRunning)
        stopSlideshow();
    else
        startSlideshow();
    if(guard && guard->m_state->slideshow.value() != wasRunning)
        m_overlays->showMessage(wasRunning ? tr("Slideshow: OFF") : tr("Slideshow: ON"));
}

void NavigationController::startSlideshow() {
    if(navigationDenied())
        return;
    if(!m_state->slideshow) {
        const QPointer<NavigationController> guard(this);
        const auto stamp = presentationStamp();
        m_state->slideshow = true;
        if(!guard || !guard->isPresentationCurrent(stamp) || !guard->m_state->slideshow)
            return;
        enableDocumentView();
        if(!guard || !guard->m_state->slideshow || guard->m_state->viewMode.value() != MODE_DOCUMENT)
            return;
        startSlideshowTimer();
        m_host->updateInfoString();
    }
}

void NavigationController::stopSlideshow() {
    if(m_state->slideshow) {
        m_armClockOnReady = false;
        m_slideshowCall.cancel();
        const QPointer<NavigationController> guard(this);
        const auto stamp = presentationStamp();
        m_state->slideshow = false;
        if(guard && guard->isPresentationCurrent(stamp) && !guard->m_state->slideshow)
            m_host->updateInfoString();
    }
}

void NavigationController::onPlaybackFinished() {
    if(!m_state->slideshow)
        return;
    // Keep a known single-frame animation visible until the slideshow tick.
    const auto img = m_model->cachedImage(m_state->currentFilePath);
    const auto *animation = dynamic_cast<const ImageAnimated *>(img.get());
    if(animation && animation->frameCount() == 1)
        return;
    nextImageSlideshow();
}

void NavigationController::syncRandomizer() {
    if(m_model) {
        m_randomizer.setCount(m_model->listing().fileCount());
        m_randomizer.shuffle();
        m_randomizer.setCurrent(m_model->listing().indexOfFile(m_state->currentFilePath));
    }
}

void NavigationController::onModelLoaded() {
    const QPointer<NavigationController> guard(this);
    const auto stamp = presentationStamp();
    m_thumbPanelPresenter.selectAndFocus(stamp.path);
    if(!guard || !guard->isPresentationCurrent(stamp))
        return;
    m_folderViewPresenter.selectAndFocus(stamp.path);
    if(guard && guard->isPresentationCurrent(stamp) && m_state->shuffle)
        syncRandomizer();
}

void NavigationController::onDirectoryViewFileActivated(const QString &filePath) {
    const QPointer<NavigationController> guard(this);
    const auto stamp = presentationStamp();
    enterMode(MODE_DOCUMENT);
    if(guard && guard->isPresentationCurrent(stamp))
        loadPath(filePath);
}

// the mode is Core's decision, recorded in state; the window subscribes and
// runs the view dance on change. The load-coupled surface cleanup (hiding the
// overlays for a newly loaded folder) lives at the load site, not in this
// transition.
void NavigationController::enterMode(ViewMode mode) {
    const QPointer<NavigationController> guard(this);
    const auto stamp = presentationStamp();
    m_state->viewMode = mode;
    if(guard && guard->isPresentationCurrent(stamp) && guard->m_state->viewMode.value() == mode)
        m_host->onViewModeChanged(mode);
}

void NavigationController::enableFolderView() {
    if(navigationDenied())
        return;
    if(m_state->viewMode.value() == MODE_FOLDERVIEW)
        return;
    const QPointer<NavigationController> guard(this);
    const auto stamp = presentationStamp();
    stopSlideshow();
    if(guard && guard->isPresentationCurrent(stamp))
        enterMode(MODE_FOLDERVIEW);
}

void NavigationController::enableDocumentView() {
    if(navigationDenied())
        return;
    if(m_state->viewMode.value() == MODE_DOCUMENT)
        return;
    const QPointer<NavigationController> guard(this);
    const auto stamp = presentationStamp();
    enterMode(MODE_DOCUMENT);
    if(!guard || !guard->isPresentationCurrent(stamp) || guard->m_state->viewMode.value() != MODE_DOCUMENT)
        return;
    if(m_model && m_model->listing().fileCount() && m_state->currentFilePath == "") {
        const QString selected = m_folderViewPresenter.currentPath();
        // if it is a directory - ignore and just open the first file
        if(m_model->listing().containsFile(selected))
            loadPath(selected);
        else
            loadPath(m_model->listing().firstFile());
    }
}

void NavigationController::toggleFolderView() {
    if(m_state->viewMode.value() == MODE_FOLDERVIEW)
        enableDocumentView();
    else
        enableFolderView();
}

void NavigationController::sortBy(SortingMode mode) {
    m_model->listing().setSortingMode(mode);
}

void NavigationController::setFoldersDisplay(bool mode) {
    if(m_folderViewPresenter.showDirs() != mode)
        m_folderViewPresenter.setShowDirs(mode);
}

void NavigationController::onFilesReconciled(const ListingFileChanges &changes) {
    if(changes.displaced.isEmpty() && !changes.hasAdditions)
        return;

    const auto &listing = m_model->listing();
    const QString previousPath = m_state->currentFilePath;
    const auto displaced =
        std::find_if(changes.displaced.cbegin(), changes.displaced.cend(), [&previousPath](const auto &file) {
            return file.oldPath == previousPath;
        });
    const bool empty = listing.isEmpty();
    const bool clearTarget = empty || (displaced != changes.displaced.cend() && displaced->newPath.isEmpty() &&
                                       m_state->viewMode.value() != MODE_DOCUMENT);
    if(clearTarget) {
        const QPointer<NavigationController> guard(this);
        const auto stamp = beginPresentation(QString(), false);
        const auto stillCurrent = [guard, stamp] {
            return guard && guard->isPresentationCurrent(stamp);
        };
        m_state->currentFilePath = stamp.path;
        if(!stillCurrent())
            return;
        m_state->hasActiveImage = false;
        if(!stillCurrent())
            return;
        if(empty) {
            m_view->closeImage();
            if(!stillCurrent())
                return;
        }
    } else if(displaced != changes.displaced.cend()) {
        if(!displaced->newPath.isEmpty()) {
            loadFileIndex(listing.indexOfFile(displaced->newPath), false, settings->usePreloader());
        } else {
            const int candidate = std::min(displaced->oldIndex, int(listing.fileCount()) - 1);
            const QPointer<NavigationController> guard(this);
            const auto stamp = presentationStamp();
            if(!loadFileIndex(candidate, true, settings->usePreloader()) && guard &&
               guard->isPresentationCurrent(stamp) && candidate > 0)
                loadFileIndex(candidate - 1, true, settings->usePreloader());
        }
        return; // the guarded row publication owns its info update
    } else if(changes.hasAdditions && listing.fileCount() == 1 && previousPath.isEmpty()) {
        loadFileIndex(0, false, settings->usePreloader());
        return;
    }
    m_host->updateInfoString();
}

// The model edge-detects — its slot owns the mtime comparison and the
// per-(path, disk-mtime) dedup, and hands Core one divergenceDetected per
// real divergence. Core only carries the human-facing half, for the file on
// screen; a self-save never reaches this (Image::save refreshes the recorded
// mtime, so the model sees no edge at all).
// the pending-work lock: any registered surface holding unfinished work
// denies user-facing navigation with feedback. Internal convergence paths
// (the rename follow, the external-change reload) bypass the gate — they are
// self-healing, not user intent.
bool NavigationController::navigationDenied() {
    if(m_model && m_model->saveBusy()) {
        m_overlays->showMessage(tr("Saving… Please wait."));
        return true;
    }
    // pending work has two homes: interactive surfaces (the registry), and
    // the current image's uncommitted edits — the save prompt may be
    // settings-off, but the work exists regardless of its rendering
    const bool pending = m_overlays->hasPendingSurface() || [&] {
        // an edit only exists as a draft, so the drafts answer: no decode.
        // getImage() here decoded an uncached file on every navigation key.
        if(!m_model || m_state->currentFilePath.value().isEmpty())
            return false;
        // a keystroke still computing is pending work before it is a draft
        return m_model->hasEdit(m_state->currentFilePath) || m_model->editPending(m_state->currentFilePath);
    }();
    if(pending) {
        m_overlays->showMessage(tr("Commit or discard your changes first."));
        return true;
    }
    return false;
}

void NavigationController::onDivergenceDetected(const QString &filePath) {
    if(filePath == m_state->currentFilePath)
        m_overlays->showMessage(tr("File changed on disk — your edits are kept in memory."));
}

NavigationController::InteractionState NavigationController::interactionState() const {
    // slideshow first: it implies document view (startSlideshow enters it), so
    // the two can only be told apart by asking the clock
    if(m_state->slideshow.value())
        return InteractionState::Slideshow;
    return m_state->viewMode.value() == MODE_FOLDERVIEW ? InteractionState::FolderView : InteractionState::Document;
}

void NavigationController::refuseEdit() const {
    m_overlays->showMessage(tr("Stop the slideshow before editing."));
}

void NavigationController::sortByName() {
    auto mode = SortingMode::SORT_NAME;
    if(m_model->listing().sortingMode() == mode)
        mode = SortingMode::SORT_NAME_DESC;
    m_model->listing().setSortingMode(mode);
}

void NavigationController::sortByTime() {
    auto mode = SortingMode::SORT_TIME;
    if(m_model->listing().sortingMode() == mode)
        mode = SortingMode::SORT_TIME_DESC;
    m_model->listing().setSortingMode(mode);
}

void NavigationController::sortBySize() {
    auto mode = SortingMode::SORT_SIZE;
    if(m_model->listing().sortingMode() == mode)
        mode = SortingMode::SORT_SIZE_DESC;
    m_model->listing().setSortingMode(mode);
}

bool NavigationController::loadPath(const QString &path) {
    if(navigationDenied())
        return false;
    return loadPathInternal(path);
}

bool NavigationController::loadPathInternal(const QString &path) {
    if(path.isEmpty())
        return false;
    const auto startUs = Diagnostics::nowUs();
    const auto timer = DirectoryTrace::timer();
    QString target = path;
    if(target.startsWith("file://", Qt::CaseInsensitive))
        target.remove(0, 7);

    const QPointer<NavigationController> guard(this);
    QFileInfo fileInfo(target);
    // the target lives in a local until the model has accepted it — the
    // state->directoryPath write is the commit point inside setDirectory, and
    // the folder view re-derives from that write's notify. Writing the
    // property here would move the view before the load could be refused.
    QString dir;
    if(fileInfo.isDir()) {
        dir = QDir(target).absolutePath();
    } else if(fileInfo.isFile()) {
        dir = fileInfo.absolutePath();
        // The first ready frame raises the GUI for a new directory.
    } else {
        m_overlays->showError(tr("Could not open target: ") + target);
        qDebug() << "Could not open target: " << target;
        return false;
    }
    if(timer.isValid())
        qDebug() << "[dir-trace] GUI target lookup-ms" << timer.elapsed();
    if(!retireIntent(Retirement::Superseded))
        return false;
    TracePtr trace = makeOpenTrace(startUs, fileInfo.isFile());
    auto stamp = presentationStamp();
    const auto stillCurrent = [guard, &stamp] {
        return guard && guard->isPresentationCurrent(stamp);
    };
    stopSlideshow();
    if(!stillCurrent())
        return false;
    m_state->delayModel = fileInfo.isFile() && m_model->listing().directoryPath() != dir;
    if(!stillCurrent())
        return false;
    if(!changeDirectory(dir, fileInfo.isFile() ? fileInfo.absoluteFilePath() : QString()))
        return false;
    if(!guard)
        return false;
    stamp = presentationStamp();

    // load file / folderview
    if(fileInfo.isFile()) {
        // membership is the listing's decision alone, and the named file is
        // part of it: the engine lists it past the extension whitelist when
        // its head is an image (scan.rs), and a file it does not admit is not
        // openable. No local insert (forceInsert retired 2026-11 — the mirror
        // has no writers besides the apply target), and no read on this thread
        enterMode(MODE_DOCUMENT);
        if(!stillCurrent())
            return false;
        int index = m_model->listing().indexOfFile(fileInfo.absoluteFilePath());
        if(index != -1) {
            if(trace)
                trace->directoryReady();
            return loadRow(index, settings->usePreloader(), trace);
        }
        // cold open: this directory's listing has not landed yet (or has not
        // started). The named file's first frame no longer waits for it: the
        // decode starts now, concurrently with the engine's scan, and the
        // landing below adopts it as a row or retires it with a verdict.
        // Membership is still the listing's decision — the engine applies it,
        // never this thread — so the frame may be shown for a file the
        // landing then refuses, and the refusal withdraws it.
        const QString filePath = fileInfo.absoluteFilePath();
        awaitLanding(NamedOpen{filePath, trace});
        stamp = beginPresentation(filePath, true, trace);
        m_state->currentFilePath = stamp.path;
        if(!stillCurrent())
            return false;
        m_model->loadNamed(filePath);
        return stillCurrent();
    } else {
        enterMode(MODE_FOLDERVIEW);
        return stillCurrent();
    }
}

void NavigationController::landNamedOpen(const NamedOpen &open) {
    const QString &filePath = open.path;
    if(filePath != m_state->currentFilePath) {
        // A watcher follow may already have selected a replacement row.
        m_model->discardNamed(filePath);
        return;
    }
    if(m_model->listing().indexOfFile(filePath) != -1)
        adoptNamedOpen(open, presentationStamp());
    else
        refuseNamedOpen(open, presentationStamp());
}

void NavigationController::adoptNamedOpen(const NamedOpen &open, PresentationStamp stamp) {
    const QPointer<NavigationController> guard(this);
    const auto stillCurrent = [guard, &stamp] {
        return guard && guard->isPresentationCurrent(stamp);
    };
    const QString &filePath = open.path;
    // adopted: the row exists now. The first frame was submitted at the open,
    // so nothing is loaded again here — only what needed row identity happens:
    // the neighbor the open would have preloaded, and a failure that waited
    // for the verdict.
    m_thumbPanelPresenter.selectAndFocus(filePath);
    if(!stillCurrent())
        return;
    m_folderViewPresenter.selectAndFocus(filePath);
    if(!stillCurrent())
        return;
    m_host->updateInfoString();
    if(!stillCurrent())
        return;
    if(!open.loadFailed() && settings->usePreloader()) {
        const QString next = m_model->listing().nextOfFile(filePath);
        if(!next.isEmpty())
            m_model->preload(next);
        if(!stillCurrent())
            return;
    }
    if(open.frameShown() && m_model->scaledCacheHolds(filePath)) {
        // the frame arrived before this landing, so the dwell its display
        // scheduled may have fired while the file was not yet a row and been
        // refused; re-arm it now that the row exists (a landing under the
        // dwell leaves two timers, and the second one refuses harmlessly)
        m_scheduler.after(UpgradeDwellMs, this, [this, stamp] {
            if(isPresentationCurrent(stamp))
                m_model->upgradeToFull(stamp.path);
        });
    }
    if(open.loadFailed())
        m_overlays->showMessage(tr("Load failed: ") + filePath);
    if(open.trace && stillCurrent())
        open.trace->directoryReady();
}

void NavigationController::refuseNamedOpen(const NamedOpen &open, PresentationStamp stamp) {
    const QPointer<NavigationController> guard(this);
    const auto stillCurrent = [guard, &stamp] {
        return guard && guard->isPresentationCurrent(stamp);
    };
    const QString &filePath = open.path;
    // refused: the engine's membership rule decided, and a frame or delivery
    // this open started is not a row. Retire it, and say why the path is not
    // openable.
    const bool reveal = m_state->delayModel;
    m_openIntent.commands.clear(); // a refused name has no rows to step
    if(open.trace) {
        open.trace->stopDirectoryWatch();
        open.trace->finish(Diagnostics::Event::NavigationCancelled);
    }
    stamp = beginPresentation(QString(), false);
    m_state->currentFilePath = stamp.path;
    if(!stillCurrent())
        return;
    m_model->discardNamed(filePath);
    if(!stillCurrent())
        return;
    if(open.frameShown()) {
        m_state->hasActiveImage = false;
        if(!stillCurrent())
            return;
        m_view->closeImage();
        if(!stillCurrent())
            return;
    }
    if(reveal) {
        m_state->delayModel = false;
        if(!stillCurrent())
            return;
        m_host->showGui();
        if(!stillCurrent())
            return;
    }
    const QFileInfo info(filePath);
    if(info.isDir())
        m_overlays->showError(tr("This is now a folder: ") + filePath);
    else if(!info.exists())
        m_overlays->showError(tr("No longer exists: ") + filePath);
    else
        m_overlays->showError(tr("Not in this folder's listing: ") + filePath);
}
bool NavigationController::setDirectory(const QString &path, const QString &named) {
    // A new open supersedes the whole navigation intent, including a named
    // landing in a folder whose rows have already arrived. Automatic row
    // follows never retire it: they can run before this snapshot's callbacks.
    return retireIntent(Retirement::Superseded) && changeDirectory(path, named);
}

bool NavigationController::changeDirectory(const QString &path, const QString &named) {
    // The same folder is reopened too when the user names a file its listing
    // does not hold: only an open carries `named` to the engine, and without
    // one the armed open would wait for a landing that never comes (or
    // misreport a renamed image as not in the listing).
    const bool namedUnlisted = !named.isEmpty() && m_model->listing().indexOfFile(named) == -1;
    if(m_model->listing().directoryPath() != path || namedUnlisted) {
        const QPointer<NavigationController> guard(this);
        if(!resetDirectory())
            return false;
        const auto stamp = presentationStamp();
        const bool accepted = m_model->setDirectory(path, named);
        if(!guard || !guard->isPresentationCurrent(stamp))
            return false;
        if(!accepted) {
            m_openIntent.commands.clear();
            m_overlays->showError(tr("Could not load folder: ") + path);
            return false;
        }
        // the state write is the commit point: the folder view re-derives
        // from this notify, so it must not fire before the model has accepted
        // the directory — a refused load leaves the view where it was. This
        // replaces the direct mw->setDirectoryPath push, and also writes
        // state on the next/prev directory paths, which never touched
        // state->directoryPath and left it stale.
        m_state->directoryPath = QDir(path).absolutePath();
        return guard && guard->isPresentationCurrent(stamp);
    }
    return true;
}

bool NavigationController::loadFileIndex(int index, bool async, bool preload) {
    Q_UNUSED(async)
    return loadRow(index, preload, {});
}

bool NavigationController::loadRow(int index, bool preload, const TracePtr &trace) {
    if(!m_model)
        return false;
    auto entry = m_model->listing().fileEntryAt(index);
    if(entry.path.isEmpty())
        return false;
    // direction-aware preload: decode only the side of travel
    int oldIndex = m_model->listing().indexOfFile(m_state->currentFilePath);
    bool movingForward = (oldIndex == -1) ? true : (index >= oldIndex);
    const auto stamp = beginPresentation(entry.path, true, trace);
    const QPointer<NavigationController> guard(this);
    const auto stillCurrent = [guard, stamp] {
        return guard && guard->isPresentationCurrent(stamp);
    };
    m_state->currentFilePath = stamp.path;
    if(!stillCurrent())
        return false;
    m_model->unloadExcept(stamp.path, preload);
    if(!stillCurrent())
        return false;
    // the flip window: the stop point promotes over everything the flight
    // left queued, the direction neighbor survives, the rest dies — a
    // queued job has not started, so dropping it costs nothing decoded. A
    // cached or edited file is shown at once; anything else arrives as
    // imageReady from the pool. `async` used to choose a synchronous
    // full-resolution decode on the UI thread instead, and every open from
    // the command line, every slideshow tick and every rename follow took it.
    // beginPresentation set pending before any notify: a cached file delivers
    // inside this call, and its leaf publication can retire the entire flow.
    m_model->loadFocused(stamp.path, movingForward, preload);
    if(!stillCurrent())
        return false;
    m_thumbPanelPresenter.selectAndFocus(entry.path);
    if(!stillCurrent())
        return false;
    m_folderViewPresenter.selectAndFocus(entry.path);
    if(!stillCurrent())
        return false;
    m_host->updateInfoString();
    return stillCurrent();
}

void NavigationController::loadParentDir() {
    if(navigationDenied())
        return;
    if(m_model->listing().directoryPath().isEmpty() || m_state->viewMode.value() != MODE_FOLDERVIEW)
        return;
    const QPointer<NavigationController> guard(this);
    const auto stamp = presentationStamp();
    const QFileInfo currentDir(m_model->listing().directoryPath());
    const QFileInfo parentDir(currentDir.absolutePath());
    stopSlideshow();
    if(!guard || !guard->isPresentationCurrent(stamp))
        return;
    if(parentDir.exists() && parentDir.isReadable() && !loadPath(parentDir.absoluteFilePath()))
        return;
    if(guard)
        m_folderViewPresenter.selectAndFocus(currentDir.absoluteFilePath());
}

bool NavigationController::navigationPending() const {
    return !std::holds_alternative<std::monostate>(m_openIntent.landing);
}

bool NavigationController::retireIntent(Retirement reason) {
    auto retired = std::exchange(m_openIntent, OpenIntent{});
    m_openIntent.generation = retired.generation + 1;
    const auto event = reason == Retirement::Superseded ? Diagnostics::Event::NavigationSuperseded
                                                        : Diagnostics::Event::NavigationCancelled;
    if(m_delivery)
        std::exchange(m_delivery, {})->finish(event);
    if(Diagnostics::enabled()) {
        for(const auto &command : retired.commands)
            if(command.trace)
                command.trace->finish(event);
    }
    if(const auto *directory = std::get_if<DirectoryLanding>(&retired.landing); directory && directory->command.trace)
        directory->command.trace->finish(event);
    const auto *named = std::get_if<NamedOpen>(&retired.landing);
    if(named) {
        if(named->trace)
            named->trace->stopDirectoryWatch();
        m_framePending = false;
    }
    // Retire private state before withdrawing model work, which can notify.
    const QPointer<NavigationController> guard(this);
    const auto stamp = presentationStamp();
    if(retired.listedToken)
        m_model->listing().cancelListed(retired.listedToken);
    if(guard && guard->isPresentationCurrent(stamp) && named)
        m_model->discardNamed(named->path);
    return guard && guard->isPresentationCurrent(stamp);
}

void NavigationController::awaitLanding(OpenLanding landing) {
    auto &listing = m_model->listing();
    if(m_openIntent.listedToken)
        listing.cancelListed(m_openIntent.listedToken);
    const auto generation = ++m_openIntent.generation;
    m_openIntent.landing = std::move(landing);
    // A cancelled callback can already be in DirectoryManager's delivery batch.
    // It must neither clear a newer wait nor outlive this controller.
    const QPointer<NavigationController> guard(this);
    auto ready = [guard, generation] {
        if(guard)
            guard->finishLanding(generation);
    };
    m_openIntent.listedToken = std::holds_alternative<SiblingWait>(m_openIntent.landing)
                                   ? listing.whenSiblingsKnown(std::move(ready))
                                   : listing.whenListed(listing.directoryPath(), std::move(ready));
}

void NavigationController::finishLanding(quint64 generation) {
    if(generation != m_openIntent.generation)
        return;
    m_openIntent.listedToken = 0;
    const QPointer<NavigationController> guard(this);
    {
        // Host callbacks can destroy this controller. Restore the execution
        // guard through its observer, without keeping a reference to a member.
        const bool wasDraining = std::exchange(m_drainingCommands, true);
        auto restoreDraining = qScopeGuard([guard, wasDraining] {
            if(guard)
                guard->m_drainingCommands = wasDraining;
        });
        auto landing = std::exchange(m_openIntent.landing, std::monostate{});
        if(const auto *named = std::get_if<NamedOpen>(&landing)) {
            landNamedOpen(*named);
        } else if(const auto *directory = std::get_if<DirectoryLanding>(&landing)) {
            // A failed neighbour must leave the source frame intact. Commit
            // the directory transition only after the engine admits it.
            const auto stamp = beginPresentation(QString(), false);
            m_state->currentFilePath = stamp.path;
            if(!guard || !guard->isPresentationCurrent(stamp))
                return;
            m_state->hasActiveImage = false;
            if(!guard || !guard->isPresentationCurrent(stamp))
                return;
            m_state->directoryPath = m_model->listing().directoryPath();
            if(!guard || !guard->isPresentationCurrent(stamp))
                return;
            const auto count = m_model->listing().fileCount();
            if(count)
                loadRow(directory->selectLast ? static_cast<int>(count) - 1 : 0, true, directory->command.trace);
        }
    }
    if(guard)
        runCommands();
}

void NavigationController::submitCommand(RelativeAction action) {
    if(navigationDenied())
        return;
    auto &command = m_openIntent.commands.emplace_back(action);
    if(const auto startUs = Diagnostics::nowUs()) {
        command.trace = std::make_shared<Trace>(Diagnostics::Metric::NavigationDelivery, startUs);
        if(m_openIntent.commands.size() == 1)
            command.trace->watchQueue();
    }
    if(DirectoryTrace::enabled())
        qDebug() << "[dir-trace] navigation submitted pending" << navigationPending() << "commands"
                 << m_openIntent.commands.size();
    runCommands();
}

void NavigationController::runCommands() {
    if(m_drainingCommands)
        return;
    const QPointer<NavigationController> guard(this);
    m_drainingCommands = true;
    auto restoreDraining = qScopeGuard([guard] {
        if(guard)
            guard->m_drainingCommands = false;
    });
    while(!navigationPending() && !m_openIntent.commands.empty()) {
        const auto command = m_openIntent.commands.front();
        m_openIntent.commands.pop_front();
        if(command.trace)
            command.trace->execute();
        if(!m_openIntent.commands.empty() && m_openIntent.commands.front().trace)
            m_openIntent.commands.front().trace->watchQueue();
        if(DirectoryTrace::enabled())
            qDebug() << "[dir-trace] navigation executing remaining" << m_openIntent.commands.size();
        executeCommand(command);
        if(!guard)
            return;
    }
}

void NavigationController::openAdjacentDirectory(const QString &path, RelativeCommand command, bool selectLast) {
    const QString origin = m_model->listing().directoryPath();
    const QPointer<NavigationController> guard(this);
    const auto stamp = presentationStamp();
    // setDirectory invalidates the source decode even if the new open fails.
    if(m_delivery)
        std::exchange(m_delivery, {})->finish(Diagnostics::Event::NavigationSuperseded);
    if(command.trace)
        command.trace->watchDelivery();
    const bool accepted = m_model->setDirectory(path);
    if(!guard || !guard->isPresentationCurrent(stamp))
        return;
    if(!accepted) {
        m_overlays->showError(tr("Could not load folder: ") + path);
        return;
    }
    // Keep the source frame and mirror while the engine resolves the path.
    // Following commands wait until this first/last row or retry has landed.
    awaitLanding(DirectoryLanding{selectLast, origin, command});
    m_overlays->showMessageDirectory(QFileInfo(path).baseName());
}

void NavigationController::waitForSiblings(const RelativeCommand &command) {
    m_openIntent.commands.push_front(command);
    if(command.trace)
        command.trace->watchQueue();
    awaitLanding(SiblingWait{});
}

void NavigationController::executeDirectoryCommand(RelativeCommand command, bool forward, bool selectLast) {
    auto &listing = m_model->listing();
    if(listing.directoryPath().isEmpty() || m_state->viewMode.value() != MODE_DOCUMENT)
        return;
    const QPointer<NavigationController> guard(this);
    const auto stamp = presentationStamp();
    stopSlideshow();
    if(!guard || !guard->isPresentationCurrent(stamp))
        return;
    // Siblings arrive after rows. Keep this command at the head until their
    // snapshot can answer it, so subsequent image/jump/folder keys stay FIFO.
    if(!listing.siblingsKnown()) {
        waitForSiblings(command);
        return;
    }
    const QString adjacent = listing.adjacentDirectory(forward);
    if(adjacent.isEmpty())
        return;
    openAdjacentDirectory(adjacent, command, selectLast);
}

void NavigationController::executeCommand(RelativeCommand command) {
    // A deferred user action must still respect an edit/surface opened while
    // its listing was in flight, just as an immediate action does.
    if(navigationDenied())
        return;
    const QPointer<NavigationController> guard(this);
    const auto stamp = presentationStamp();
    const auto stillCurrent = [guard, stamp] {
        return guard && guard->isPresentationCurrent(stamp);
    };
    switch(command.action) {
    case RelativeAction::NextDirectory: executeDirectoryCommand(command, true, false); return;
    case RelativeAction::PrevDirectory: executeDirectoryCommand(command, false, false); return;
    case RelativeAction::PrevDirectoryLast: executeDirectoryCommand(command, false, true); return;
    case RelativeAction::FirstImage:
    case RelativeAction::LastImage:
        if(!m_model->listing().isEmpty()) {
            stopSlideshow();
            if(!stillCurrent())
                return;
            loadRow(command.action == RelativeAction::FirstImage ? 0 : m_model->listing().fileCount() - 1,
                    settings->usePreloader(), command.trace);
        }
        return;
    case RelativeAction::NextImage:
    case RelativeAction::PrevImage: break;
    }
    if(m_state->viewMode.value() == MODE_FOLDERVIEW)
        return;
    if(m_model->listing().isEmpty() && m_folderEndAction != FOLDER_END_GOTO_ADJACENT)
        return;
    stopSlideshow();
    if(!stillCurrent())
        return;
    const bool forward = command.action == RelativeAction::NextImage;
    if(m_state->shuffle) {
        loadRow(forward ? m_randomizer.next() : m_randomizer.prev(), false, command.trace);
        return;
    }
    const int newIndex = m_model->listing().indexOfFile(m_state->currentFilePath) + (forward ? 1 : -1);
    const auto decision = FolderEnd::decide(m_folderEndAction, newIndex, m_model->listing().fileCount());
    switch(decision.outcome) {
    case FolderEnd::Outcome::LoadIndex: loadRow(decision.index, settings->usePreloader(), command.trace); return;
    case FolderEnd::Outcome::EnterAdjacentFolder:
        command.action = forward ? RelativeAction::NextDirectory : RelativeAction::PrevDirectoryLast;
        executeDirectoryCommand(command, forward, !forward);
        return;
    case FolderEnd::Outcome::ReportBoundary: return;
    }
}

void NavigationController::nextDirectory() {
    submitCommand(RelativeAction::NextDirectory);
}

void NavigationController::prevDirectory(bool selectLast) {
    submitCommand(selectLast ? RelativeAction::PrevDirectoryLast : RelativeAction::PrevDirectory);
}

void NavigationController::prevDirectory() {
    prevDirectory(false);
}

void NavigationController::nextImage() {
    submitCommand(RelativeAction::NextImage);
}

void NavigationController::prevImage() {
    submitCommand(RelativeAction::PrevImage);
}

void NavigationController::nextImageSlideshow() {
    if(m_overlays->hasPendingSurface())
        return; // the clock tick is not user intent — denied silently
    if(navigationPending()) {
        // the tick's row is still landing: advancing by index now would read
        // the previous listing; keep the cadence and let the landing decide
        startSlideshowTimer();
        return;
    }
    if(m_model->listing().isEmpty() || m_state->viewMode.value() == MODE_FOLDERVIEW)
        return;
    if(m_state->shuffle) {
        if(!loadFileIndex(m_randomizer.next(), false, false))
            return;
    } else {
        int newIndex = m_model->listing().indexOfFile(m_state->currentFilePath) + 1;
        if(newIndex >= static_cast<int>(m_model->listing().fileCount())) {
            if(m_loopSlideshow) {
                newIndex = 0;
            } else {
                const QPointer<NavigationController> guard(this);
                const auto stamp = presentationStamp();
                stopSlideshow();
                if(guard && guard->isPresentationCurrent(stamp))
                    m_overlays->showMessage(tr("End of directory."));
                return;
            }
        }
        if(!loadFileIndex(newIndex, false, true))
            return;
    }
    startSlideshowTimer();
}

// arms the tick, replacing any pending one: startSlideshowTimer can run again
// before the previous tick fires (its own tail re-arms; a named-open landing
// re-arms), and two pending ticks would advance the show twice
void NavigationController::armSlideshowTick() {
    m_slideshowCall.cancel();
    m_slideshowCall = m_scheduler.after(m_slideshowIntervalMs, this, [this] {
        nextImageSlideshow();
    });
}

void NavigationController::startSlideshowTimer() {
    // Static images and known single-frame animations use the slideshow clock.
    // Multi-frame and unknown-count animations finish through playbackFinished().
    // The tick has already loaded the file, so the model holds it or it did
    // not decode; asking getImage() decoded a broken file a second time and
    // dereferenced the null. Nothing held plays nothing, so the clock keeps
    // the show moving past it, like a still image.
    auto img = m_model->cachedImage(m_state->currentFilePath);
    if(!img && m_model->loaderBusy()) {
        // still decoding: the type is not known yet, and guessing "still"
        // would cut an animation short. onModelItemReady / onLoadFailed arm.
        m_armClockOnReady = true;
        return;
    }
    m_armClockOnReady = false;
    if(!img || img->type() == STATIC) {
        armSlideshowTick();
    } else if(img->type() == ANIMATED) {
        auto anim = dynamic_cast<ImageAnimated *>(img.get());
        if(anim && anim->frameCount() == 1)
            armSlideshowTick();
    }
}

void NavigationController::jumpToFirst() {
    submitCommand(RelativeAction::FirstImage);
}

void NavigationController::jumpToLast() {
    submitCommand(RelativeAction::LastImage);
}

void NavigationController::onLoadingFailed(const QString &path) {
    const QPointer<NavigationController> guard(this);
    if(const auto *directory = std::get_if<DirectoryLanding>(&m_openIntent.landing);
       directory && directory->command.neighbours == RelativeCommand::Neighbours::Cached) {
        // The parent is not watched. Resolve the stale-neighbour recovery on
        // the engine too, with one fresh sibling snapshot per command. Keep
        // later keys queued behind this retry and retain the source frame.
        const auto retry = *directory;
        const auto stamp = presentationStamp();
        const bool reopened = m_model->setDirectory(retry.origin);
        if(!guard || !guard->isPresentationCurrent(stamp))
            return;
        if(reopened) {
            auto command = retry.command;
            command.neighbours = RelativeCommand::Neighbours::Refreshed;
            waitForSiblings(command);
            return;
        }
    }
    // Decide withdrawal before cancellation or notifying public state. A
    // replacement open from any of these boundaries owns its own landing.
    bool closeFrame = false;
    bool clearTarget = false;
    if(const auto *named = std::get_if<NamedOpen>(&m_openIntent.landing);
       named && QFileInfo(named->path).absolutePath() == path) {
        closeFrame = named->frameShown();
        clearTarget = m_state->currentFilePath.value() == named->path;
    }
    if(!retireIntent(Retirement::Cancelled))
        return;
    const auto stamp = clearTarget ? beginPresentation(QString(), false) : presentationStamp();
    const auto stillCurrent = [guard, stamp] {
        return guard && guard->isPresentationCurrent(stamp);
    };
    if(clearTarget) {
        m_state->currentFilePath = stamp.path;
        if(!stillCurrent())
            return;
        m_state->hasActiveImage = false;
        if(!stillCurrent())
            return;
    }
    m_state->directoryPath = m_model->listing().directoryPath();
    if(!stillCurrent())
        return;
    if(closeFrame) {
        m_view->closeImage();
        if(!stillCurrent())
            return;
    }
    m_overlays->showError(tr("Could not load folder: ") + path);
}

void NavigationController::onLoadFailed(const QString &path) {
    // upstream issue #505: a preload failing for a file the user is not
    // viewing used to surface "Load failed" over the image on screen —
    // noise from a file they never opened. Only the file the view actually
    // needs closed may announce its own failure; everything else is a debug
    // note (navigating to it retries the load and reports then).
    if(path != m_state->currentFilePath) {
        qDebug() << "Load failed (not on screen):" << path;
        return;
    }
    m_framePending = false;
    if(m_delivery)
        std::exchange(m_delivery, {})->finish(Diagnostics::Event::NavigationCancelled);
    const bool reveal = m_state->delayModel;
    const bool armClock = std::exchange(m_armClockOnReady, false);
    bool announce = true;
    if(auto *named = std::get_if<NamedOpen>(&m_openIntent.landing); named && path == named->path) {
        // The listing's verdict is the outcome; announce decode failure only
        // if that landing adopts the row rather than refusing the name.
        named->markLoadFailed();
        announce = false;
    }
    const QPointer<NavigationController> guard(this);
    const auto stamp = presentationStamp();
    const auto stillCurrent = [guard, stamp] {
        return guard && guard->isPresentationCurrent(stamp);
    };
    if(announce) {
        m_overlays->showMessage(tr("Load failed: ") + path);
        if(!stillCurrent())
            return;
    }
    m_view->closeImage();
    if(!stillCurrent())
        return;
    // The held-back window is revealed by the first frame OR its failure.
    if(reveal) {
        m_state->delayModel = false;
        if(!stillCurrent())
            return;
        m_host->showGui();
        if(!stillCurrent())
            return;
    }
    if(armClock && m_state->slideshow)
        startSlideshowTimer();
}

NavigationController::PresentationStamp NavigationController::presentationStamp() const {
    return {m_openIntent.generation, m_presentationRevision, m_state->currentFilePath.value()};
}

bool NavigationController::isPresentationCurrent(const PresentationStamp &stamp) const {
    return m_openIntent.generation == stamp.generation && m_presentationRevision == stamp.revision &&
           m_state->currentFilePath.value() == stamp.path;
}

NavigationController::PresentationStamp NavigationController::beginPresentation(const QString &path, bool pending,
                                                                                const TracePtr &trace) {
    if(auto previous = std::exchange(m_delivery, trace))
        previous->finish(Diagnostics::Event::NavigationSuperseded);
    if(m_delivery)
        m_delivery->watchDelivery();
    ++m_presentationRevision;
    m_framePending = pending;
    return {m_openIntent.generation, m_presentationRevision, path};
}

void NavigationController::onViewResult(const Image *image) {
    if(!m_delivery)
        return;
    if(!image)
        std::exchange(m_delivery, {})->finish(Diagnostics::Event::NavigationCancelled);
    else if(image->filePath() == m_state->currentFilePath)
        std::exchange(m_delivery, {})->finish(Diagnostics::Event::ViewDelivered, image->decodeJobId);
}

void NavigationController::publishPresentation(PresentationCommit commit) {
    const QPointer<NavigationController> guard(this);
    const auto stillCurrent = [guard, stamp = commit.stamp] {
        return guard && guard->isPresentationCurrent(stamp);
    };
    m_host->guiSetImage(std::move(commit.image));
    if(!stillCurrent())
        return;
    m_host->updateInfoString();
    if(!stillCurrent())
        return;
    publishPresentationEffects(commit, stillCurrent);
}

bool NavigationController::publishPresentationEffects(const PresentationCommit &commit,
                                                      const std::function<bool()> &stillCurrent) {
    if(commit.reveal) {
        m_state->delayModel = false;
        if(!stillCurrent())
            return false;
        m_host->showGui();
        if(!stillCurrent())
            return false;
    }
    if(commit.finishLoad) {
        m_model->unloadExcept(commit.stamp.path, settings->usePreloader());
        if(!stillCurrent())
            return false;
    }
    if(commit.armClock && m_state->slideshow) {
        startSlideshowTimer();
        if(!stillCurrent())
            return false;
    }
    // A scaled frame earns a full-resolution upgrade only after holding the
    // view for the dwell. A row change, including away-and-back to this path,
    // retires the old timer before it can submit unnecessary decode work.
    if(commit.scaled) {
        qCDebug(lcSchedNav) << "dwell scheduled" << commit.stamp.path << UpgradeDwellMs << "ms";
        m_scheduler.after(UpgradeDwellMs, this, [this, stamp = commit.stamp] {
            const bool holds = isPresentationCurrent(stamp);
            qCDebug(lcSchedNav) << "dwell fired" << stamp.path << (holds ? "upgrade" : "superseded");
            if(holds)
                m_model->upgradeToFull(stamp.path);
        });
    }
    return true;
}
void NavigationController::onModelItemReady(std::shared_ptr<Image> img, const QString &path, bool scaled) {
    if(path != m_state->currentFilePath)
        return;
    // Decide the transition before a display sink or property subscriber can
    // navigate again. Publication owns only these captured effects afterwards.
    if(auto *named = std::get_if<NamedOpen>(&m_openIntent.landing); named && path == named->path)
        named->markFrameShown();
    m_framePending = false;
    PresentationCommit commit{presentationStamp(), std::move(img)};
    commit.reveal = m_state->delayModel;
    commit.finishLoad = true;
    commit.armClock = std::exchange(m_armClockOnReady, false);
    commit.scaled = scaled;
    publishPresentation(std::move(commit));
}

void NavigationController::onModelItemUpdated(const QString &filePath) {
    if(filePath != m_state->currentFilePath)
        return;
    // A model update belongs to the current target; it does not itself move
    // that target or retire edit/save completions waiting on this same image.
    m_framePending = false;
    const auto stamp = presentationStamp();
    if(auto held = m_model->cachedImage(filePath)) {
        publishPresentation({stamp, std::move(held)});
        return;
    }
    m_framePending = true;
    const QPointer<NavigationController> guard(this);
    m_model->load(filePath, true);
    if(guard && guard->isPresentationCurrent(stamp))
        m_host->updateInfoString();
}

void NavigationController::onModelSortingChanged(SortingMode mode) {
    m_view->onSortingChanged(mode);
}

void NavigationController::reset() {
    if(retireIntent(Retirement::Cancelled))
        resetDirectory();
}

bool NavigationController::resetDirectory() {
    const auto stamp = beginPresentation(QString(), false);
    const QPointer<NavigationController> guard(this);
    const auto stillCurrent = [guard, stamp] {
        return guard && guard->isPresentationCurrent(stamp);
    };
    m_state->currentFilePath = stamp.path;
    if(!stillCurrent())
        return false;
    m_state->hasActiveImage = false;
    if(!stillCurrent())
        return false;
    m_model->setDirectory("");
    return stillCurrent();
}
