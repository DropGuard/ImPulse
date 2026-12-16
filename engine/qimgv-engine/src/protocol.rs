//! Private messages shared by the engine coordinator and watcher thread.
//!
//! Keeping these values out of both implementation modules makes the runtime
//! dependency one-way: `engine` and `watcher` agree on a small protocol, while
//! neither has to import the other's private work-result types.

use std::path::PathBuf;

use crate::error::EngineError;
use crate::scan::ScanOutput;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum ScanKind {
    Open { defer_metadata: bool },
    Reconcile,
    Sort,
}

pub(crate) struct ScanJob {
    pub(crate) kind: ScanKind,
    pub(crate) epoch: u64,
    pub(crate) dispatch: u64,
    pub(crate) path: PathBuf,
}

pub(crate) struct ScanDone {
    pub(crate) epoch: u64,
    pub(crate) dispatch: u64,
    pub(crate) path: PathBuf,
    pub(crate) result: Result<ScanOutput, EngineError>,
    pub(crate) scan_ms: u128,
}

/// Commands owned by the watcher thread. Enumeration and the subscription
/// install share one message so the watcher can establish both in order.
pub(crate) enum WatchCmd {
    /// Install/retarget as requested, then enumerate on the watcher thread.
    Enumerate {
        job: ScanJob,
        install: bool,
    },
    Unwatch,
    Stop,
}

/// One parsed kernel event with the directory whose watch produced it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RawWatchEvent {
    /// The kernel's watch descriptor; only `Overflow` has no watch (`wd == -1`).
    pub wd: i32,
    pub dir: PathBuf,
    /// For a paired move, this is the destination name; the source is in `kind`.
    pub name: Option<String>,
    pub is_dir: bool,
    pub kind: RawWatchKind,
}

/// Normalized event kinds crossing the watcher-to-engine channel.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum RawWatchKind {
    Created,
    Modified,
    Deleted,
    MovedFrom,
    MovedTo,
    Renamed { from: String },
    Overflow,
    WatchGone,
}

/// Results flowing from the watcher thread back to the engine loop.
pub(crate) enum WatchMessage {
    Scan(ScanDone),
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
