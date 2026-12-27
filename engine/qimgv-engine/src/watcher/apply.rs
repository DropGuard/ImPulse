//! Classify raw notifications and apply them to the listing. The engine
//! prepares each event before taking the state write lock.

use std::collections::HashSet;
use std::fs;
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

use crate::filter::NameFilter;
use crate::model::DirectoryState;
use crate::protocol::{RawWatchEvent, RawWatchKind};
use crate::time;

// Raw inotify masks (inotify(7)). The kernel's record header is parsed by the
// inotify crate; these constants classify its mask bits, kept as plain u32 so
// the mapping can be tested without the crate's bitflags in the public API.
mod mask {
    pub const MODIFY: u32 = 0x0000_0002;
    pub const MOVED_FROM: u32 = 0x0000_0040;
    pub const MOVED_TO: u32 = 0x0000_0080;
    pub const CREATE: u32 = 0x0000_0100;
    pub const DELETE: u32 = 0x0000_0200;
    pub const DELETE_SELF: u32 = 0x0000_0400;
    pub const MOVE_SELF: u32 = 0x0000_0800;
    pub const Q_OVERFLOW: u32 = 0x0000_4000;
    pub const IGNORED: u32 = 0x0000_8000;
}

/// Maps one event's mask bits to what the engine cares about. `None` means the
/// record is bookkeeping the listing does not react to (IN_IGNORED after a
/// removal, attrib-only changes, and so on).
pub fn classify(mask: u32) -> Option<RawWatchKind> {
    let kind = if mask & mask::Q_OVERFLOW != 0 {
        RawWatchKind::Overflow
    } else if mask & (mask::DELETE_SELF | mask::MOVE_SELF) != 0 {
        RawWatchKind::WatchGone
    } else if mask & mask::IGNORED != 0 {
        return None; // bookkeeping after rm_watch / auto-removal
    } else if mask & mask::CREATE != 0 {
        RawWatchKind::Created
    } else if mask & mask::MODIFY != 0 {
        RawWatchKind::Modified
    } else if mask & mask::DELETE != 0 {
        RawWatchKind::Deleted
    } else if mask & mask::MOVED_FROM != 0 {
        RawWatchKind::MovedFrom
    } else if mask & mask::MOVED_TO != 0 {
        RawWatchKind::MovedTo
    } else {
        return None;
    };
    Some(kind)
}

/// True when an event belongs to the currently installed watch. Overflow is
/// the exception: it names no watch (the kernel sends `wd == -1`) because it
/// describes the queue as a whole, and the queue's only subject is the live
/// directory — dropping it would silently stop the engine from ever
/// reconciling after a kernel-side loss.
pub fn event_is_live(wd: i32, kind: &RawWatchKind, live_wd: Option<i32>) -> bool {
    if matches!(*kind, RawWatchKind::Overflow) {
        return true;
    }
    live_wd == Some(wd)
}

/// The joined subject path, in the engine's wire form. On Windows the join
/// would hand back mixed separators — the watch directory arrives in Qt's
/// forward-slash form and the FFI contract hands paths to a C++ side that
/// compares them as strings against the form it opened the directory with.
/// The form itself is `scan::wire_path`'s, one rule for both producers: the
/// scan baseline mints listing paths the same way, and a divergence between
/// them would put one file in the listing twice. POSIX joins are byte-exact (a
/// backslash is a legal filename character there) and the no-op replace keeps
/// that side identical.
pub fn subject_path(dir: &Path, name: &str) -> String {
    crate::scan::wire_path(&dir.join(name))
}

/// What the engine loop should do with a parsed event.
#[derive(Debug, Clone, PartialEq)]
pub enum Applied {
    Added,
    Modified,
    Removed,
    /// One entry, a new path. `from` is the path it had; the event's own path,
    /// name, size and mtime describe what it is now, and `index` is where the
    /// engine's order puts it. That is the whole result, so a consumer needs
    /// nothing else to decide — in particular not the old position: the row it
    /// replaces is found by path, the same way a Removed row is.
    Renamed {
        from: String,
    },
}

/// Why an event touched nothing. A bare "ignored" is the one answer that cannot
/// be investigated: when a file is missing from the listing, "the watcher never
/// reported it", "the filter refused its name" and "it was already in the
/// listing" all look identical from outside, and only the first means a bug. So
/// every `Ignored` has to say which of them it is, and a trace line can name it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum IgnoreReason {
    /// The event is about a folder other than the one this state describes.
    WrongSubject,
    /// A create or move with no name attached — inotify always supplies one, so
    /// reaching this means the parse produced something it should not have.
    NoName,
    /// Dotfile, and the scanner's hidden rule says it is not listable.
    Hidden,
    /// Not a directory and its name matches neither the whitelist nor an override.
    ExtensionRejected,
    /// The path was gone by the time it was stat'd.
    StatFailed,
    /// A create for a path the listing already holds.
    AlreadyListed,
    /// A delete or modify for a path this listing never contained.
    NotListed,
    /// A modify on a directory: its own mtime has no listing meaning.
    DirIsCanonical,
    /// A modify whose on-disk size AND mtime both equal the ones already
    /// stored (on NTFS the mtime alone cannot be trusted: ~10 ms stamp
    /// granularity makes same-tick writes carry an identical mtime).
    MtimeUnchanged,
    /// The application step panicked; the engine loop's guard reports this and
    /// prints the payload.
    Panicked,
}

#[derive(Debug, Clone, PartialEq)]
pub enum WatchAction {
    Changed {
        kind: Applied,
        path: String,
        is_dir: bool,
        size: u64,
        mtime_ms: i64,
        /// The entry's position in the engine's own order at the time of the
        /// event. The engine decides where things sit; consumers splice.
        index: u32,
    },
    /// The watcher snapshot can't be trusted for this directory.
    Reconcile {
        dir: PathBuf,
    },
    /// The watched directory is gone.
    DirGone {
        dir: PathBuf,
    },
    Ignored(IgnoreReason),
}

/// Apply a single event to a standalone listing. The engine separates
/// preparation and application so it can take the write lock between them.
pub fn apply_event(
    state: &mut DirectoryState,
    filter: &NameFilter,
    overrides: &HashSet<PathBuf>,
    show_hidden: bool,
    ev: &RawWatchEvent,
) -> WatchAction {
    PreparedEvent::new(ev, filter, |path| overrides.contains(path)).apply(state, show_hidden)
}

/// A paired move has just one subject on disk, its destination. The source
/// and the type of a vanished entry come from the listing.
pub(crate) struct PreparedEvent<'a> {
    event: &'a RawWatchEvent,
    subject: Option<Subject<'a>>,
}

struct Subject<'a> {
    name: &'a str,
    path: String,
    metadata: Option<fs::Metadata>,
    named: bool,
    allowed: bool,
}

impl<'a> PreparedEvent<'a> {
    pub(crate) fn new(
        event: &'a RawWatchEvent,
        filter: &NameFilter,
        is_named: impl FnOnce(&Path) -> bool,
    ) -> Self {
        use RawWatchKind as K;
        let subject = event.name.as_deref().map(|name| {
            let path = subject_path(&event.dir, name);
            // Follow links as the scanner does. Linux omits IN_ISDIR for links.
            let metadata = fs::metadata(&path).ok();
            let arrival = matches!(event.kind, K::Created | K::MovedTo | K::Renamed { .. });
            let named = arrival && is_named(Path::new(&path));
            let allowed = metadata.as_ref().is_some_and(|meta| {
                meta.is_dir()
                    || (arrival && filter.matches(name))
                    || (named && crate::meta::sniff(Path::new(&path)))
            });
            Subject {
                name,
                path,
                metadata,
                named,
                allowed,
            }
        });
        Self { event, subject }
    }

    pub(crate) fn apply(self, state: &mut DirectoryState, show_hidden: bool) -> WatchAction {
        use RawWatchKind as K;
        let dir = &self.event.dir;
        if state.dir() != Some(dir) {
            return WatchAction::Ignored(IgnoreReason::WrongSubject);
        }
        match (&self.event.kind, self.subject) {
            (K::Overflow, _) => WatchAction::Reconcile { dir: dir.clone() },
            (K::WatchGone, _) => WatchAction::DirGone { dir: dir.clone() },
            (_, None) => WatchAction::Ignored(IgnoreReason::NoName),
            (K::Created | K::MovedTo | K::Renamed { .. }, Some(subject)) => {
                arrive(state, self.event, subject, show_hidden)
            }
            (K::Deleted | K::MovedFrom, Some(subject)) => remove_listed(state, subject),
            // Windows can report a directory link before its target is visible.
            // A subsequent modification can be the first directory observation.
            (K::Modified, Some(subject))
                if subject.metadata.as_ref().is_some_and(fs::Metadata::is_dir) =>
            {
                arrive(state, self.event, subject, show_hidden)
            }
            (K::Modified, Some(subject)) => restat(state, subject),
        }
    }
}

impl Subject<'_> {
    fn admitted_metadata(&self, show_hidden: bool) -> Result<&fs::Metadata, IgnoreReason> {
        let meta = self.metadata.as_ref().ok_or(IgnoreReason::StatFailed)?;
        if !show_hidden && !self.named && crate::scan::hidden_with(self.name, || Ok(meta.clone())) {
            return Err(IgnoreReason::Hidden);
        }
        if !self.allowed {
            return Err(IgnoreReason::ExtensionRejected);
        }
        Ok(meta)
    }
}

/// Creates, moves into the directory and paired renames share one admission rule.
fn arrive(
    state: &mut DirectoryState,
    ev: &RawWatchEvent,
    subject: Subject<'_>,
    show_hidden: bool,
) -> WatchAction {
    let name = subject.name;
    let path = &subject.path;
    let source = if let RawWatchKind::Renamed { from } = &ev.kind {
        let from = subject_path(&ev.dir, from);
        if from == *path {
            return WatchAction::Ignored(IgnoreReason::AlreadyListed);
        }
        state.entry_by_path(&from).map(|row| (from, row.is_dir))
    } else {
        None
    };
    let reconcile = || WatchAction::Reconcile {
        dir: ev.dir.clone(),
    };
    let meta = match subject.admitted_metadata(show_hidden) {
        Ok(meta) => meta,
        // A filtered move can overwrite a listed directory link. Both ends
        // may have to leave the listing, which one removal cannot express.
        Err(IgnoreReason::Hidden | IgnoreReason::ExtensionRejected)
            if !matches!(ev.kind, RawWatchKind::Created) && state.contains_path(path) =>
        {
            return reconcile();
        }
        Err(reason) => {
            return match source {
                Some((from, was_dir)) => remove_or_ignore(state, from, was_dir),
                None => WatchAction::Ignored(reason),
            };
        }
    };
    let is_dir = meta.is_dir();
    // Keep directories in name order even for size/time sorts, as in scan.rs.
    let (size, mtime) = if is_dir {
        (0, UNIX_EPOCH)
    } else {
        (meta.len(), meta.modified().unwrap_or(UNIX_EPOCH))
    };
    let (kind, index) = if let Some((from, was_dir)) = source {
        if was_dir != is_dir {
            return reconcile();
        }
        let Some(index) = state.rename_entry(&from, path, name, size, mtime) else {
            return WatchAction::Ignored(IgnoreReason::NotListed);
        };
        (Applied::Renamed { from }, index)
    } else {
        if let Some(row) = state.entry_by_path(path) {
            // A move onto a listed file replaced its contents. A change of
            // group needs a new row rather than an in-place metadata update.
            if row.is_dir != is_dir {
                return reconcile();
            }
            return if matches!(ev.kind, RawWatchKind::Created) {
                WatchAction::Ignored(IgnoreReason::AlreadyListed)
            } else {
                restat(state, subject)
            };
        }
        let entry = crate::model::EntryData {
            name: name.to_owned(),
            path: path.clone(),
            is_dir,
            size,
            mtime,
        };
        let Some(index) = state.insert_entry(entry) else {
            return WatchAction::Ignored(IgnoreReason::AlreadyListed);
        };
        (Applied::Added, index)
    };
    WatchAction::Changed {
        kind,
        path: subject.path,
        is_dir,
        size,
        mtime_ms: time::mtime_ms(mtime),
        index,
    }
}

/// The record says the path left the directory. Only the listing's own answer
/// says whether that is a change: a delete for a path this listing never held
/// is nothing, and saying so is what keeps a stale event from taking a row out
/// of the wrong folder.
///
/// The record is a hint and the disk is the fact. When the name is back on
/// disk as the same kind of entry by the time the record is applied, the
/// removal is history: something replaced the file behind the row, and the
/// answer is the one an overwrite gets (`restat`: same row, new contents).
/// This is what keeps an atomic replace one Modified on Windows, where
/// `MoveFileEx(REPLACE_EXISTING)` reports REMOVED for the destination ahead of
/// the rename pair onto it and a read may split the two across batches, so no
/// rule about record order can fold them. inotify reports the same replace as
/// the pair alone; on Linux this branch is reached only by a delete followed by
/// a re-create of the name before the delete is applied, and it answers that
/// the same way. On Windows, a REMOVED record for a name already gone after
/// `remove_file` drops the row even if a shared read handle is still open.
fn remove_listed(state: &mut DirectoryState, subject: Subject<'_>) -> WatchAction {
    let Some(row) = state.entry_by_path(&subject.path) else {
        return WatchAction::Ignored(IgnoreReason::NotListed);
    };
    if !row.is_dir && subject.metadata.as_ref().is_some_and(fs::Metadata::is_file) {
        return restat(state, subject);
    }
    remove_or_ignore(state, subject.path, row.is_dir)
}

fn remove_or_ignore(state: &mut DirectoryState, path: String, is_dir: bool) -> WatchAction {
    if let Some(index) = state.remove_entry_by_path(&path) {
        WatchAction::Changed {
            kind: Applied::Removed,
            path,
            is_dir,
            size: 0,
            mtime_ms: 0,
            index,
        }
    } else {
        WatchAction::Ignored(IgnoreReason::NotListed)
    }
}

/// The content behind a path the listing already holds is different: take the
/// new size and mtime off the disk and report the row where the engine's order
/// now puts it. Shared by IN_MODIFY, by a move that overwrote a listed name and
/// by the destination of a rename — all three say "this row's file changed", and
/// none of them may be answered by re-deriving an order here.
fn restat(state: &mut DirectoryState, subject: Subject<'_>) -> WatchAction {
    let Subject { path, metadata, .. } = subject;
    let Some(row) = state.entry_by_path(&path) else {
        return WatchAction::Ignored(IgnoreReason::NotListed);
    };
    if row.is_dir {
        return WatchAction::Ignored(IgnoreReason::DirIsCanonical);
    }
    let previous = row.metadata();
    let Some(meta) = metadata else {
        return WatchAction::Ignored(IgnoreReason::StatFailed);
    };
    let size = meta.len();
    let mtime = meta.modified().unwrap_or(UNIX_EPOCH);
    // the gate is BOTH facts, not the mtime alone: NTFS stamps at ~10 ms
    // granularity, so a write that closes in the tick the file was created in
    // carries an identical mtime — under load that is the common case, and a
    // mtime-only gate swallowed a 4 KiB append whole (the listing flake:
    // three full-ctest runs, the mirror faithful to an engine that never saw
    // the change). ext4's nanosecond stamps never collide, which is why the
    // mtime-only form survived on Linux.
    // A real write to an unmeasured row is a content edge. Merely filling
    // attributes during a sort or a rename has no such evidence.
    if previous == Some((size, mtime)) {
        return WatchAction::Ignored(IgnoreReason::MtimeUnchanged);
    }
    let Some(index) = state.update_entry_meta(&path, size, mtime) else {
        return WatchAction::Ignored(IgnoreReason::NotListed);
    };
    WatchAction::Changed {
        kind: Applied::Modified,
        path,
        is_dir: false,
        size,
        mtime_ms: time::mtime_ms(mtime),
        index,
    }
}

/* Timestamp conversion belongs to the shared data layer, not the watcher. */
pub fn mtime_ms(t: SystemTime) -> i64 {
    time::mtime_ms(t)
}
