use std::fs;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering as AtomicOrdering};
use std::time::{Duration, Instant, UNIX_EPOCH};

use crate::error::EngineError;
use crate::filter::NameFilter;
use crate::model::{EntryData, UNKNOWN_SIZE};

#[derive(Clone)]
pub struct ScanOptions {
    pub show_hidden: Arc<AtomicBool>,
    pub filter: NameFilter,
    /// The file the user named on OpenDir: a member past the extension
    /// whitelist and the hidden rule, for that session only.
    pub overrides: Arc<std::sync::Mutex<std::collections::HashSet<PathBuf>>>,
}

#[derive(Debug, Default)]
pub struct ScanOutput {
    pub files: Vec<EntryData>,
    pub dirs: Vec<EntryData>,
    pub metadata_time: Duration,
}

/// One pass over a single directory. Per-entry failures are skipped with a
/// warning (matching qimgv's behavior); only a failure to open the directory
/// itself is fatal.
///
/// Note on parity with directorymanager.cpp: directory entries get no
/// size/mtime (same as FSEntry defaults); symlink targets are followed for
/// type detection (fs::directory_entry::is_directory() behavior).
/// The listing's hidden rule, in one place. The scanner consulted it and the
/// watcher did not, so a dot-named file or folder created while show_hidden was
/// false became a row the next rescan would remove: one path was a member and a
/// non-member depending on which code looked at it. The file the user named
/// (`overrides`) is the one exception: it is a member even while hidden.
pub fn is_hidden(path: &Path, name: &str) -> bool {
    hidden_with(name, || fs::metadata(path))
}

pub(crate) fn hidden_with(
    name: &str,
    metadata: impl FnOnce() -> std::io::Result<fs::Metadata>,
) -> bool {
    // The dotfile half is the fork's own semantic and holds on every platform
    // (the hidden rule is one rule: a dot-named entry is not a member while
    // show_hidden is false, whatever the file system says). Windows adds the
    // file-system hidden attribute on top — the only platform-specific fact
    // here.
    if name.starts_with('.') {
        return true;
    }
    #[cfg(windows)]
    {
        metadata()
            .map(|m| std::os::windows::fs::MetadataExt::file_attributes(&m) & 0x2 != 0)
            .unwrap_or(false)
    }
    #[cfg(not(windows))]
    {
        let _ = metadata;
        false
    }
}

fn hidden_entry(entry: &fs::DirEntry, name: &str) -> bool {
    hidden_with(name, || {
        if entry.file_type()?.is_symlink() {
            fs::metadata(entry.path())
        } else {
            // Windows already returned the attributes in the find record.
            entry.metadata()
        }
    })
}

/// THE wire form of a listing path: what the FFI hands to C++, and what the
/// listing keys its rows on. Two producers mint subjects — the scan baseline
/// (`full_path` per entry) and the watcher (the consumed watch dir joined with
/// a record's name) — and if the two spell one path differently, the same file
/// arrives twice: a row the mirror cannot match, an add that removes nothing.
/// So the rule lives here, once, and both producers call it. (It was two
/// copies of `replace('\\', "/')` for one commit; the drift pin that would
/// have caught a divergence watched only the watcher's copy.)
///
/// Qt's forward slashes on Windows, because the C++ side compares paths as
/// strings against the form it opened the directory with. POSIX joins are
/// byte-exact — a backslash is a legal filename character there — and the
/// no-op replace keeps that side identical.
pub fn wire_path(path: &Path) -> String {
    let joined = path.to_string_lossy().into_owned();
    #[cfg(windows)]
    let joined = joined.replace('\\', "/");
    joined
}

pub fn scan_directory(path: &Path, opts: &ScanOptions) -> Result<ScanOutput, EngineError> {
    scan_listing(path, opts, false)
}

pub(crate) fn scan_listing(
    path: &Path,
    opts: &ScanOptions,
    defer_metadata: bool,
) -> Result<ScanOutput, EngineError> {
    let show_hidden = opts.show_hidden.load(AtomicOrdering::Relaxed);
    let named: std::collections::HashSet<PathBuf> =
        opts.overrides.lock().map(|o| o.clone()).unwrap_or_default();
    let mut out = ScanOutput::default();
    let diagnostics = if std::env::var_os("QIMGV_DIAGNOSTICS").is_some() {
        crate::logging::environment_flag("QIMGV_DIAGNOSTICS")
    } else {
        crate::logging::environment_flag("QIMGV_DEBUG")
    };
    let trace = crate::logging::environment_flag("QIMGV_DIR_TRACE") || diagnostics;

    let rd = fs::read_dir(path).map_err(|source| EngineError::Io {
        path: path.to_owned(),
        source,
    })?;

    for entry in rd {
        let entry = match entry {
            Ok(e) => e,
            Err(source) => {
                log::warn!("scan: unreadable entry in {}: {source}", path.display());
                continue;
            }
        };
        let name = match entry.file_name().into_string() {
            Ok(n) => n,
            Err(_) => {
                log::warn!("scan: skipping non-UTF-8 name in {}", path.display());
                continue;
            }
        };
        let full_path = entry.path();
        let explicitly_named = named.contains(&full_path);
        if !show_hidden && !explicitly_named && hidden_entry(&entry, &name) {
            continue;
        }

        let mut file_type = match entry.file_type() {
            Ok(ft) => ft,
            Err(source) => {
                log::warn!("scan: {}: {source}", path.display());
                continue;
            }
        };
        let mut target = None;
        if file_type.is_symlink() {
            // DirEntry::file_type()/metadata() do not follow links; qimgv
            // (via std::filesystem) does.
            match fs::metadata(&full_path) {
                Ok(m) => {
                    file_type = m.file_type();
                    target = Some(m);
                }
                Err(source) => {
                    log::warn!("scan: stat {}: {source}", entry.path().display());
                    continue;
                }
            }
        }

        // one wire form, shared with the watcher (see wire_path)
        let full_str = wire_path(&full_path);

        // The whitelist first: it costs no read. The file the user named is a
        // member past it only when its content is an image (meta::sniff), so a
        // renamed JPEG opens and notes.txt does not. Only that one path is ever
        // read here, and only when its name misses. The watcher asks the same
        // question (watcher/apply.rs admitted_metadata).
        let allowed =
            opts.filter.matches(&name) || (explicitly_named && crate::meta::sniff(&full_path));

        if file_type.is_dir() {
            out.dirs.push(EntryData {
                name,
                path: full_str,
                is_dir: true,
                size: 0,
                mtime: UNIX_EPOCH,
            });
        } else if allowed {
            // Windows supplies these fields in the directory record. A link's
            // target was already read above, and the named file is in use now.
            if defer_metadata
                && !cfg!(windows)
                && !explicitly_named
                && target.is_none()
                && file_type.is_file()
            {
                out.files.push(EntryData {
                    name,
                    path: full_str,
                    is_dir: false,
                    size: UNKNOWN_SIZE,
                    mtime: UNIX_EPOCH,
                });
                continue;
            }
            let start = trace.then(Instant::now);
            let metadata = target.map_or_else(|| entry.metadata(), Ok);
            if let Some(start) = start {
                out.metadata_time += start.elapsed();
            }
            let meta = match metadata {
                Ok(m) => m,
                Err(source) => {
                    log::warn!("scan: stat {full_str}: {source}");
                    continue;
                }
            };
            out.files.push(EntryData {
                name,
                path: full_str,
                is_dir: false,
                size: meta.len(),
                mtime: meta.modified().unwrap_or(UNIX_EPOCH),
            });
        }
    }
    Ok(out)
}

/// The subdirectories of `path`, under the listing's own rules: the hidden rule
/// (`is_hidden`, Windows attribute included) and symlinks followed, as
/// `scan_directory` decides a directory row. `keep` is listed whatever the
/// hidden rule says: the folder a listing is about is a member of its parent's
/// order even while hidden, or it would have no neighbours.
pub fn list_subdirs(
    path: &Path,
    opts: &ScanOptions,
    keep: &Path,
) -> Result<Vec<EntryData>, EngineError> {
    let show_hidden = opts.show_hidden.load(AtomicOrdering::Relaxed);
    let rd = fs::read_dir(path).map_err(|source| EngineError::Io {
        path: path.to_owned(),
        source,
    })?;
    let mut out = Vec::new();
    for entry in rd {
        let Ok(entry) = entry else { continue };
        let Ok(name) = entry.file_name().into_string() else {
            continue;
        };
        let full_path = entry.path();
        if !show_hidden && full_path != keep && hidden_entry(&entry, &name) {
            continue;
        }
        let is_dir = match entry.file_type() {
            Ok(ft) if ft.is_symlink() => fs::metadata(&full_path).is_ok_and(|m| m.is_dir()),
            Ok(ft) => ft.is_dir(),
            Err(_) => false,
        };
        if is_dir {
            out.push(EntryData {
                name,
                path: wire_path(&full_path),
                is_dir: true,
                size: 0,
                mtime: UNIX_EPOCH,
            });
        }
    }
    Ok(out)
}
