/*
 * Core's navigation, as an object: the path and index walk, the directory
 * boundary, the slideshow clock, the mode transitions, and the model
 * reactions that keep the current image pinned to the listing. Owns the
 * slideshow timer, the shuffle randomizer, the folder-end policy and the
 * loop flag; writes the navigation slice of State (currentFilePath,
 * directoryPath, viewMode, slideshow, shuffle, pendingListedToken,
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
#include <algorithm>
#include <utility>

#include "utils/folderend.h"
#include "utils/schedlog.h"

#include <QTimer>
#include <QFileInfo>

// How long a file must hold the view before its full-res upgrade starts. The
// dwell is the structural fix for flight-time upgrade zombies (see
// onModelItemReady): a flip inside the window means the upgrade never starts,
// rather than starting and being cancelled.
inline constexpr int UpgradeDwellMs = 400;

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
    if(m_state->shuffle) {
        m_overlays->showMessage(tr("Shuffle mode: OFF"));
    } else {
        syncRandomizer();
        m_overlays->showMessage(tr("Shuffle mode: ON"));
    }
    m_state->shuffle = !m_state->shuffle;
    m_host->updateInfoString();
}

void NavigationController::toggleSlideshow() {
    if(m_state->slideshow) {
        stopSlideshow();
        m_overlays->showMessage(tr("Slideshow: OFF"));

    } else {
        startSlideshow();
        m_overlays->showMessage(tr("Slideshow: ON"));
    }
}

void NavigationController::startSlideshow() {
    if(navigationDenied())
        return;
    if(!m_state->slideshow) {
        m_state->slideshow = true;
        enableDocumentView();
        startSlideshowTimer();
        m_host->updateInfoString();
    }
}

void NavigationController::stopSlideshow() {
    if(m_state->slideshow) {
        m_state->slideshow = false;
        m_armClockOnReady = false;
        m_slideshowCall.cancel();
        m_host->updateInfoString();
    }
}

void NavigationController::onPlaybackFinished() {
    if(m_state->slideshow) {
        nextImageSlideshow();
    }
}

void NavigationController::syncRandomizer() {
    if(m_model) {
        m_randomizer.setCount(m_model->listing().fileCount());
        m_randomizer.shuffle();
        m_randomizer.setCurrent(m_model->listing().indexOfFile(m_state->currentFilePath));
    }
}

void NavigationController::onModelLoaded() {
    m_thumbPanelPresenter.selectAndFocus(m_state->currentFilePath);
    m_folderViewPresenter.selectAndFocus(m_state->currentFilePath);
    if(m_state->shuffle)
        syncRandomizer();
}

void NavigationController::onDirectoryViewFileActivated(const QString &filePath) {
    // we aren`t using async load so it won't flicker with empty view
    enterMode(MODE_DOCUMENT);
    loadPath(filePath);
}

// the mode is Core's decision, recorded in state; the window subscribes and
// runs the view dance on change. The load-coupled surface cleanup (hiding the
// overlays for a newly loaded folder) lives at the load site, not in this
// transition.
void NavigationController::enterMode(ViewMode mode) {
    m_state->viewMode = mode;
    m_host->onViewModeChanged(mode);
}

void NavigationController::enableFolderView() {
    if(navigationDenied())
        return;
    if(m_state->viewMode.value() == MODE_FOLDERVIEW)
        return;
    stopSlideshow();
    enterMode(MODE_FOLDERVIEW);
}

void NavigationController::enableDocumentView() {
    if(navigationDenied())
        return;
    if(m_state->viewMode.value() == MODE_DOCUMENT)
        return;
    enterMode(MODE_DOCUMENT);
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
    if(listing.isEmpty()) {
        m_view->closeImage();
        m_state->hasActiveImage = false;
        m_state->currentFilePath = "";
    } else if(displaced != changes.displaced.cend()) {
        if(!displaced->newPath.isEmpty()) {
            loadFileIndex(listing.indexOfFile(displaced->newPath), false, settings->usePreloader());
        } else if(m_state->viewMode.value() == MODE_DOCUMENT) {
            const int candidate = std::min(displaced->oldIndex, int(listing.fileCount()) - 1);
            if(!loadFileIndex(candidate, true, settings->usePreloader()) && candidate > 0)
                loadFileIndex(candidate - 1, true, settings->usePreloader());
        } else {
            m_state->hasActiveImage = false;
            m_state->currentFilePath = "";
        }
    } else if(changes.hasAdditions && listing.fileCount() == 1 && previousPath.isEmpty()) {
        loadFileIndex(0, false, settings->usePreloader());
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
    QString target = path;
    if(target.startsWith("file://", Qt::CaseInsensitive))
        target.remove(0, 7);

    stopSlideshow();
    m_state->delayModel = false;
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
        // delayModel now means exactly one thing: the GUI is still hidden and
        // the first ready item must raise it. It no longer defers the listing
        // — the open target below arms to the landing instead of racing it
        m_state->delayModel = (m_model->listing().directoryPath() != dir);
    } else {
        m_overlays->showError(tr("Could not open target: ") + target);
        qDebug() << "Could not open target: " << target;
        return false;
    }
    if(!setDirectory(dir, fileInfo.isFile() ? fileInfo.absoluteFilePath() : QString()))
        return false;

    // load file / folderview
    if(fileInfo.isFile()) {
        // membership is the listing's decision alone, and the named file is
        // part of it: the engine lists it past the extension whitelist when
        // its head is an image (scan.rs), and a file it does not admit is not
        // openable. No local insert (forceInsert retired 2026-11 — the mirror
        // has no writers besides the apply target), and no read on this thread
        enterMode(MODE_DOCUMENT);
        int index = m_model->listing().indexOfFile(fileInfo.absoluteFilePath());
        if(index != -1)
            return loadFileIndex(index, false, settings->usePreloader());
        // cold open: this directory's listing has not landed yet (or has not
        // started). The named file's first frame no longer waits for it: the
        // decode starts now, concurrently with the engine's scan, and the
        // landing below adopts it as a row or retires it with a verdict.
        // Membership is still the listing's decision — the engine applies it,
        // never this thread — so the frame may be shown for a file the
        // landing then refuses, and the refusal withdraws it.
        const QString filePath = fileInfo.absoluteFilePath();
        m_namedOpenFile = filePath;
        m_namedFrameShown = false;
        m_namedLoadFailed = false;
        m_state->currentFilePath = filePath;
        m_framePending = true;
        m_model->loadNamed(filePath);
        m_state->pendingListedToken = m_model->listing().whenListed(dir, [this, filePath] {
            m_state->pendingListedToken = 0;
            if(filePath != m_state->currentFilePath) {
                // a later choice of file or open owns the screen now; this
                // landing is not that open's to act on. (A duplicate arm for
                // the same open still matches currentFilePath, and adopting
                // twice is harmless bookkeeping.)
                m_model->discardNamed(filePath);
                return;
            }
            int idx = m_model->listing().indexOfFile(filePath);
            if(idx != -1) {
                // adopted: the row exists now. The first frame was submitted
                // at the open, so nothing is loaded again here — only what
                // needed row identity happens: the neighbor the open would
                // have preloaded, and a failure that waited for the verdict.
                m_thumbPanelPresenter.selectAndFocus(filePath);
                m_folderViewPresenter.selectAndFocus(filePath);
                m_host->updateInfoString();
                if(!m_namedLoadFailed && settings->usePreloader()) {
                    const QString next = m_model->listing().nextOfFile(filePath);
                    if(!next.isEmpty())
                        m_model->preload(next);
                }
                if(m_namedFrameShown && m_model->scaledCacheHolds(filePath)) {
                    // the frame arrived before this landing, so the dwell its
                    // display scheduled may have fired while the file was not
                    // yet a row and been refused; re-arm it now that the row
                    // exists (a landing under the dwell leaves two timers, and
                    // the second one refuses harmlessly)
                    m_scheduler.after(UpgradeDwellMs, this, [this, filePath] {
                        if(m_state->currentFilePath == filePath)
                            m_model->upgradeToFull(filePath);
                    });
                }
                if(m_namedLoadFailed)
                    m_overlays->showMessage(tr("Load failed: ") + filePath);
                // the markers fall BEFORE the queue drains: a queued step asks
                // the same question again and must now see the landed row
                m_namedOpenFile.clear();
                m_namedFrameShown = false;
                m_namedLoadFailed = false;
                runDeferredRowCommands();
            } else {
                // refused: the engine's membership rule decided, and a frame
                // or delivery this open started is not a row. Retire it, and
                // say why the path is not openable.
                m_model->discardNamed(filePath);
                if(m_namedFrameShown) {
                    m_view->closeImage();
                    m_state->hasActiveImage = false;
                }
                m_state->currentFilePath = "";
                m_framePending = false;
                if(m_state->delayModel) {
                    m_host->showGui();
                    m_state->delayModel = false;
                }
                const QFileInfo info(filePath);
                if(info.isDir())
                    m_overlays->showError(tr("This is now a folder: ") + filePath);
                else if(!info.exists())
                    m_overlays->showError(tr("No longer exists: ") + filePath);
                else
                    m_overlays->showError(tr("Not in this folder's listing: ") + filePath);
                m_namedOpenFile.clear();
                m_namedFrameShown = false;
                m_namedLoadFailed = false;
                m_deferredRowCommands.clear(); // a refused name has no rows to step
            }
        });
        return true;
    } else {
        enterMode(MODE_FOLDERVIEW);
        return true;
    }
}

bool NavigationController::setDirectory(const QString &path, const QString &named) {
    // The same folder is reopened too when the user names a file its listing
    // does not hold: only an open carries `named` to the engine, and without
    // one the armed open would wait for a landing that never comes (or
    // misreport a renamed image as not in the listing).
    const bool namedUnlisted = !named.isEmpty() && m_model->listing().indexOfFile(named) == -1;
    if(m_model->listing().directoryPath() != path || namedUnlisted) {
        this->reset();
        if(!m_model->setDirectory(path, named)) {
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
    }
    return true;
}

bool NavigationController::loadFileIndex(int index, bool async, bool preload) {
    if(!m_model)
        return false;
    // an explicit choice of file outranks the deferred folder-boundary load
    if(m_state->pendingListedToken) {
        m_model->listing().cancelListed(m_state->pendingListedToken);
        m_state->pendingListedToken = 0;
    }
    auto entry = m_model->listing().fileEntryAt(index);
    if(entry.path.isEmpty())
        return false;
    // direction-aware preload: decode only the side of travel
    int oldIndex = m_model->listing().indexOfFile(m_state->currentFilePath);
    bool movingForward = (oldIndex == -1) ? true : (index >= oldIndex);
    m_state->currentFilePath = entry.path;
    m_model->unloadExcept(entry.path, preload);
    // the flip window: the stop point promotes over everything the flight
    // left queued, the direction neighbor survives, the rest dies — a
    // queued job has not started, so dropping it costs nothing decoded. A
    // cached or edited file is shown at once; anything else arrives as
    // imageReady from the pool. `async` used to choose a synchronous
    // full-resolution decode on the UI thread instead, and every open from
    // the command line, every slideshow tick and every rename follow took it.
    Q_UNUSED(async)
    // set before the call: a cached file delivers inside it and clears this
    m_framePending = true;
    m_model->loadFocused(entry.path, movingForward, preload);
    m_thumbPanelPresenter.selectAndFocus(entry.path);
    m_folderViewPresenter.selectAndFocus(entry.path);
    m_host->updateInfoString();
    return true;
}

void NavigationController::loadParentDir() {
    if(navigationDenied())
        return;
    if(m_model->listing().directoryPath().isEmpty() || m_state->viewMode.value() != MODE_FOLDERVIEW)
        return;
    stopSlideshow();
    QFileInfo currentDir(m_model->listing().directoryPath());
    QFileInfo parentDir(currentDir.absolutePath());
    if(parentDir.exists() && parentDir.isReadable())
        loadPath(parentDir.absoluteFilePath());
    m_folderViewPresenter.selectAndFocus(currentDir.absoluteFilePath());
}

// The neighbours are read after the listing (watcher.rs siblings_and_report):
// a folder key that arrives first waits for them instead of reporting a
// boundary that is not there. The wait holds the token a deferred folder load
// holds, so an explicit choice of file, or another open, cancels it.
bool NavigationController::awaitSiblings(std::function<void()> retry) {
    auto &listing = m_model->listing();
    if(listing.siblingsKnown())
        return false;
    if(m_state->pendingListedToken)
        listing.cancelListed(m_state->pendingListedToken);
    m_state->pendingListedToken = listing.whenSiblingsKnown([this, retry = std::move(retry)] {
        m_state->pendingListedToken = 0;
        retry();
    });
    return true;
}

void NavigationController::deferRowCommand(std::function<void()> command) {
    m_deferredRowCommands.push_back(std::move(command));
}

// The neighbours are the engine's open-time capture: watcher.rs reads the
// parent once per open and does not watch it, so a folder renamed or deleted
// since this folder opened keeps being offered until the folder is opened
// again — and the re-open IS the recompute. Armed before the refresh, cleared
// once the retried command has run: its outcome (a landing, a boundary, or
// setDirectory's reset and error) is the chain's end, and a second unusable
// answer must report rather than loop. reset also clears the arm, so a
// superseding open or a canceled wait cannot leave later commands without the
// recompute they were promised.
void NavigationController::refreshNeighboursAndRetry(std::function<void()> command) {
    if(m_neighbourRefreshArmed)
        return;
    m_neighbourRefreshArmed = true;
    // the model call, not this->setDirectory: the wrapper no-ops on the folder
    // already shown, and a refresh must not reset the folder the user is in.
    // A named open still landing keeps its name listed through the re-open.
    if(!m_model->setDirectory(m_model->listing().directoryPath(), m_namedOpenFile)) {
        m_neighbourRefreshArmed = false;
        m_overlays->showError(tr("Could not load folder: ") + m_model->listing().directoryPath());
        return;
    }
    awaitSiblings([this, command = std::move(command)]() mutable {
        command();
        m_neighbourRefreshArmed = false;
    });
}

void NavigationController::runDeferredRowCommands() {
    // what is queued at adoption is due now, in arrival order; a command that
    // opens another directory starts its own window, and anything it queues
    // belongs to that landing, not this one
    auto due = std::move(m_deferredRowCommands);
    m_deferredRowCommands.clear();
    for(auto &command : due)
        command();
}

void NavigationController::nextDirectory() {
    if(navigationDenied())
        return;
    if(m_model->listing().directoryPath().isEmpty() || m_state->viewMode.value() != MODE_DOCUMENT)
        return;
    stopSlideshow();
    if(awaitSiblings([this] {
           nextDirectory();
       }))
        return;
    QString next = m_model->listing().adjacentDirectory(true);
    if(next.isEmpty()) {
        return;
    }
    // the neighbour was captured when this folder opened, and the parent is
    // not watched: a folder renamed or deleted since then keeps being offered,
    // and the open that answers it fails at the synchronous usability check.
    // One recompute per command: the refresh re-opens this folder (the engine
    // reads the neighbours once per open) and runs the command again against
    // the fresh answer; a second unusable answer falls through to
    // setDirectory, whose reset and error end the chain.
    if(!m_neighbourRefreshArmed && !DirectoryManager::directoryUsable(next)) {
        refreshNeighboursAndRetry([this] {
            nextDirectory();
        });
        return;
    }
    if(!setDirectory(next))
        return;
    m_overlays->showMessageDirectory(QFileInfo(next).baseName());
    // the new folder's listing is in flight; loading index 0 here would show a
    // file of the folder we just left — defer until it lands
    m_state->pendingListedToken = m_model->listing().whenListed(next, [this] {
        if(m_model->listing().fileCount())
            loadFileIndex(0, false, true);
    });
}

void NavigationController::prevDirectory(bool selectLast) {
    if(navigationDenied())
        return;
    if(m_model->listing().directoryPath().isEmpty() || m_state->viewMode.value() != MODE_DOCUMENT)
        return;
    if(awaitSiblings([this, selectLast] {
           prevDirectory(selectLast);
       }))
        return;
    QString prev = m_model->listing().adjacentDirectory(false);
    if(prev.isEmpty()) {
        return;
    }
    // the same one-recompute rule as nextDirectory, preserving selectLast
    if(!m_neighbourRefreshArmed && !DirectoryManager::directoryUsable(prev)) {
        refreshNeighboursAndRetry([this, selectLast] {
            prevDirectory(selectLast);
        });
        return;
    }
    if(!setDirectory(prev))
        return;
    m_overlays->showMessageDirectory(QFileInfo(prev).baseName());
    m_state->pendingListedToken = m_model->listing().whenListed(prev, [this, selectLast] {
        if(m_model->listing().fileCount())
            loadFileIndex(selectLast ? static_cast<int>(m_model->listing().fileCount()) - 1 : 0, false, true);
    });
}

void NavigationController::prevDirectory() {
    if(navigationDenied())
        return;
    prevDirectory(false);
}

void NavigationController::nextImage() {
    if(navigationDenied())
        return;
    if(m_state->viewMode.value() == MODE_FOLDERVIEW)
        return;
    if(!m_namedOpenFile.isEmpty()) {
        // steps by listing row, and the named row has not landed: run in
        // order at adoption; a refusal retires it
        deferRowCommand([this] {
            nextImage();
        });
        return;
    }
    if(m_model->listing().isEmpty() && m_folderEndAction != FOLDER_END_GOTO_ADJACENT)
        return;
    stopSlideshow();
    if(m_state->shuffle) {
        loadFileIndex(m_randomizer.next(), true, false);
        return;
    }
    int newIndex = m_model->listing().indexOfFile(m_state->currentFilePath) + 1;
    auto decision = FolderEnd::decide(m_folderEndAction, newIndex, m_model->listing().fileCount());
    switch(decision.outcome) {
    case FolderEnd::Outcome::LoadIndex: loadFileIndex(decision.index, true, settings->usePreloader()); return;
    case FolderEnd::Outcome::EnterAdjacentFolder: nextDirectory(); return;
    case FolderEnd::Outcome::ReportBoundary:
        if(!m_model->loaderBusy())
            return;
    }
}

void NavigationController::prevImage() {
    if(navigationDenied())
        return;
    if(m_state->viewMode.value() == MODE_FOLDERVIEW)
        return;
    if(!m_namedOpenFile.isEmpty()) {
        // same rule as nextImage: the row decides the step, and it has not landed
        deferRowCommand([this] {
            prevImage();
        });
        return;
    }
    if(m_model->listing().isEmpty() && m_folderEndAction != FOLDER_END_GOTO_ADJACENT)
        return;
    stopSlideshow();
    if(m_state->shuffle) {
        loadFileIndex(m_randomizer.prev(), true, false);
        return;
    }

    int newIndex = m_model->listing().indexOfFile(m_state->currentFilePath) - 1;
    auto decision = FolderEnd::decide(m_folderEndAction, newIndex, m_model->listing().fileCount());
    switch(decision.outcome) {
    case FolderEnd::Outcome::LoadIndex: loadFileIndex(decision.index, true, settings->usePreloader()); return;
    case FolderEnd::Outcome::EnterAdjacentFolder: prevDirectory(true); return;
    case FolderEnd::Outcome::ReportBoundary:
        if(!m_model->loaderBusy())
            return;
    }
}

void NavigationController::nextImageSlideshow() {
    if(m_overlays->hasPendingSurface())
        return; // the clock tick is not user intent — denied silently
    if(!m_namedOpenFile.isEmpty() && m_namedOpenFile == m_state->currentFilePath.value()) {
        // the tick's row is still landing: advancing by index now would read
        // the previous listing; keep the cadence and let the landing decide
        startSlideshowTimer();
        return;
    }
    if(m_model->listing().isEmpty() || m_state->viewMode.value() == MODE_FOLDERVIEW)
        return;
    if(m_state->shuffle) {
        loadFileIndex(m_randomizer.next(), false, false);
    } else {
        int newIndex = m_model->listing().indexOfFile(m_state->currentFilePath) + 1;
        if(newIndex >= static_cast<int>(m_model->listing().fileCount())) {
            if(m_loopSlideshow) {
                newIndex = 0;
            } else {
                stopSlideshow();
                m_overlays->showMessage(tr("End of directory."));
                return;
            }
        }
        loadFileIndex(newIndex, false, true);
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
    // start timer only for static images or single frame gifs
    // for proper gifs and video we get a playbackFinished() signal.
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
        if(anim && anim->frameCount() <= 1)
            armSlideshowTick();
    }
}

void NavigationController::jumpToFirst() {
    if(navigationDenied())
        return;
    if(!m_namedOpenFile.isEmpty()) {
        deferRowCommand([this] {
            jumpToFirst();
        });
        return;
    }
    if(m_model->listing().isEmpty())
        return;
    stopSlideshow();
    loadFileIndex(0, true, settings->usePreloader());
}

void NavigationController::jumpToLast() {
    if(navigationDenied())
        return;
    if(!m_namedOpenFile.isEmpty()) {
        deferRowCommand([this] {
            jumpToLast();
        });
        return;
    }
    if(m_model->listing().isEmpty())
        return;
    stopSlideshow();
    loadFileIndex(m_model->listing().fileCount() - 1, true, settings->usePreloader());
}

void NavigationController::onLoadingFailed(const QString &path) {
    // The engine's own open failed after the synchronous checks passed — the
    // same vanished path / permission change the error names. If a named open
    // was waiting on it, no landing will ever adopt the name: retire the
    // provisional frame now, so no image outlives undeniable failure to list
    // its folder, and leave the state exactly where the old open left it.
    if(!m_namedOpenFile.isEmpty() && QFileInfo(m_namedOpenFile).absolutePath() == path) {
        const QString named = m_namedOpenFile;
        m_namedOpenFile.clear();
        m_namedLoadFailed = false;
        m_deferredRowCommands.clear(); // no landing will carry these
        m_model->discardNamed(named);
        if(m_namedFrameShown) {
            m_view->closeImage();
        }
        m_namedFrameShown = false;
        if(m_state->currentFilePath.value() == named) {
            m_state->currentFilePath = "";
            m_state->hasActiveImage = false;
            m_framePending = false;
        }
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
    if(path == m_namedOpenFile) {
        // a named open still waiting for its landing: the listing's verdict
        // is the outcome (a refusal explains itself there), so the failure is
        // recorded and announced only if the landing adopts the row
        m_namedLoadFailed = true;
    } else {
        m_overlays->showMessage(tr("Load failed: ") + path);
    }
    m_view->closeImage(); // the seam, not the window: headless Core lands here too
    // the held-back window is revealed by the first frame OR its failure: a
    // cold open of a broken file must show the window with the error in it
    if(m_state->delayModel) {
        m_host->showGui();
        m_state->delayModel = false;
    }
    // a broken slideshow stop plays nothing: the clock moves past it
    if(m_armClockOnReady && m_state->slideshow)
        startSlideshowTimer();
}

void NavigationController::onModelItemReady(std::shared_ptr<Image> img, const QString &path, bool scaled) {
    if(path == m_state->currentFilePath) {
        if(path == m_namedOpenFile)
            m_namedFrameShown = true; // a refusal must withdraw this frame
        m_framePending = false;
        m_host->guiSetImage(img);
        m_host->updateInfoString();
        if(m_state->delayModel) {
            m_host->showGui();
            m_state->delayModel = false;
        }
        m_model->unloadExcept(m_state->currentFilePath, settings->usePreloader());
        if(m_armClockOnReady && m_state->slideshow)
            startSlideshowTimer();
        // two-tier: a scaled image on screen schedules the full-res upgrade —
        // but only after the file has held the view for the dwell. Starting it
        // immediately made every intermediate file of a flight queue an
        // upgrade the next flip renders stale: measured at 5-19 zombies per
        // flight, each burning 150-250ms of decode on exactly the cores the
        // flight's own decodes need (flipbench on taskset-constrained cores,
        // 2026-11-19 — per-flip display latency ran to ~1s at 2 cores). The
        // timer's currency check makes a superseded file drop out without
        // ever starting a decode; at rest the dwell is the only cost, and it
        // is invisible behind the tier-1 image already on screen.
        if(scaled) {
            qCDebug(lcSchedNav) << "dwell scheduled" << path << UpgradeDwellMs << "ms";
            m_scheduler.after(UpgradeDwellMs, this, [this, path] {
                const bool holds = m_state->currentFilePath == path;
                qCDebug(lcSchedNav) << "dwell fired" << path << (holds ? "upgrade" : "superseded");
                if(holds)
                    m_model->upgradeToFull(path);
            });
        }
    }
}

void NavigationController::onModelItemUpdated(const QString &filePath) {
    if(filePath == m_state->currentFilePath) {
        // the held image (a fresh draft, or the cached original) is shown at
        // once; nothing held (a discard dropped the cache) arrives from the pool
        if(auto held = m_model->cachedImage(filePath)) {
            m_framePending = false;
            m_host->guiSetImage(held);
        } else {
            m_framePending = true;
            m_model->load(filePath, true);
        }
        m_host->updateInfoString();
    }
}

void NavigationController::onModelSortingChanged(SortingMode mode) {
    m_view->onSortingChanged(mode);
}

void NavigationController::reset() {
    m_framePending = false;
    m_namedOpenFile.clear();
    m_namedFrameShown = false;
    m_namedLoadFailed = false;
    // a superseding open retires row steps that were waiting on the old landing
    m_deferredRowCommands.clear();
    m_neighbourRefreshArmed = false;
    m_state->hasActiveImage = false;
    m_state->currentFilePath = "";
    if(m_state->pendingListedToken) {
        m_model->listing().cancelListed(m_state->pendingListedToken);
        m_state->pendingListedToken = 0;
    }
    m_model->setDirectory("");
}
