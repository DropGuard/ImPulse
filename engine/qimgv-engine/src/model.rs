use std::collections::HashMap;
use std::ops::Deref;
use std::path::{Path, PathBuf};
use std::time::SystemTime;

use crate::sort::natural;
use crate::sort::{SortMode, sort_key};

/// Reserved in the navigation listing (including its existing wire format).
/// A regular file's length fits in a signed file offset. The time field has
/// no meaning while the length is unknown, even for an empty file at epoch.
pub const UNKNOWN_SIZE: u64 = u64::MAX;

#[derive(Debug, Clone)]
pub struct EntryData {
    pub name: String,
    pub path: String,
    pub is_dir: bool,
    pub size: u64,
    pub mtime: SystemTime,
}

impl EntryData {
    pub fn metadata(&self) -> Option<(u64, SystemTime)> {
        (self.size != UNKNOWN_SIZE).then_some((self.size, self.mtime))
    }
}

#[derive(Debug)]
struct Row {
    entry: EntryData,
    id: u64,
    content_revision: u64,
    // the name's byte encoding of natural() order (sort::sort_key): rebuilt
    // only on name change — install, insert, rename — and compared by memcmp
    sort_key: Vec<u8>,
}

impl Row {
    fn build(entry: EntryData, id: u64, content_revision: u64) -> Row {
        let sort_key = sort_key(&entry.name);
        Row {
            entry,
            id,
            content_revision,
            sort_key,
        }
    }
}

// Mode dispatch over the cached keys: Name variants are the keys themselves;
// Time/Size compare their field first and fall back to the name keys, which
// is what SortMode::compare's natural tiebreak did.
fn cmp_rows(mode: SortMode, a: &Row, b: &Row) -> std::cmp::Ordering {
    match mode {
        SortMode::Name => a.sort_key.cmp(&b.sort_key),
        SortMode::NameDesc => b.sort_key.cmp(&a.sort_key),
        SortMode::Time => a
            .entry
            .mtime
            .cmp(&b.entry.mtime)
            .then_with(|| a.sort_key.cmp(&b.sort_key)),
        SortMode::TimeDesc => b
            .entry
            .mtime
            .cmp(&a.entry.mtime)
            .then_with(|| a.sort_key.cmp(&b.sort_key)),
        SortMode::Size => a
            .entry
            .size
            .cmp(&b.entry.size)
            .then_with(|| a.sort_key.cmp(&b.sort_key)),
        SortMode::SizeDesc => b
            .entry
            .size
            .cmp(&a.entry.size)
            .then_with(|| a.sort_key.cmp(&b.sort_key)),
    }
}

impl SortMode {
    pub(crate) fn needs_metadata(self) -> bool {
        !matches!(self, Self::Name | Self::NameDesc)
    }

    /// The natural()-based comparator: the model sorts by cached keys
    /// (`sort_key`) instead of calling this per comparison, but the property
    /// tests keep it as the semantic oracle. Keeping the implementation beside
    /// `EntryData` avoids a dependency cycle between the model and sort modules.
    pub fn compare(self, a: &EntryData, b: &EntryData) -> std::cmp::Ordering {
        match self {
            Self::Name => natural(&a.name, &b.name),
            Self::NameDesc => natural(&b.name, &a.name),
            Self::Time => a
                .mtime
                .cmp(&b.mtime)
                .then_with(|| natural(&a.name, &b.name)),
            Self::TimeDesc => b
                .mtime
                .cmp(&a.mtime)
                .then_with(|| natural(&a.name, &b.name)),
            Self::Size => a.size.cmp(&b.size).then_with(|| natural(&a.name, &b.name)),
            Self::SizeDesc => b.size.cmp(&a.size).then_with(|| natural(&a.name, &b.name)),
        }
    }
}

impl Deref for Row {
    type Target = EntryData;

    fn deref(&self) -> &EntryData {
        &self.entry
    }
}

/// `write_listing`'s opened_as: the open named a folder, or a file in it.
pub const OPENED_DIR: u32 = 0;
pub const OPENED_FILE: u32 = 1;

/// The published directory, sort, and rows always describe the same commit.
#[derive(Debug)]
pub struct DirectoryState {
    dir: Option<PathBuf>,
    file_order: Vec<Row>,
    dir_order: Vec<Row>,
    sort: SortMode,
    session: u64,
    revision: u64,
    next_id: u64,
    // The current folder's neighbours: its parent's subdirectories, read once
    // per open after the listing and ordered by the rows' comparator. They
    // belong to the request, like the rows: a rescan keeps them, an open
    // starts without them until its own arrive.
    siblings: Vec<Row>,
    siblings_known: bool,
    // the file the open named, wire form: Some when the request opened a
    // file's folder (OPENED_FILE), None when it opened a folder
    opened_named: Option<String>,
}

impl DirectoryState {
    pub fn new(sort: SortMode) -> Self {
        Self {
            dir: None,
            file_order: Vec::new(),
            dir_order: Vec::new(),
            sort,
            session: 0,
            revision: 0,
            next_id: 1,
            siblings: Vec::new(),
            siblings_known: false,
            opened_named: None,
        }
    }

    /// The publication's version: every change to what `write_listing` exports
    /// (rows, order, the sibling answer) bumps it; nothing else does.
    pub fn revision(&self) -> u64 {
        self.revision
    }

    pub fn session(&self) -> u64 {
        self.session
    }

    fn commit(&mut self) {
        self.revision += 1;
    }

    pub fn dir(&self) -> Option<&Path> {
        self.dir.as_deref()
    }

    pub fn sort(&self) -> SortMode {
        self.sort
    }

    pub fn replace_all(&mut self, dir: PathBuf, files: Vec<EntryData>, dirs: Vec<EntryData>) {
        let named = self.opened_named.clone();
        self.install(self.session, dir, self.sort, named, files, dirs);
    }

    pub(crate) fn install(
        &mut self,
        session: u64,
        dir: PathBuf,
        sort: SortMode,
        named: Option<String>,
        files: Vec<EntryData>,
        dirs: Vec<EntryData>,
    ) {
        let mut prior = HashMap::new();
        let same_request = self.session == session && self.dir.as_ref() == Some(&dir);
        if !same_request {
            self.siblings.clear();
            self.siblings_known = false;
        }
        if same_request {
            for row in self.file_order.drain(..).chain(self.dir_order.drain(..)) {
                let metadata = row.entry.metadata();
                prior.insert(
                    row.entry.path,
                    (row.id, row.content_revision, metadata, row.entry.is_dir),
                );
            }
        }
        let mut identity = |mut entry: EntryData| {
            if let Some((id, version, previous, is_dir)) = prior.remove(&entry.path)
                && is_dir == entry.is_dir
            {
                let changed = match (previous, entry.metadata()) {
                    (Some(before), Some(after)) => before != after,
                    (Some((size, mtime)), None) => {
                        entry.size = size;
                        entry.mtime = mtime;
                        false
                    }
                    (None, _) => false,
                };
                return Row::build(entry, id, version + u64::from(changed));
            }
            self.new_row(entry)
        };
        let files = files.into_iter().map(&mut identity).collect();
        let dirs = dirs.into_iter().map(identity).collect();
        self.session = session;
        self.dir = Some(dir);
        self.file_order = files;
        self.dir_order = dirs;
        self.opened_named = named;
        self.sort = sort;
        self.reorder();
        self.commit();
    }

    pub(crate) fn needs_scan_for(&self, sort: SortMode) -> bool {
        sort.needs_metadata() && self.file_order.iter().any(|row| row.metadata().is_none())
    }

    /// A sort read only supplies missing facts. Watch events delivered while
    /// it ran own membership, names and newer stamps. If a file could not be
    /// measured, leave this publication intact and request reconciliation.
    pub(crate) fn finish_sort(&mut self, mode: SortMode, files: &[EntryData]) -> bool {
        let measurements: HashMap<_, _> = files.iter().map(|e| (e.path.as_str(), e)).collect();
        if self
            .file_order
            .iter()
            .any(|row| row.metadata().is_none() && !measurements.contains_key(row.path.as_str()))
        {
            return false;
        }
        for row in &mut self.file_order {
            if row.metadata().is_none() {
                let measured = measurements[row.path.as_str()];
                row.entry.size = measured.size;
                row.entry.mtime = measured.mtime;
            }
        }
        self.resort(mode)
    }

    pub fn resort(&mut self, sort: SortMode) -> bool {
        if self.sort == sort || self.needs_scan_for(sort) {
            return false;
        }
        self.sort = sort;
        self.reorder();
        self.commit();
        true
    }

    fn reorder(&mut self) {
        let mode = self.sort;
        // unstable is deliberate: the entries come from ONE directory, and a
        // directory cannot hold two entries whose comparator ties (same-name
        // files cannot coexist; case twins cannot coexist on a real
        // filesystem) — stability protects nothing and pdqsort pays fewer
        // comparisons with no merge buffer. Measured: the stable sort spent
        // ~850 ms of a cold open on a 15413-entry listing.
        self.file_order
            .sort_unstable_by(|a, b| cmp_rows(mode, a, b));
        self.dir_order.sort_unstable_by(|a, b| cmp_rows(mode, a, b));
        self.siblings.sort_unstable_by(|a, b| cmp_rows(mode, a, b));
    }

    /// Installs the current folder's neighbours (watcher.rs
    /// `siblings_and_report`). They are ordered by the rows' own comparator, so
    /// the folder after this one is the row after it in the parent's view, in
    /// every mode. False when the answer is for another request.
    pub fn set_siblings(&mut self, session: u64, dir: &Path, entries: Vec<EntryData>) -> bool {
        if self.session != session || self.dir.as_deref() != Some(dir) {
            return false;
        }
        let mode = self.sort;
        self.siblings = entries.into_iter().map(|e| Row::build(e, 0, 0)).collect();
        self.siblings.sort_unstable_by(|a, b| cmp_rows(mode, a, b));
        self.siblings_known = true;
        self.commit();
        true
    }

    /// The file the open named, in the rows' wire form; None for a folder open.
    pub fn opened_named(&self) -> Option<&str> {
        self.opened_named.as_deref()
    }

    pub fn siblings_known(&self) -> bool {
        self.siblings_known
    }

    /// The folder before or after this one in its parent; None when there is
    /// none, or while the neighbours have not been read.
    pub fn adjacent_dir(&self, forward: bool) -> Option<&str> {
        let dir = self.dir.as_deref()?;
        let at = self
            .siblings
            .iter()
            .position(|row| Path::new(&row.path) == dir)?;
        let next = if forward {
            at.checked_add(1)?
        } else {
            at.checked_sub(1)?
        };
        self.siblings.get(next).map(|row| row.path.as_str())
    }

    pub fn file_count(&self) -> usize {
        self.file_order.len()
    }

    pub fn dir_count(&self) -> usize {
        self.dir_order.len()
    }

    pub fn file_at(&self, index: usize) -> Option<&EntryData> {
        self.file_order.get(index).map(|row| &row.entry)
    }

    pub fn dir_at(&self, index: usize) -> Option<&EntryData> {
        self.dir_order.get(index).map(|row| &row.entry)
    }

    fn new_row(&mut self, entry: EntryData) -> Row {
        let id = self.next_id;
        self.next_id += 1;
        Row::build(entry, id, 1)
    }

    // --- incremental mutations (engine watcher) ---------------------------------

    /// Inserts an entry keeping the current sort order. Returns the position
    /// the engine chose for it, or None if the path is already listed.
    pub fn insert_entry(&mut self, data: EntryData) -> Option<u32> {
        if self.contains_path(&data.path) {
            return None;
        }
        let row = self.new_row(data);
        let order = if row.is_dir {
            &mut self.dir_order
        } else {
            &mut self.file_order
        };
        let mode = self.sort;
        let idx = order
            .binary_search_by(|entry| cmp_rows(mode, entry, &row))
            .unwrap_or_else(|i| i);
        order.insert(idx, row);
        self.commit();
        Some(idx as u32)
    }

    /// Is this path one of the listing's entries?
    pub fn contains_path(&self, path: &str) -> bool {
        self.entry_by_path(path).is_some()
    }

    pub(crate) fn entry_by_path(&self, path: &str) -> Option<&EntryData> {
        self.file_order
            .iter()
            .chain(&self.dir_order)
            .find(|row| row.path == path)
            .map(|row| &row.entry)
    }

    /// Removes by full path from whichever order it lives in. Returns the
    /// position the entry held before removal.
    pub fn remove_entry_by_path(&mut self, path: &str) -> Option<u32> {
        let index = self.erase(path)?;
        self.commit();
        Some(index)
    }

    fn erase(&mut self, path: &str) -> Option<u32> {
        let index = self.file_order.iter().position(|e| e.path == path);
        let order = match index {
            Some(_) => &mut self.file_order,
            None => &mut self.dir_order,
        };
        let index = match index {
            Some(i) => i,
            None => order.iter().position(|e| e.path == path)?,
        };
        order.remove(index);
        Some(index as u32)
    }

    /// (size, mtime) of a listed entry, for watcher change detection.
    pub fn entry_meta(&self, path: &str) -> Option<(u64, SystemTime)> {
        self.entry_by_path(path).and_then(EntryData::metadata)
    }

    /// Updates (size, mtime) of a listed entry and returns its position in the
    /// engine's own order afterwards. A size/time sort can reorder on a
    /// metadata change, so the entry is re-seated when the current mode can
    /// move it; name sorts return the position unchanged. Without the
    /// re-seating, the order vectors stop being sorted and the export itself
    /// stops agreeing with the comparator.
    pub fn update_entry_meta(&mut self, path: &str, size: u64, mtime: SystemTime) -> Option<u32> {
        let order = if self.file_order.iter().any(|e| e.path == path) {
            &mut self.file_order
        } else {
            &mut self.dir_order
        };
        let index = order.iter().position(|entry| entry.path == path)?;
        let row = &mut order[index];
        row.entry.size = size;
        row.entry.mtime = mtime;
        row.content_revision += 1;
        let index = if matches!(self.sort, SortMode::Name | SortMode::NameDesc) {
            index as u32
        } else {
            Self::reseat(order, self.sort, index)
        };
        self.commit();
        Some(index)
    }

    /// Gives a listed entry a new path and name without replacing it, and
    /// returns the position it lands in. To the engine (and to everything
    /// downstream that keys on the path) this is one entry that moved, not an
    /// entry that died and a second one that was born next door. Unlike a
    /// metadata update, a rename re-seats under EVERY mode, because `Name`
    /// sorts by the name that just changed.
    ///
    /// An overwrite retires the previous destination's ID in the same commit.
    pub fn rename_entry(
        &mut self,
        from: &str,
        to: &str,
        name: &str,
        size: u64,
        mtime: SystemTime,
    ) -> Option<u32> {
        let from_is_file = self.file_order.iter().any(|e| e.path == from);
        if from == to || (!from_is_file && !self.dir_order.iter().any(|e| e.path == from)) {
            return None;
        }
        self.erase(to);
        let order = if from_is_file {
            &mut self.file_order
        } else {
            &mut self.dir_order
        };
        let index = order.iter().position(|entry| entry.path == from)?;
        let row = &mut order[index];
        if row.metadata().is_some_and(|before| before != (size, mtime)) {
            row.content_revision += 1;
        }
        row.entry.path = to.to_owned();
        row.entry.name = name.to_owned();
        row.entry.size = size;
        row.entry.mtime = mtime;
        row.sort_key = sort_key(name);
        let index = Self::reseat(order, self.sort, index);
        self.commit();
        Some(index)
    }

    /// Re-seats one entry in its own order after its sort keys changed: remove
    /// from the old position, binary-search the new one, splice. Returns the
    /// new position.
    fn reseat(order: &mut Vec<Row>, mode: SortMode, old: usize) -> u32 {
        let row = order.remove(old);
        let idx = order
            .binary_search_by(|other| cmp_rows(mode, other, &row))
            .unwrap_or_else(|i| i);
        order.insert(idx, row);
        idx as u32
    }

    // --- bulk listing export ------------------------------------------------

    /// Serializes the whole listing into `buf` (little-endian, one read-lock pass):
    ///
    ///   u32 file_count, u32 dir_count, u64 session, u64 revision, i32 sort,
    ///   u32 directory_len, directory bytes (UTF-8, no NUL)
    ///   u32 opened_as (OPENED_DIR / OPENED_FILE), u32 named_len, named bytes:
    ///   what the open named (no bytes for a folder)
    ///   u32 siblings_known (0/1), u32 prev_len, u32 next_len, prev bytes,
    ///   next bytes: the folders before and after this one in its parent
    ///   (empty when there is none, and while siblings_known is 0)
    ///   then file_count + dir_count records (files first):
    ///     u64 id, u64 content_revision, u64 size, i64 mtime_ms,
    ///     u32 name_len, u32 path_len
    ///     name bytes, path bytes (no NUL)
    ///
    /// Returns (needed_bytes, file_count, dir_count). When `buf` is smaller than
    /// needed, nothing is written and needed_bytes tells the caller how much to
    /// allocate.
    pub fn write_listing(&self, buf: &mut [u8]) -> (usize, usize, usize) {
        let dir = self.dir().map(Path::to_string_lossy).unwrap_or_default();
        let prev = self.adjacent_dir(false).unwrap_or_default();
        let next = self.adjacent_dir(true).unwrap_or_default();
        let named = self.opened_named.as_deref().unwrap_or_default();
        let mut needed = 32 + dir.len() + 8 + named.len() + 12 + prev.len() + next.len();
        for e in self.file_order.iter().chain(&self.dir_order) {
            needed += 44 + e.name.len() + e.path.len();
        }
        let file_count = self.file_order.len();
        let dir_count = self.dir_order.len();
        if buf.len() < needed {
            return (needed, file_count, dir_count);
        }

        let mut off = 0usize;
        let mut put = |bytes: &[u8]| {
            buf[off..off + bytes.len()].copy_from_slice(bytes);
            off += bytes.len();
        };
        put(&(file_count as u32).to_le_bytes());
        put(&(dir_count as u32).to_le_bytes());
        put(&self.session.to_le_bytes());
        put(&self.revision.to_le_bytes());
        put(&(self.sort as i32).to_le_bytes());
        put(&(dir.len() as u32).to_le_bytes());
        put(dir.as_bytes());
        let opened_as = if self.opened_named.is_some() {
            OPENED_FILE
        } else {
            OPENED_DIR
        };
        put(&opened_as.to_le_bytes());
        put(&(named.len() as u32).to_le_bytes());
        put(named.as_bytes());
        put(&u32::from(self.siblings_known).to_le_bytes());
        put(&(prev.len() as u32).to_le_bytes());
        put(&(next.len() as u32).to_le_bytes());
        put(prev.as_bytes());
        put(next.as_bytes());
        for e in self.file_order.iter().chain(&self.dir_order) {
            put(&e.id.to_le_bytes());
            put(&e.content_revision.to_le_bytes());
            put(&e.size.to_le_bytes());
            put(&crate::time::mtime_ms(e.mtime).to_le_bytes());
            put(&u32::from(e.metadata().is_some()).to_le_bytes());
            put(&(e.name.len() as u32).to_le_bytes());
            put(&(e.path.len() as u32).to_le_bytes());
            put(e.name.as_bytes());
            put(e.path.as_bytes());
        }
        (needed, file_count, dir_count)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::UNIX_EPOCH;

    #[test]
    fn sort_measurements_cannot_overwrite_intervening_watcher_changes() {
        let mut state = DirectoryState::new(SortMode::Name);
        let file = |name: &str, size| EntryData {
            path: format!("/images/{name}"),
            name: name.into(),
            is_dir: false,
            size,
            mtime: UNIX_EPOCH,
        };
        let files = ["a", "b", "c", "d"].map(|name| file(name, UNKNOWN_SIZE));
        state.replace_all("/images".into(), files.into(), vec![]);
        let moved_id = state.file_order[1].id;
        state.update_entry_meta("/images/a", 9, UNIX_EPOCH).unwrap();
        state
            .rename_entry("/images/b", "/images/e", "e", 4, UNIX_EPOCH)
            .unwrap();
        state.remove_entry_by_path("/images/c").unwrap();
        let before = state.revision();
        assert!(!state.finish_sort(SortMode::Size, &[]));
        assert_eq!(state.revision(), before);
        let old = [file("a", 1), file("b", 4), file("c", 3), file("d", 2)];
        assert!(state.finish_sort(SortMode::Size, &old));
        assert_eq!(state.revision(), before + 1);
        let rows = state
            .file_order
            .iter()
            .map(|row| (row.name.as_str(), row.size, row.content_revision))
            .collect::<Vec<_>>();
        assert_eq!(rows, [("d", 2, 1), ("e", 4, 1), ("a", 9, 2)]);
        assert_eq!(state.file_order[1].id, moved_id);
    }

    #[test]
    fn measuring_a_row_preserves_its_identity_and_only_real_changes_advance_content() {
        let mut state = DirectoryState::new(SortMode::Name);
        let file = |size| EntryData {
            path: "/images/a.jpg".into(),
            name: "a.jpg".into(),
            is_dir: false,
            size,
            mtime: UNIX_EPOCH,
        };
        let install = |state: &mut DirectoryState, size| {
            state.replace_all("/images".into(), vec![file(size)], vec![]);
        };
        let identity = |state: &DirectoryState| {
            let row = &state.file_order[0];
            (row.id, row.content_revision)
        };
        install(&mut state, UNKNOWN_SIZE);
        let (id, revision) = identity(&state);
        assert!(!state.resort(SortMode::Time));
        assert!(state.entry_meta("/images/a.jpg").is_none());
        install(&mut state, 0);
        assert_eq!(identity(&state), (id, revision));
        install(&mut state, UNKNOWN_SIZE);
        assert_eq!(state.entry_meta("/images/a.jpg"), Some((0, UNIX_EPOCH)));
        install(&mut state, 42);
        assert_eq!(identity(&state), (id, revision + 1));
        assert!(state.resort(SortMode::Size));
    }
}
