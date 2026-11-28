//! In-directory watching. The watcher thread owns the platform's notification
//! machinery — inotify on Linux ([`fd`]), ReadDirectoryChangesW on Windows
//! ([`fd_windows`]) — and implements the drain discipline agreed in the
//! consistency discussions: the kernel queue is a conveyor belt, not a
//! warehouse — a dedicated thread reads with a large buffer and hands parsed
//! events to the engine loop through an ordered channel. Queue loss is
//! surfaced (IN_Q_OVERFLOW / ERROR_NOTIFY_ENUM_DIR) so the engine can
//! reconcile with a full rescan.
//!
//! The module is split on a purity seam: [`apply`] is the event semantics —
//! parse, classify, and apply one event to the listing state — with no libc
//! anywhere in it, which makes it the surface the property tests and Miri can
//! run. [`pair`] is the record stream's decision layer — the validation drops
//! and the cookie pairing state machine — equally pure, so the orderings the
//! kernel rarely produces (interleaved cookies, pairs split by a read
//! boundary) are testable against it directly. [`fd`] / [`fd_windows`] are the
//! machinery an interpreter cannot run: the platform notification source, the
//! wake event, the wait, and the watcher thread itself — each only feeds
//! records to `pair` and sends what it yields.

mod apply;
#[cfg(target_os = "linux")]
mod fd;
#[cfg(windows)]
mod fd_windows;
mod pair;

pub use apply::{
    Applied, IgnoreReason, Prestat, RawWatchEvent, RawWatchKind, WatchAction, apply_event,
    apply_event_with_stats, classify, event_is_live, is_dir_mask, mtime_ms, subject_path,
};
pub use pair::{DropReason, Out, Pairer, Record};

#[cfg(target_os = "linux")]
pub(crate) use fd::WatcherHandle;
#[cfg(windows)]
pub(crate) use fd_windows::WatcherHandle;

use std::path::{Path, PathBuf};

use crossbeam_channel::Sender;

// --- the platform-neutral glue both shells share -----------------------------
//
// fd.rs and fd_windows.rs are the syscall machinery; the command vocabulary,
// the stream dispatch and the baseline enumeration are the contract both
// serve, so they are defined once here — a fix to a trace format or to the
// scan-error wrapping cannot drift between the platforms. The shells import
// them from this module.

/// Everything about a folder that has to happen in one order happens on one
/// thread: install the subscription, then enumerate the baseline. Two threads
/// cannot promise that ordering to each other, which is why a change used to
/// be able to fall into a gap where it was in neither the snapshot nor any
/// event — not unnoticed, but undetectable. `epoch`/`dispatch` ride along so
/// the result can be attributed to the request it answers.
pub(crate) enum WatchCmd {
    /// Enumerate a folder — optionally (re)installing the subscription first.
    /// An open asks with `install`, so the subscription and the baseline are
    /// taken in one order on one thread; the engine's own rescans ask without,
    /// the folder already being watched (a declared loss: the kernel queue
    /// overflowed, the folder vanished, or a caller asked). The two were
    /// separate arms that were structurally identical but for that flag.
    Enumerate {
        path: PathBuf,
        epoch: u64,
        dispatch: u64,
        install: bool,
    },
    /// Drop the current watch. Explicit, because the previous implementation
    /// of "stop watching" was to add a watch on an empty path and rely on it
    /// failing.
    Unwatch,
    Stop,
}

pub(crate) enum WatchMessage {
    Scan(crate::engine::ScanDone),
    /// The current folder's neighbours, read after its baseline
    /// (`siblings_and_report`). Empty when the parent has none or cannot be read.
    Siblings {
        epoch: u64,
        dir: PathBuf,
        entries: Vec<crate::model::EntryData>,
    },
    Change {
        session: u64,
        raw: RawWatchEvent,
    },
}

/// Sends one raw event. False means the consumer is gone and the watcher
/// thread has nothing left to do.
fn send(ev_tx: &Sender<WatchMessage>, session: u64, raw: RawWatchEvent) -> bool {
    crate::trace::line("read", || format!("{raw:?}"));
    ev_tx.send(WatchMessage::Change { session, raw }).is_ok()
}

/// Hands one of the pairing layer's outcomes to the stream: the trace line
/// names what happened, the channel gets the event. False means the consumer
/// is gone.
fn dispatch(ev_tx: &Sender<WatchMessage>, out: Out, live_wd: Option<i32>, session: u64) -> bool {
    match out {
        Out::Report {
            ev,
            paired_cookie: Some(cookie),
        } => {
            let from = match &ev.kind {
                RawWatchKind::Renamed { from } => from.as_str(),
                _ => "?",
            };
            crate::trace::line("move", || {
                format!(
                    "PAIRED cookie={cookie} {from} -> {}",
                    ev.name.as_deref().unwrap_or("?")
                )
            });
            send(ev_tx, session, ev)
        }
        Out::Report {
            ev,
            paired_cookie: None,
        } => send(ev_tx, session, ev),
        Out::Unpaired { ev, cookie } => {
            crate::trace::line("move", || {
                format!(
                    "UNPAIRED cookie={cookie} {} (no MOVED_TO beside it)",
                    ev.name.as_deref().unwrap_or("?")
                )
            });
            send(ev_tx, session, ev)
        }
        Out::Drop(reason) => {
            match &reason {
                DropReason::Bookkeeping { bits } => {
                    crate::trace::line("drop", || format!("mask={bits:#x} bookkeeping"))
                }
                DropReason::DeadWatch { wd, kind } => {
                    crate::trace::line("drop", || format!("kind={kind:?} wd={wd} live={live_wd:?}"))
                }
                DropReason::NoDirectory { kind } => crate::trace::line("drop", || {
                    format!("kind={kind:?} no directory to attribute")
                }),
                DropReason::NoName { kind } => {
                    crate::trace::line("drop", || format!("kind={kind:?} no name"))
                }
            }
            true
        }
    }
}

/// Take the baseline for a folder. Called immediately after the watch is
/// installed, by the same thread, so "changes from now on are visible" and
/// "this is what was there" cannot be reordered against each other. The
/// result goes back to the engine loop, which is the only writer of the
/// listing state.
fn enumerate_and_report(
    path: &Path,
    epoch: u64,
    dispatch: u64,
    ev_tx: &Sender<WatchMessage>,
    options: &crate::scan::ScanOptions,
) {
    let start = std::time::Instant::now();
    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        crate::scan::scan_directory(path, options)
    }))
    .unwrap_or_else(|_| {
        Err(crate::error::EngineError::Io {
            path: path.to_path_buf(),
            source: std::io::Error::other("scan worker panicked"),
        })
    });
    let _ = ev_tx.send(WatchMessage::Scan(crate::engine::ScanDone {
        epoch,
        dispatch,
        path: path.to_path_buf(),
        result,
        scan_ms: start.elapsed().as_millis(),
    }));
}

/// Read the opened folder's parent for its neighbours. The shells call it once
/// per open, after the command queue is empty: the listing has been reported,
/// and an open already queued behind this one skips a read nobody will use.
/// A parent that cannot be read, or none (a root), is an answer — no
/// neighbours — and still sent, because a folder-boundary key waits for it.
/// The parent is not watched: a folder created beside this one later is seen
/// at the next open.
fn siblings_and_report(
    dir: &Path,
    epoch: u64,
    ev_tx: &Sender<WatchMessage>,
    options: &crate::scan::ScanOptions,
) {
    let entries = match dir.parent() {
        Some(parent) => std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
            crate::scan::list_subdirs(parent, options, dir)
        }))
        .unwrap_or_else(|_| {
            Err(crate::error::EngineError::Io {
                path: parent.to_path_buf(),
                source: std::io::Error::other("sibling read panicked"),
            })
        })
        .unwrap_or_else(|e| {
            log::warn!("siblings: {e}");
            Vec::new()
        }),
        None => Vec::new(),
    };
    let _ = ev_tx.send(WatchMessage::Siblings {
        epoch,
        dir: dir.to_path_buf(),
        entries,
    });
}
