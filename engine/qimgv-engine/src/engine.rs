use std::collections::HashSet;
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, RwLock, RwLockReadGuard, RwLockWriteGuard};
use std::thread;
use std::time::Instant;

use crossbeam_channel::{Receiver, Sender, unbounded};

use crate::error::EngineError;
use crate::filter::NameFilter;
use crate::logging::DeferPanic;
use crate::model::DirectoryState;
use crate::protocol::{ScanJob, ScanKind, WatchCmd, WatchMessage};
use crate::scan::ScanOptions;
use crate::sort::SortMode;
use crate::watcher;
#[cfg(any(target_os = "linux", windows))]
use crate::watcher::WatcherHandle;

/// Called (from an engine thread) after an event was queued. The FFI layer
/// supplies an eventfd writer; tests supply a channel send. Foreign code may
/// panic — it is caught and ignored.
pub type Notify = Arc<dyn Fn() + Send + Sync>;

/// What `Command::Open`'s target turned out to be, decided by one stat on
/// the engine's own thread — never the caller's (see DEVELOPING.md: only the
/// owners touch the file system). A directory opens as itself; a file opens
/// its parent, named, so the listing admits it past the whitelist and the
/// hidden rule even though its own extension or dot-name would otherwise
/// exclude it. Anything else — a missing path, a dangling link, a device or
/// a socket — is not open-able.
enum Target {
    Dir(PathBuf),
    File { dir: PathBuf, file: PathBuf },
}

/// The one stat `Command::Open` costs. Symlinks are followed (`fs::metadata`),
/// so a link to a directory opens as that directory and a link to a file
/// opens that file's real parent.
fn resolve(target: &Path) -> Result<Target, EngineError> {
    let meta = std::fs::metadata(target).map_err(|source| EngineError::Io {
        path: target.to_path_buf(),
        source,
    })?;
    if meta.is_dir() {
        Ok(Target::Dir(target.to_path_buf()))
    } else if meta.is_file() {
        let dir = target
            .parent()
            .map(Path::to_path_buf)
            .unwrap_or_else(|| target.to_path_buf());
        Ok(Target::File {
            dir,
            file: target.to_path_buf(),
        })
    } else {
        Err(EngineError::Io {
            path: target.to_path_buf(),
            source: std::io::Error::other("neither a file nor a directory"),
        })
    }
}

#[derive(Debug, Clone)]
pub enum Command {
    /// Opens what `target` names. The engine resolves it on its own thread
    /// (`resolve`): a directory opens as itself; a file opens its parent with
    /// itself named; anything else answers `OpenFailed` with the reason. No
    /// snapshot is published for a failed open — the mirror keeps the
    /// previous directory's listing, exactly as "didn't open, didn't move"
    /// promises. `sort` is applied atomically with the scan (one DirListed
    /// event) — passing it separately would emit a stale resort event for
    /// the *previous* directory's state. `epoch` identifies the request
    /// (allocated by the caller via `next_epoch`).
    Open {
        target: PathBuf,
        sort: Option<SortMode>,
        epoch: u64,
    },
    SetSort(SortMode),
    /// Stops watching the current directory (listing reset on the C++ side).
    StopWatch,
    /// Re-read the folder of the current request. Raised by the engine itself when
    /// the kernel queue overflowed or the watched folder vanished, and by a scan
    /// that was interrupted mid-flight; addressable from a test for the same reason
    /// it is needed in production: both are "the answer I have is not stable".
    Rescan(PathBuf),
    Shutdown,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum WatchChangeKind {
    Added,
    Modified,
    Removed,
    /// One entry, a new path: `path`/`name`/`size`/`mtime_ms`/`index` describe
    /// what it is now and `from` is what it was. A consumer that knows only
    /// `path` would treat this as an add and leave the old row behind, which is
    /// why the old path rides in the kind rather than in a caller's memory of
    /// the previous event.
    Renamed {
        from: String,
    },
}

#[derive(Debug)]
pub enum Event {
    /// Directory listing replaced. Rows are new, gone or changed.
    DirListed {
        dir: PathBuf,
        epoch: u64,
        revision: u64,
        scan_ms: u64,
        metadata_ms: u64,
        install_ms: u64,
        published: Instant,
    },
    /// A sort committed within the installed session.
    SortChanged {
        dir: PathBuf,
        epoch: u64,
        revision: u64,
    },
    /// The installed folder's neighbours were read and published: only the
    /// export's sibling fields changed.
    SiblingsListed {
        dir: PathBuf,
        epoch: u64,
        revision: u64,
    },
    OpenFailed {
        dir: PathBuf,
        error: Arc<EngineError>,
        epoch: u64,
    },
    /// Diagnostic record of a committed watcher change. Its index belongs to
    /// this commit only; snapshot readers use it solely as a wake.
    Mutated {
        /// This engine's own count of the mutations it has emitted, starting at
        /// 1. Crosses the ABI as `qimgv_event.seq`.
        seq: u64,
        /// The listing version after this change. Crosses the ABI as
        /// `qimgv_event.revision`.
        revision: u64,
        kind: WatchChangeKind,
        path: String,
        is_dir: bool,
        size: u64,
        mtime_ms: i64,
        index: u32,
        epoch: u64,
    },
}

#[derive(Clone)]
pub struct EngineConfig {
    pub show_hidden: Arc<AtomicBool>,
    pub filter: NameFilter,
    pub initial_sort: SortMode,
}

/// The current open request and the newest scan that may answer it.
struct ListingRequest {
    dir: PathBuf,
    epoch: u64,
    pending: Option<(u64, ScanKind)>,
    /// The file the open named, wire form (see scan::wire_path) — carried
    /// through to DirectoryState::install so a rescan of this same request
    /// still reports the name the session opened with.
    named: Option<String>,
}

impl ListingRequest {
    fn scan(&mut self, next: &mut u64, kind: ScanKind, install: bool) -> WatchCmd {
        *next += 1;
        self.pending = Some((*next, kind));
        log::debug!(target: "qimgv_engine::scan",
            "scan requested epoch={} dispatch={next} kind={kind:?} dir={}",
            self.epoch,
            self.dir.display()
        );
        WatchCmd::Enumerate {
            job: ScanJob {
                kind,
                epoch: self.epoch,
                dispatch: *next,
                path: self.dir.clone(),
            },
            install,
        }
    }

    fn refresh(&mut self, next: &mut u64) -> WatchCmd {
        // A replacement baseline still owes the first publication its siblings.
        let kind = match self.pending {
            Some((_, ScanKind::Open { .. })) => ScanKind::Open {
                defer_metadata: false,
            },
            _ => ScanKind::Reconcile,
        };
        self.scan(next, kind, false)
    }
}

pub struct Engine {
    cmd_tx: Sender<Command>,
    events: Receiver<Event>,
    loop_join: Option<thread::JoinHandle<()>>,
    show_hidden: Arc<AtomicBool>,
    epoch: Arc<AtomicU64>,
    state: Arc<RwLock<DirectoryState>>,
}

fn state_write(lock: &RwLock<DirectoryState>) -> RwLockWriteGuard<'_, DirectoryState> {
    match lock.write() {
        Ok(g) => g,
        Err(poisoned) => poisoned.into_inner(),
    }
}

fn fire_notify(notify: &Notify) {
    let _ = catch_unwind(AssertUnwindSafe(|| notify()));
}

impl Engine {
    /// Starts the engine loop thread and the platform watcher thread (inotify
    /// on Linux, ReadDirectoryChangesW on Windows). Enumeration runs on the
    /// watcher thread itself; there is no scan worker pool.
    /// Dropping the returned handle shuts everything
    /// down (command channel closes → loop breaks → job channel closes →
    /// workers exit; watcher is joined explicitly).
    pub fn spawn(cfg: EngineConfig, notify: Notify) -> Engine {
        Self::start(cfg, notify, false)
    }

    /// Name-ordered opens may omit file attributes. Use EntryData::metadata
    /// to distinguish an unmeasured file from a real (size, timestamp) pair.
    pub fn spawn_for_navigation(cfg: EngineConfig, notify: Notify) -> Engine {
        Self::start(cfg, notify, true)
    }

    fn start(cfg: EngineConfig, notify: Notify, navigation: bool) -> Engine {
        crate::logging::install();
        log::debug!(
            "engine starting navigation={navigation} sort={:?}",
            cfg.initial_sort
        );
        let (cmd_tx, cmd_rx) = unbounded();
        let (ev_tx, ev_rx) = unbounded::<Event>();
        let state = Arc::new(RwLock::new(DirectoryState::new(cfg.initial_sort)));
        let epoch = Arc::new(AtomicU64::new(0));
        let epoch_shared = Arc::clone(&epoch);
        let show_hidden = cfg.show_hidden;
        let filter = cfg.filter;
        let overrides: Arc<Mutex<HashSet<PathBuf>>> = Arc::new(Mutex::new(HashSet::new()));

        #[cfg(any(target_os = "linux", windows))]
        let (watcher, watch_ev_rx) = {
            let options = ScanOptions {
                show_hidden: Arc::clone(&show_hidden),
                filter: filter.clone(),
                overrides: Arc::clone(&overrides),
            };
            let (handle, rx) = WatcherHandle::spawn(options);
            (Some(handle), rx)
        };
        #[cfg(not(any(target_os = "linux", windows)))]
        let watch_ev_rx: Receiver<WatchMessage> = crossbeam_channel::never();

        let loop_join = {
            let state = Arc::clone(&state);
            let show_hidden = Arc::clone(&show_hidden);
            let overrides = Arc::clone(&overrides);
            let filter = filter.clone();
            let cmd_tx_for_loop = cmd_tx.clone();
            thread::spawn(move || {
                let mut listing: Option<ListingRequest> = None;
                let mut requested_sort = cfg.initial_sort;
                // only this thread dispatches scans, so the number needs no atomic
                let mut next_dispatch: u64 = 0;
                // Ordinal of the mutations this engine has emitted. Assigned at
                // birth, before the event can be dropped or truncated by anyone:
                // a number printed by the engine and a number printed by the C++
                // mirror identify the same event, which is what makes the two
                // halves of a trace comparable when one of them is missing a line.
                let mut next_mutation: u64 = 0;
                loop {
                    crossbeam_channel::select! {
                        recv(cmd_rx) -> cmd => {
                            match cmd {
                                Err(_) | Ok(Command::Shutdown) => break,
                                Ok(Command::Open { target, sort, epoch: e }) => {
                                    // The one stat this request costs, on this
                                    // thread — never the caller's (DEVELOPING.md:
                                    // only the owners touch the file system).
                                    let (dir, named) = match resolve(&target) {
                                        Ok(Target::Dir(dir)) => (dir, None),
                                        Ok(Target::File { dir, file }) => {
                                            (dir, Some(file))
                                        }
                                        Err(err) => {
                                            log::warn!("open failed epoch={e}: {err}");
                                            let _ = ev_tx.send(Event::OpenFailed {
                                                dir: target,
                                                error: Arc::new(err),
                                                epoch: e,
                                            });
                                            fire_notify(&notify);
                                            continue;
                                        }
                                    };
                                    // wire form carried to DirectoryState::install below;
                                    // cloned before `named` is consumed into overrides
                                    let named_wire = named.as_deref().map(crate::scan::wire_path);
                                    // set before the scan is dispatched: the scan
                                    // that answers this open must already see it
                                    {
                                        let mut ov = overrides.lock().unwrap_or_else(|p| p.into_inner());
                                        ov.clear();
                                        ov.extend(named);
                                    }
                                    requested_sort = sort.unwrap_or(requested_sort);
                                    let mut req = ListingRequest {
                                        dir: dir.clone(),
                                        epoch: e,
                                        pending: None,
                                        named: named_wire,
                                    };
                                    #[cfg(any(target_os = "linux", windows))]
                                    {
                                        let defer_metadata =
                                            navigation && !cfg!(windows) && !requested_sort.needs_metadata();
                                        if let Some(w) = &watcher {
                                            w.send(req.scan(
                                                &mut next_dispatch,
                                                ScanKind::Open { defer_metadata },
                                                true,
                                            ));
                                        }
                                    }
                                    listing = Some(req);
                                }
                                Ok(Command::Rescan(dir)) => {
                                    #[cfg(any(target_os = "linux", windows))]
                                    if let Some(req) = &mut listing
                                        && req.dir == dir
                                        && let Some(w) = &watcher
                                    {
                                        w.send(req.refresh(&mut next_dispatch));
                                    }
                                }
                                Ok(Command::SetSort(mode)) => {
                                    requested_sort = mode;
                                    let Some(req) = &mut listing else { continue };
                                    #[cfg(any(target_os = "linux", windows))]
                                    {
                                        let Some(w) = &watcher else { continue };
                                        match req.pending {
                                            Some((_, ScanKind::Open { defer_metadata: true })) if mode.needs_metadata() => {
                                                w.send(req.refresh(&mut next_dispatch));
                                                continue;
                                            }
                                            Some((_, ScanKind::Sort)) if !mode.needs_metadata() => {
                                                // This read was solely for the abandoned sort. A
                                                // reconciliation, by contrast, must still be installed.
                                                req.pending = None;
                                            }
                                            Some(_) => continue, // the pending scan applies the latest order
                                            None => {}
                                        }
                                        let _defer = DeferPanic::before_lock();
                                        let mut st = state_write(&state);
                                        if st.session() != req.epoch {
                                            continue;
                                        }
                                        if st.needs_scan_for(mode) {
                                            drop(st);
                                            drop(_defer);
                                            w.send(req.scan(&mut next_dispatch, ScanKind::Sort, false));
                                        } else if st.resort(mode) {
                                            let revision = st.revision();
                                            drop(st);
                                            drop(_defer);
                                            let _ = ev_tx.send(Event::SortChanged { dir: req.dir.clone(), epoch: req.epoch, revision });
                                            fire_notify(&notify);
                                        }
                                    }
                                    #[cfg(not(any(target_os = "linux", windows)))]
                                    {
                                        let _defer = DeferPanic::before_lock();
                                        let mut st = state_write(&state);
                                        if st.session() != req.epoch {
                                            continue;
                                        }
                                        if st.resort(mode) {
                                            let revision = st.revision();
                                            drop(st);
                                            drop(_defer);
                                            let _ = ev_tx.send(Event::SortChanged { dir: req.dir.clone(), epoch: req.epoch, revision });
                                            fire_notify(&notify);
                                        }
                                    }
                                }
                                Ok(Command::StopWatch) => {
                                    listing = None;
                                    #[cfg(any(target_os = "linux", windows))]
                                    if let Some(w) = &watcher {
                                        w.send(WatchCmd::Unwatch);
                                    }
                                }
                            }
                        }
                        recv(watch_ev_rx) -> message => match message {
                            Err(_) => break,
                            Ok(WatchMessage::Scan(done)) => {
                                let Some(req) = &mut listing else { continue };
                                let Some((dispatch, kind)) = req.pending else { continue };
                                if dispatch != done.dispatch || req.epoch != done.epoch {
                                    continue;
                                }
                                req.pending = None;
                                match done.result {
                                    Ok(out) => {
                                        let dir = done.path.clone();
                                        let files = out.files.len();
                                        let dirs = out.dirs.len();
                                        let apply_start = Instant::now();
                                        let named = req.named.clone();
                                        let applied_revision = {
                                            let _defer = DeferPanic::before_lock();
                                            let mut st = state_write(&state);
                                            if kind == ScanKind::Sort {
                                                if !st.finish_sort(requested_sort, &out.files) {
                                                    drop(st);
                                                    drop(_defer);
                                                    if let Some(w) = &watcher {
                                                        w.send(req.refresh(&mut next_dispatch));
                                                    }
                                                    continue;
                                                }
                                            } else {
                                                st.install(done.epoch, dir.clone(), requested_sort, named, out.files, out.dirs);
                                            }
                                            st.revision()
                                        };
                                        let install_ms = apply_start.elapsed().as_millis() as u64;
                                        log::debug!(target: "qimgv_engine::scan",
                                            "scan installed epoch={} dispatch={dispatch} revision={applied_revision} \
                                             files={files} dirs={dirs} scan_ms={} install_ms={install_ms} sort={requested_sort:?}",
                                            done.epoch, done.scan_ms
                                        );
                                        if kind == ScanKind::Sort {
                                            let _ = ev_tx.send(Event::SortChanged { dir, epoch: done.epoch, revision: applied_revision });
                                            fire_notify(&notify);
                                            continue;
                                        }
                                        let _ = ev_tx.send(Event::DirListed {
                                            dir,
                                            epoch: done.epoch,
                                            revision: applied_revision,
                                            scan_ms: done.scan_ms as u64,
                                            metadata_ms: out.metadata_time.as_millis() as u64,
                                            install_ms,
                                            published: Instant::now(),
                                        });
                                        fire_notify(&notify);
                                    }
                                    Err(e) => {
                                        log::warn!(target: "qimgv_engine::scan", "scan failed epoch={} dispatch={dispatch}: {e}", done.epoch);
                                        let _ = ev_tx.send(Event::OpenFailed {
                                            dir: done.path,
                                            error: Arc::new(e),
                                            epoch: done.epoch,
                                        });
                                        fire_notify(&notify);
                                    }
                                }
                            }
                            Ok(WatchMessage::Siblings { epoch, dir, entries }) => {
                                if !matches!(&listing, Some(req) if req.epoch == epoch && req.dir == dir) {
                                    continue;
                                }
                                let published = {
                                    let _defer = DeferPanic::before_lock();
                                    let mut st = state_write(&state);
                                    st.set_siblings(epoch, &dir, entries).then(|| st.revision())
                                };
                                if let Some(revision) = published {
                                    let _ = ev_tx.send(Event::SiblingsListed { dir, epoch, revision });
                                    fire_notify(&notify);
                                }
                            }
                            Ok(WatchMessage::Change { session, raw }) => {
                                if !matches!(&listing, Some(req) if req.epoch == session && req.dir == raw.dir) {
                                    continue;
                                }
                                // the event's stats are taken BEFORE the write
                                // lock: state locks never span waits (rule 5),
                                // and a slow mount's fs::metadata would stall a
                                // UI-side export for the length of the stat
                                // a copy of the named set (one path at most), so
                                // the head read below holds no lock either
                                let mut named = overrides.lock().unwrap_or_else(|e| e.into_inner()).clone();
                                let stats = watcher::Prestat::of_event(&raw, &named);
                                let (result, applied_revision) = {
                                    let _defer = DeferPanic::before_lock();
                                    let mut st = state_write(&state);
                                    if st.session() != session {
                                        continue;
                                    }
                                    let result = catch_unwind(AssertUnwindSafe(|| {
                                        watcher::apply_event_with_stats(&mut st, &filter, &mut named,
                                                                        show_hidden.load(Ordering::Relaxed),
                                                                        &raw, &stats)
                                    }));
                                    (result, st.revision())
                                };
                                let action = result.unwrap_or_else(|payload| {
                                    let msg = payload.downcast_ref::<&str>().copied()
                                        .or_else(|| payload.downcast_ref::<String>().map(String::as_str))
                                        .unwrap_or("<non-string payload>");
                                    log::error!("watch event application panicked epoch={session}: {msg}");
                                    watcher::WatchAction::Ignored(watcher::IgnoreReason::Panicked)
                                });
                                crate::trace::line("apply", || format!("{raw:?} -> {action:?}"));
                                match action {
                                    watcher::WatchAction::Changed { kind, path, is_dir, size, mtime_ms, index } => {
                                        let kind = match kind {
                                            watcher::Applied::Added => WatchChangeKind::Added,
                                            watcher::Applied::Modified => WatchChangeKind::Modified,
                                            watcher::Applied::Removed => WatchChangeKind::Removed,
                                            watcher::Applied::Renamed { from } => {
                                                // Everything the engine keys by path has to
                                                // follow the entry, before the event goes out:
                                                // the named file still naming the old path
                                                // is a claim about a file that no longer
                                                // exists.
                                                {
                                                    let mut ov = overrides.lock().unwrap_or_else(|e| e.into_inner());
                                                    if ov.remove(Path::new(&from)) {
                                                        ov.insert(Path::new(&path).to_path_buf());
                                                    }
                                                }
                                                WatchChangeKind::Renamed { from }
                                            }
                                        };
                                        next_mutation += 1;
                                        crate::trace::line("emit", || format!(
                                            "seq={next_mutation} {kind:?} {path} index={index} epoch={session}"));
                                        let _ = ev_tx.send(Event::Mutated {
                                            seq: next_mutation,
                                            revision: applied_revision,
                                            kind,
                                            path,
                                            is_dir,
                                            size,
                                            mtime_ms,
                                            index,
                                            epoch: session,
                                        });
                                        fire_notify(&notify);
                                    }
                                    watcher::WatchAction::Reconcile { dir } => {
                                        // queue overflow: the kernel dropped events,
                                        // converge with a full rescan
                                        log::warn!("watch queue overflow epoch={session}, rescanning {}", dir.display());
                                        crate::trace::line("reconcile", || format!("{dir:?}"));
                                        let _ = cmd_tx_for_loop.send(Command::Rescan(dir));
                                    }
                                    watcher::WatchAction::DirGone { dir } => {
                                        crate::trace::line("reconcile", || format!("gone {dir:?}"));
                                        let _ = cmd_tx_for_loop.send(Command::Rescan(dir));
                                    }
                                    // named by the apply line above
                                    watcher::WatchAction::Ignored(_) => {}
                                }
                            }
                        }
                    }
                }
                #[cfg(any(target_os = "linux", windows))]
                if let Some(mut w) = watcher {
                    w.shutdown();
                }
            })
        };

        Engine {
            cmd_tx,
            events: ev_rx,
            show_hidden,
            epoch: epoch_shared,
            state,
            loop_join: Some(loop_join),
        }
    }

    /// Borrows a consistent, read-only view of the published directory state.
    /// Drop the guard before sleeping, waiting or sending work whose completion
    /// needs the engine: the loop is the only writer and needs this lock.
    ///
    /// The backing lock is private; callers cannot acquire write access.
    ///
    /// ```compile_fail
    /// fn replace(engine: &qimgv_engine::Engine) {
    ///     engine.state.write().unwrap();
    /// }
    /// ```
    ///
    /// ```compile_fail
    /// fn resort(engine: &qimgv_engine::Engine) {
    ///     engine.read_state().resort(qimgv_engine::SortMode::Name);
    /// }
    /// ```
    pub fn read_state(&self) -> RwLockReadGuard<'_, DirectoryState> {
        self.state.read().unwrap_or_else(|p| p.into_inner())
    }

    /// Scope a listing read so the application panic sink runs after unlocking.
    pub fn with_read_state<T>(&self, read: impl FnOnce(&DirectoryState) -> T) -> T {
        let _defer = DeferPanic::before_lock();
        let state = self.read_state();
        read(&state)
    }

    /// Serializes the whole current listing in ONE read-lock pass
    /// (see DirectoryState::write_listing for the wire format).
    /// Returns (needed_bytes, file_count, dir_count, revision).
    ///
    /// The revision is read under the same lock as the bytes, so it names the
    /// listing this copy came from: a reader that compares two rows never has
    /// to wonder whether something moved between them. Sampling it separately
    /// would leave exactly that window, which is the bug this closes.
    pub fn export_listing(&self, buf: &mut [u8]) -> (usize, usize, usize, u64) {
        self.with_read_state(|st| {
            let (needed, files, dirs) = st.write_listing(buf);
            (needed, files, dirs, st.revision())
        })
    }

    /// Most recently allocated open session, not the published session.
    pub fn epoch(&self) -> u64 {
        self.epoch.load(Ordering::Relaxed)
    }

    /// Allocates the session for an OpenDir the caller is about to send.
    /// It is the only place an epoch is
    /// born: the loop's own rescan (queue overflow, the watched folder deleted)
    /// re-answers the session that is already current and must not allocate here,
    /// because the stale-scan guard below asks "am I the newest" — so an internal
    /// bump silently cancelled every open that was in flight, without emitting a
    /// thing for the caller to notice.
    pub fn next_epoch(&self) -> u64 {
        self.epoch.fetch_add(1, Ordering::Relaxed) + 1
    }

    pub fn send(&self, cmd: Command) -> Result<(), EngineError> {
        self.cmd_tx.send(cmd).map_err(|_| EngineError::EngineGone)
    }

    pub fn events(&self) -> &Receiver<Event> {
        &self.events
    }

    pub fn try_event(&self) -> Option<Event> {
        self.events.try_recv().ok()
    }

    pub fn set_show_hidden(&self, show: bool) {
        self.show_hidden.store(show, Ordering::Relaxed);
    }

    pub fn supports_watching() -> bool {
        cfg!(any(target_os = "linux", windows))
    }
}

impl Drop for Engine {
    fn drop(&mut self) {
        // wakes the loop thread; it shuts workers and the watcher down
        let _ = self.cmd_tx.send(Command::Shutdown);
        // ...and wait for it. The C++ side calls the notify callback with a
        // pointer to the bridge itself, and ~EngineBridge frees this engine
        // before the bridge's destruction completes — queued notifications are
        // cancelled with the receiving QObject. Returning here while the loop
        // thread could still fire a callback would leave it posting through a
        // dangling pointer.
        if let Some(j) = self.loop_join.take() {
            let _ = j.join();
        }
    }
}
