//! The watcher's state machine: apply_event over the events the pairing
//! layer emits - membership, the hidden rule, rename semantics, and the
//! replace rule that decides by the disk instead of the record order. Pure:
//! tempdirs and real stats, no engine - the live half of the replace rule
//! (the kernel's own report shape) is watcher_live_tests'.

use qimgv_engine::watcher::{
    Applied, IgnoreReason, Out, Pairer, RawWatchEvent, RawWatchKind, Record, WatchAction,
    apply_event, subject_path,
};
use qimgv_engine::{NameFilter, SortMode};

// one inotify record, as the fd layer reads it: the raw shape the Pairer
// consumes (the pairing tests build the same thing)
fn rec(wd: i32, bits: u32, cookie: u32, name: Option<&str>) -> Record {
    Record {
        wd,
        bits,
        cookie,
        name: name.map(|s| s.to_string()),
    }
}

// --- state application --------------------------------------------------------

/// A raw event as the watcher thread would emit it for `dir`.
fn raw_event(dir: &std::path::Path, name: Option<&str>, kind: RawWatchKind) -> RawWatchEvent {
    RawWatchEvent {
        wd: 1,
        dir: dir.to_path_buf(),
        name: name.map(str::to_owned),
        kind,
    }
}

fn state_with_file() -> (
    qimgv_engine::DirectoryState,
    tempfile::TempDir,
    std::path::PathBuf,
) {
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("a.jpg"), b"x").unwrap();
    let mut st = qimgv_engine::DirectoryState::new(SortMode::Name);
    st.replace_all(
        dir.path().to_owned(),
        vec![qimgv_engine::EntryData {
            name: "a.jpg".into(),
            path: subject_path(dir.path(), "a.jpg"),
            is_dir: false,
            size: 1,
            mtime: std::time::UNIX_EPOCH,
        }],
        vec![],
    );
    let p = dir.path().join("a.jpg");
    (st, dir, p)
}

#[test]
fn apply_created_respects_filter_and_adds() {
    let (mut st, dir, _p) = state_with_file();
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();

    // filtered out
    std::fs::write(dir.path().join("skip.txt"), b"x").unwrap();
    let ev = raw_event(dir.path(), Some("skip.txt"), RawWatchKind::Created);
    assert_eq!(
        apply_event(&mut st, &filter, &overrides, false, &ev),
        WatchAction::Ignored(IgnoreReason::ExtensionRejected)
    );
    assert_eq!(st.file_count(), 1);

    // allowed → added
    std::fs::write(dir.path().join("b.jpg"), b"xx").unwrap();
    let ev = raw_event(dir.path(), Some("b.jpg"), RawWatchKind::Created);
    match apply_event(&mut st, &filter, &overrides, false, &ev) {
        WatchAction::Changed {
            kind: qimgv_engine::watcher::Applied::Added,
            path,
            ..
        } => {
            assert!(path.ends_with("b.jpg"));
        }
        other => panic!("unexpected: {other:?}"),
    }
    assert_eq!(st.file_count(), 2);
}

#[test]
fn apply_created_adds_directories_even_though_the_filter_rejects_their_names() {
    // The scanner and the watcher have to agree: scan.rs lists every directory
    // regardless of the extension whitelist, so a name like "newfolder" must still
    // reach the listing. Otherwise a folder created outside the app stays invisible.
    let (mut st, dir, _p) = state_with_file();
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();

    std::fs::create_dir(dir.path().join("newfolder")).unwrap();
    let ev = raw_event(dir.path(), Some("newfolder"), RawWatchKind::Created);
    match apply_event(&mut st, &filter, &overrides, false, &ev) {
        WatchAction::Changed {
            kind: qimgv_engine::watcher::Applied::Added,
            path,
            is_dir,
            ..
        } => {
            assert!(path.ends_with("newfolder"));
            assert!(is_dir, "the mutation must still report it as a directory");
        }
        other => panic!("unexpected: {other:?}"),
    }
    assert_eq!(st.dir_count(), 1);
    assert_eq!(st.file_count(), 1, "the pre-existing file is untouched");
}

#[test]
fn a_modification_can_reveal_a_directory_link_after_creation() {
    // On Windows the first stat can see only the link. A later change
    // reveals its target after the name was filtered or listed as a file.
    let (mut st, dir, file) = state_with_file();
    let filter = NameFilter::from_extensions(["jpg"]);
    let mut modify = |name| {
        let ev = raw_event(dir.path(), Some(name), RawWatchKind::Modified);
        apply_event(&mut st, &filter, &Default::default(), false, &ev)
    };
    std::fs::create_dir(dir.path().join("alias")).unwrap();
    assert!(matches!(
        modify("alias"),
        WatchAction::Changed {
            kind: Applied::Added,
            is_dir: true,
            ..
        }
    ));
    std::fs::remove_file(&file).unwrap();
    std::fs::create_dir(&file).unwrap();
    assert!(matches!(modify("a.jpg"), WatchAction::Reconcile { .. }));
}

#[test]
#[cfg(target_os = "linux")]
fn a_directory_symlink_keeps_its_group_across_moves() {
    // inotify describes the link itself. The target decides admission while
    // present, and only the listed row can tell us the type after removal.
    let (mut st, dir, _) = state_with_file();
    let target = tempfile::tempdir().unwrap();
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides = Default::default();
    let mut apply = |name, kind, expected| {
        let ev = raw_event(dir.path(), Some(name), kind);
        let listed = (expected != Applied::Removed).then_some(name);
        assert_eq!(
            apply_event(&mut st, &filter, &overrides, false, &ev),
            WatchAction::Changed {
                kind: expected,
                path: s(&dir.path().join(name)),
                is_dir: true,
                size: 0,
                mtime_ms: 0,
                index: 0,
            }
        );
        assert_eq!(st.file_count(), 1);
        assert_eq!(st.dir_at(0).map(|row| row.name.as_str()), listed);
    };
    let alias = dir.path().join("alias");
    let renamed = dir.path().join("alias.jpg");
    let outside = target.path().join("moved");
    std::os::unix::fs::symlink(target.path(), &alias).unwrap();
    apply("alias", RawWatchKind::Created, Applied::Added);
    std::fs::rename(&alias, &renamed).unwrap();
    apply(
        "alias.jpg",
        RawWatchKind::Renamed {
            from: "alias".into(),
        },
        Applied::Renamed { from: s(&alias) },
    );
    std::fs::rename(&renamed, &outside).unwrap();
    apply("alias.jpg", RawWatchKind::MovedFrom, Applied::Removed);
    std::fs::rename(&outside, &renamed).unwrap();
    apply("alias.jpg", RawWatchKind::MovedTo, Applied::Added);
    std::fs::remove_file(&renamed).unwrap();
    apply("alias.jpg", RawWatchKind::Deleted, Applied::Removed);

    // Replacing the link with an unlisted file retires both the link and
    // the source. A single removal would leave the old directory behind.
    std::os::unix::fs::symlink(target.path(), &alias).unwrap();
    apply("alias", RawWatchKind::Created, Applied::Added);
    std::fs::rename(dir.path().join("a.jpg"), &alias).unwrap();
    let kind = RawWatchKind::Renamed {
        from: "a.jpg".into(),
    };
    let ev = raw_event(dir.path(), Some("alias"), kind);
    assert_eq!(
        apply_event(&mut st, &filter, &overrides, false, &ev),
        WatchAction::Reconcile {
            dir: dir.path().to_owned(),
        }
    );
}

#[test]
fn apply_deleted_and_modified() {
    let (mut st, dir, p) = state_with_file();
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();

    // modify with fresh mtime → Changed{Modified}
    std::fs::write(&p, b"new content").unwrap();
    let ev = raw_event(dir.path(), Some("a.jpg"), RawWatchKind::Modified);
    assert!(matches!(
        apply_event(&mut st, &filter, &overrides, false, &ev),
        WatchAction::Changed {
            kind: qimgv_engine::watcher::Applied::Modified,
            ..
        }
    ));

    // delete → Changed{Removed}
    std::fs::remove_file(&p).unwrap();
    let ev = raw_event(dir.path(), Some("a.jpg"), RawWatchKind::Deleted);
    match apply_event(&mut st, &filter, &overrides, false, &ev) {
        WatchAction::Changed {
            kind: qimgv_engine::watcher::Applied::Removed,
            path,
            ..
        } => {
            assert!(path.ends_with("a.jpg"));
        }
        other => panic!("unexpected: {other:?}"),
    }
    assert_eq!(st.file_count(), 0);
}

#[test]
fn apply_overflow_requests_reconcile() {
    let (mut st, dir, _p) = state_with_file();
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();
    let ev = raw_event(dir.path(), None, RawWatchKind::Overflow);
    assert_eq!(
        apply_event(&mut st, &filter, &overrides, false, &ev),
        WatchAction::Reconcile {
            dir: dir.path().to_path_buf()
        }
    );
}

#[test]
fn a_delete_from_another_directory_cannot_empty_this_one() {
    // The listing's only writer is the engine, so a row disappears when the
    // event that removes it resolves to a path that is in the listing. This is
    // the shape of the production bug: /A's delete arriving after the watch
    // moved to /B. Because apply_event joins onto the directory *named by the
    // event*, /A/a.jpg is simply not in /B's listing — and a name that happens
    // to match is not enough.
    let (mut st, _dir, _p) = state_with_file();
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();
    let other = tempfile::tempdir().unwrap();

    let ev = raw_event(other.path(), Some("a.jpg"), RawWatchKind::Deleted);
    assert_eq!(
        apply_event(&mut st, &filter, &overrides, false, &ev),
        WatchAction::Ignored(IgnoreReason::WrongSubject)
    );
    assert_eq!(
        st.file_count(),
        1,
        "the row for /B/a.jpg survived a delete meant for /A"
    );

    // and a create named elsewhere lands where it was created, not here
    std::fs::write(other.path().join("c.jpg"), b"x").unwrap();
    let ev = raw_event(other.path(), Some("c.jpg"), RawWatchKind::Created);
    match apply_event(&mut st, &filter, &overrides, false, &ev) {
        WatchAction::Changed { path, .. } => panic!("a foreign create must not add a row: {path}"),
        WatchAction::Ignored(IgnoreReason::WrongSubject) => {}
        other => panic!("unexpected: {other:?}"),
    }
    assert_eq!(st.file_count(), 1);
}

#[test]
fn the_hidden_rule_is_the_scanner_s_rule() {
    // Both halves, because the scanner skips hidden entries BEFORE it reaches the
    // file/dir branch: a dot-named folder was not a member either. Before this,
    // the watcher admitted what the scanner had refused, and the next rescan took
    // the row back out — a listing that changed with nobody having changed it.
    let (mut st, dir, _p) = state_with_file();
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();

    std::fs::write(dir.path().join(".secret.jpg"), b"x").unwrap();
    let ev = raw_event(dir.path(), Some(".secret.jpg"), RawWatchKind::Created);
    assert_eq!(
        apply_event(&mut st, &filter, &overrides, false, &ev),
        WatchAction::Ignored(IgnoreReason::Hidden)
    );
    assert_eq!(
        st.file_count(),
        1,
        "a hidden file must not join the listing"
    );

    std::fs::create_dir(dir.path().join(".git")).unwrap();
    let ev = raw_event(dir.path(), Some(".git"), RawWatchKind::Created);
    assert_eq!(
        apply_event(&mut st, &filter, &overrides, false, &ev),
        WatchAction::Ignored(IgnoreReason::Hidden)
    );
    assert_eq!(st.dir_count(), 0, "nor may a hidden directory");

    // and the flag really is consulted rather than the check being hardcoded
    let ev = raw_event(dir.path(), Some(".secret.jpg"), RawWatchKind::Created);
    assert!(matches!(
        apply_event(&mut st, &filter, &overrides, true, &ev),
        WatchAction::Changed { .. }
    ));
    assert_eq!(
        st.file_count(),
        2,
        "show_hidden admits it, as the scanner would"
    );
}

// --- a rename, as one event ---------------------------------------------------

/// A listing of `names` (one byte each) over `dir`, in `sort`. The mtimes are
/// the epoch so a restat always sees the real file as newer — which is what
/// makes a Changed answer the expected one rather than a coin flip.
fn state_of(
    dir: &std::path::Path,
    names: &[&str],
    dirs: &[&str],
    sort: SortMode,
) -> qimgv_engine::DirectoryState {
    let file_entries = names.iter().map(|n| qimgv_engine::EntryData {
        name: (*n).into(),
        path: subject_path(dir, n),
        is_dir: false,
        size: 1,
        mtime: std::time::UNIX_EPOCH,
    });
    let dir_entries = dirs.iter().map(|n| qimgv_engine::EntryData {
        name: (*n).into(),
        path: subject_path(dir, n),
        is_dir: true,
        size: 0,
        mtime: std::time::UNIX_EPOCH,
    });
    let mut st = qimgv_engine::DirectoryState::new(sort);
    st.replace_all(
        dir.to_path_buf(),
        file_entries.collect(),
        dir_entries.collect(),
    );
    st
}

// The wire form of a subject path: what apply_event hands the engine and the
// FFI hands to C++. The suite keeps its OWN spelling deliberately — if it
// called the production helper the pin below would compare a function with
// itself and prove nothing. Both producers (scan baseline, watcher) read the
// one rule; this copy is the independent half of the equality.
fn s(p: &std::path::Path) -> String {
    let joined = p.to_string_lossy().into_owned();
    #[cfg(windows)]
    let joined = joined.replace('\\', "/");
    joined
}

#[test]
fn the_suite_wire_form_matches_the_producers() {
    // if either side of this equality changes its path-form rule alone, the
    // suite's expectations drift from the wire — this is the tripwire. It
    // reads both producers: subject_path (watcher events) and wire_path (the
    // scan baseline). One commit carried two copies of the rule and the pin
    // watched only one; a baseline/watcher divergence would list a file twice.
    let dir = tempfile::tempdir().unwrap();
    let p = dir.path().join("x.jpg");
    assert_eq!(
        s(&p),
        subject_path(dir.path(), "x.jpg"),
        "the suite's wire form and the watcher's must be one rule"
    );
    assert_eq!(
        s(&p),
        qimgv_engine::scan::wire_path(&p),
        "the scan baseline's wire form must be the same rule as the watcher's"
    );
}

#[test]
fn a_paired_rename_is_one_event_about_one_entry() {
    // The whole point of pairing the cookie: `mv a.jpg z.jpg` inside a watched
    // folder used to reach the consumer as Removed(a) + Added(z) — two rows
    // coming and going, so everything keyed on the entry (the selected row, the
    // queued thumbnail, the picture on screen) had to be rebuilt from the new
    // path and the old one forgotten. One event says what actually happened:
    // one entry, now at this path.
    let (mut st, dir, p) = state_with_file();
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();
    std::fs::rename(&p, dir.path().join("z.jpg")).unwrap();

    let ev = raw_event(
        dir.path(),
        Some("z.jpg"),
        RawWatchKind::Renamed {
            from: "a.jpg".into(),
        },
    );
    match apply_event(&mut st, &filter, &overrides, false, &ev) {
        WatchAction::Changed {
            kind: Applied::Renamed { from },
            path,
            size,
            mtime_ms,
            index,
            is_dir,
        } => {
            assert_eq!(from, s(&p), "the event names the path the entry had");
            assert_eq!(path, s(&dir.path().join("z.jpg")));
            assert_eq!(
                size, 1,
                "the destination's own stat, not the listing's memory"
            );
            assert_ne!(
                mtime_ms, 0,
                "a file's rename carries its real mtime, so the thumbnail cache can invalidate"
            );
            assert!(!is_dir);
            assert_eq!(index, 0, "one row, where the engine's order puts it");
        }
        other => panic!("unexpected: {other:?}"),
    }
    assert_eq!(
        st.file_count(),
        1,
        "a rename must not leave the old row behind"
    );
    assert!(st.contains_path(&s(&dir.path().join("z.jpg"))));
    assert!(!st.contains_path(&s(&p)));
}

#[test]
fn a_rename_moves_the_row_the_name_sort_says_to() {
    // A metadata update can keep its position under a name sort because the name
    // did not change; a rename changes the name, so the row has to be re-seated
    // in every mode and the index handed out has to be the new one.
    let dir = tempfile::tempdir().unwrap();
    for n in ["a.jpg", "b.jpg", "c.jpg"] {
        std::fs::write(dir.path().join(n), b"x").unwrap();
    }
    let mut st = state_of(
        dir.path(),
        &["a.jpg", "b.jpg", "c.jpg"],
        &[],
        SortMode::Name,
    );
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();

    std::fs::rename(dir.path().join("c.jpg"), dir.path().join("0.jpg")).unwrap();
    let ev = raw_event(
        dir.path(),
        Some("0.jpg"),
        RawWatchKind::Renamed {
            from: "c.jpg".into(),
        },
    );
    match apply_event(&mut st, &filter, &overrides, false, &ev) {
        WatchAction::Changed { index, .. } => assert_eq!(index, 0, "c.jpg's row is now first"),
        other => panic!("unexpected: {other:?}"),
    }
    let got: Vec<String> = (0..st.file_count())
        .map(|i| st.file_at(i).unwrap().name.clone())
        .collect();
    assert_eq!(
        got,
        vec!["0.jpg", "a.jpg", "b.jpg"],
        "the order follows the names it holds"
    );
}

#[test]
fn a_rename_onto_a_listed_name_overwrites_instead_of_leaving_two_rows() {
    // `mv a.jpg b.jpg` where both were listed: b.jpg's contents are gone, a.jpg's
    // inode is now at that path. The listing must end with one row at b.jpg and
    // a's metadata — and the event has to describe that result, because a
    // consumer that saw Added(b) after Removed(b) would have two rows to place
    // and only one file.
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("a.jpg"), b"aaaa").unwrap();
    std::fs::write(dir.path().join("b.jpg"), b"b").unwrap();
    let mut st = state_of(dir.path(), &["a.jpg", "b.jpg"], &[], SortMode::Name);
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();

    std::fs::rename(dir.path().join("a.jpg"), dir.path().join("b.jpg")).unwrap();
    let ev = raw_event(
        dir.path(),
        Some("b.jpg"),
        RawWatchKind::Renamed {
            from: "a.jpg".into(),
        },
    );
    match apply_event(&mut st, &filter, &overrides, false, &ev) {
        WatchAction::Changed {
            kind: Applied::Renamed { from },
            path,
            size,
            index,
            ..
        } => {
            assert_eq!(from, s(&dir.path().join("a.jpg")));
            assert_eq!(path, s(&dir.path().join("b.jpg")));
            assert_eq!(size, 4, "the row describes the file that is there now");
            assert_eq!(index, 0);
        }
        other => panic!("unexpected: {other:?}"),
    }
    assert_eq!(st.file_count(), 1);
    assert_eq!(st.file_at(0).unwrap().size, 4);
}

#[test]
fn an_unpaired_move_onto_a_listed_name_is_not_a_no_op() {
    // The same overwrite arriving from outside the watch (mv /elsewhere/a.jpg
    // here) has no MOVED_TO partner to pair with, so it is a bare MOVED_TO — and
    // answering it `AlreadyListed` used to leave a row whose size and mtime
    // described a file that no longer exists, with the thumbnail cache — which
    // validates by mtime, and now sees the mtime the moved-in file carries —
    // still serving the old picture.
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("b.jpg"), b"bbbb").unwrap();
    let mut st = state_of(dir.path(), &["b.jpg"], &[], SortMode::Name);
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();

    let ev = raw_event(dir.path(), Some("b.jpg"), RawWatchKind::MovedTo);
    match apply_event(&mut st, &filter, &overrides, false, &ev) {
        WatchAction::Changed {
            kind: Applied::Modified,
            path,
            size,
            ..
        } => {
            assert_eq!(path, s(&dir.path().join("b.jpg")));
            assert_eq!(size, 4);
        }
        other => panic!("unexpected: {other:?}"),
    }
    assert_eq!(
        st.file_count(),
        1,
        "an overwrite replaces a row, it does not add one"
    );
}

#[test]
fn a_rename_to_a_name_that_is_not_a_member_is_the_removal_it_was() {
    // The degradation has to be exact: a.jpg -> notes.txt is not listable, so
    // the only fact the listing has is that the row is gone — which is what an
    // unpaired MOVED_FROM reported before pairing existed.
    let (mut st, dir, p) = state_with_file();
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();
    std::fs::rename(&p, dir.path().join("notes.txt")).unwrap();

    let ev = raw_event(
        dir.path(),
        Some("notes.txt"),
        RawWatchKind::Renamed {
            from: "a.jpg".into(),
        },
    );
    match apply_event(&mut st, &filter, &overrides, false, &ev) {
        WatchAction::Changed {
            kind: Applied::Removed,
            path,
            ..
        } => assert_eq!(path, s(&p)),
        other => panic!("unexpected: {other:?}"),
    }
    assert_eq!(st.file_count(), 0);

    // and a hidden destination is not a member either
    let (mut st, dir, p) = state_with_file();
    std::fs::rename(&p, dir.path().join(".a.jpg")).unwrap();
    let ev = raw_event(
        dir.path(),
        Some(".a.jpg"),
        RawWatchKind::Renamed {
            from: "a.jpg".into(),
        },
    );
    assert!(matches!(
        apply_event(&mut st, &filter, &overrides, false, &ev),
        WatchAction::Changed {
            kind: Applied::Removed,
            ..
        }
    ));
    assert_eq!(st.file_count(), 0);
}

#[test]
fn a_rename_in_from_outside_the_watch_is_an_arrival() {
    // The source was never ours to rename, so there is no row to move: the
    // destination is an entry that appeared, exactly as an unpaired MOVED_TO said.
    let (mut st, dir, _p) = state_with_file();
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();
    std::fs::write(dir.path().join("in.jpg"), b"x").unwrap();

    let ev = raw_event(
        dir.path(),
        Some("in.jpg"),
        RawWatchKind::Renamed {
            from: "/somewhere/else/in.jpg".into(),
        },
    );
    match apply_event(&mut st, &filter, &overrides, false, &ev) {
        WatchAction::Changed {
            kind: Applied::Added,
            path,
            ..
        } => assert_eq!(path, s(&dir.path().join("in.jpg"))),
        other => panic!("unexpected: {other:?}"),
    }
    assert_eq!(st.file_count(), 2);
}

#[test]
fn a_renamed_directory_stays_canonical() {
    // Directories are canonical members (size 0, mtime epoch) whatever the disk
    // says, and a rename must not be the event that hands one real metadata —
    // that would let a size or time sort reorder it against the scanner's rule.
    let dir = tempfile::tempdir().unwrap();
    std::fs::create_dir(dir.path().join("sub")).unwrap();
    std::fs::write(dir.path().join("a.jpg"), b"x").unwrap();
    let mut st = state_of(dir.path(), &["a.jpg"], &["sub"], SortMode::Name);
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();
    std::fs::rename(dir.path().join("sub"), dir.path().join("sub2")).unwrap();

    let ev = raw_event(
        dir.path(),
        Some("sub2"),
        RawWatchKind::Renamed { from: "sub".into() },
    );
    match apply_event(&mut st, &filter, &overrides, false, &ev) {
        WatchAction::Changed {
            kind: Applied::Renamed { from },
            path,
            is_dir,
            size,
            mtime_ms,
            ..
        } => {
            assert!(is_dir, "the event must still say it is a folder");
            assert_eq!(from, s(&dir.path().join("sub")));
            assert_eq!(path, s(&dir.path().join("sub2")));
            assert_eq!(size, 0);
            assert_eq!(mtime_ms, 0);
        }
        other => panic!("unexpected: {other:?}"),
    }
    assert_eq!(st.dir_count(), 1);
    assert_eq!(st.file_count(), 1, "the file is untouched");
}

// --- atomic replace: a removal whose name is back on disk is an overwrite ------
//
// QSaveFile commits by renaming its temporary over the destination; std's
// rename is the same call (rename(2) / MoveFileEx(REPLACE_EXISTING)). inotify
// reports that as the move pair alone. ReadDirectoryChangesW reports the
// destination's REMOVED first, then the pair, and a read may split them across
// batches (19 of 40 runs under load on the Windows box), so no rule about record
// order can fold them. The removal is decided by the disk instead: the name is
// still there, so the row's file was replaced, not deleted.

/// Pairer + apply_event over `records`, with a batch end after the records
/// whose index is in `settle_after`; the applied changes in order.
fn apply_records(
    st: &mut qimgv_engine::DirectoryState,
    dir: &std::path::Path,
    records: &[Record],
    settle_after: &[usize],
) -> Vec<(Applied, String, u64)> {
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();
    let mut p = Pairer::new();
    let mut outs = Vec::new();
    for (i, r) in records.iter().enumerate() {
        outs.extend(p.intake(r.clone(), Some(dir), Some(7)));
        if settle_after.contains(&i) {
            outs.extend(p.settle());
        }
    }
    outs.extend(p.settle());
    let mut applied = Vec::new();
    for out in outs {
        if let Out::Report { ev, .. } | Out::Unpaired { ev, .. } = out
            && let WatchAction::Changed {
                kind, path, size, ..
            } = apply_event(st, &filter, &overrides, false, &ev)
        {
            applied.push((kind, path, size));
        }
    }
    applied
}

#[test]
fn a_windows_replace_is_one_modified_whether_or_not_a_read_splits_it() {
    // REMOVED b.jpg, OLD_NAME b.jpg.tmp, NEW_NAME b.jpg — as one batch, and
    // with a batch end after the removal, which is the split seen live.
    for settle_after in [&[][..], &[0][..], &[1][..]] {
        let dir = tempfile::tempdir().unwrap();
        std::fs::write(dir.path().join("b.jpg"), b"b").unwrap();
        let mut st = state_of(dir.path(), &["b.jpg"], &[], SortMode::Name);
        std::fs::write(dir.path().join("b.jpg.tmp"), b"bbbb").unwrap();
        std::fs::rename(dir.path().join("b.jpg.tmp"), dir.path().join("b.jpg")).unwrap();
        let applied = apply_records(
            &mut st,
            dir.path(),
            &[
                rec(7, 0x200, 0, Some("b.jpg")),
                rec(7, 0x40, 5, Some("b.jpg.tmp")),
                rec(7, 0x80, 5, Some("b.jpg")),
            ],
            settle_after,
        );
        match applied.as_slice() {
            [(Applied::Modified, path, 4)] => assert_eq!(path, &s(&dir.path().join("b.jpg"))),
            other => panic!(
                "split {settle_after:?}: one Modified for the listed row, \
                 not a removal and an arrival: {other:?}"
            ),
        }
        assert_eq!(st.file_count(), 1);
    }
}

#[test]
fn a_removal_of_a_name_still_on_disk_keeps_the_row_and_takes_the_new_contents() {
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("b.jpg"), b"bbbb").unwrap();
    let mut st = state_of(dir.path(), &["b.jpg"], &[], SortMode::Name);
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();
    let ev = raw_event(dir.path(), Some("b.jpg"), RawWatchKind::Deleted);
    match apply_event(&mut st, &filter, &overrides, false, &ev) {
        WatchAction::Changed {
            kind: Applied::Modified,
            path,
            size: 4,
            ..
        } => assert_eq!(path, s(&dir.path().join("b.jpg"))),
        other => panic!("{other:?}"),
    }
    assert_eq!(st.file_count(), 1);
    // the same removal again: the row already says what the disk says
    assert_eq!(
        apply_event(&mut st, &filter, &overrides, false, &ev),
        WatchAction::Ignored(IgnoreReason::MtimeUnchanged)
    );
}

#[test]
fn a_delete_and_recreate_before_the_delete_is_applied_is_one_modified() {
    // The Linux face of the same rule: DELETE then CREATE of the name, both
    // applied after the new file is there. The row stays; the create finds it.
    let dir = tempfile::tempdir().unwrap();
    let p = dir.path().join("b.jpg");
    std::fs::write(&p, b"b").unwrap();
    let mut st = state_of(dir.path(), &["b.jpg"], &[], SortMode::Name);
    std::fs::remove_file(&p).unwrap();
    std::fs::write(&p, b"bbbbbb").unwrap();
    let applied = apply_records(
        &mut st,
        dir.path(),
        &[
            rec(7, 0x200, 0, Some("b.jpg")),
            rec(7, 0x100, 0, Some("b.jpg")),
        ],
        &[],
    );
    assert!(
        matches!(applied.as_slice(), [(Applied::Modified, _, 6)]),
        "{applied:?}"
    );
    assert_eq!(st.file_count(), 1);
}

#[test]
fn a_removal_whose_name_is_gone_or_no_longer_a_file_still_removes_the_row() {
    let dir = tempfile::tempdir().unwrap();
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();
    let ev = raw_event(dir.path(), Some("b.jpg"), RawWatchKind::Deleted);

    // gone
    let mut st = state_of(dir.path(), &["b.jpg"], &[], SortMode::Name);
    assert!(matches!(
        apply_event(&mut st, &filter, &overrides, false, &ev),
        WatchAction::Changed {
            kind: Applied::Removed,
            ..
        }
    ));
    assert_eq!(st.file_count(), 0);

    // a directory took the name: the file row goes, the directory arrives
    // through its own create
    std::fs::create_dir(dir.path().join("b.jpg")).unwrap();
    let mut st = state_of(dir.path(), &["b.jpg"], &[], SortMode::Name);
    assert!(matches!(
        apply_event(&mut st, &filter, &overrides, false, &ev),
        WatchAction::Changed {
            kind: Applied::Removed,
            ..
        }
    ));
    assert_eq!(st.file_count(), 0);

    // a removal for a name never listed stays nothing, even if it exists
    std::fs::write(dir.path().join("c.jpg"), b"c").unwrap();
    let mut st = state_of(dir.path(), &[], &[], SortMode::Name);
    let ev = raw_event(dir.path(), Some("c.jpg"), RawWatchKind::Deleted);
    assert_eq!(
        apply_event(&mut st, &filter, &overrides, false, &ev),
        WatchAction::Ignored(IgnoreReason::NotListed)
    );
}

#[test]
fn the_watcher_admits_the_named_file_on_the_scanners_content_rule() {
    // Same question the scan asks (scan.rs `allowed`): named AND an image head.
    // A rule that differed would make the file a member to one side and not
    // the other, and the next rescan would undo the watcher's answer.
    let (mut st, dir, _p) = state_with_file();
    let filter = NameFilter::from_extensions(["jpg"]);
    let mut overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();

    let txt = dir.path().join("notes.txt");
    let dat = dir.path().join("photo.dat");
    overrides.insert(txt.clone());
    std::fs::write(&txt, b"just some text").unwrap();
    let ev = raw_event(dir.path(), Some("notes.txt"), RawWatchKind::Created);
    assert_eq!(
        apply_event(&mut st, &filter, &overrides, false, &ev),
        WatchAction::Ignored(IgnoreReason::ExtensionRejected)
    );

    overrides.clear();
    overrides.insert(dat.clone());
    std::fs::write(&dat, b"\xff\xd8\xff\xe0\x00\x10JFIF\x00").unwrap();
    let ev = raw_event(dir.path(), Some("photo.dat"), RawWatchKind::Created);
    assert!(
        matches!(
            apply_event(&mut st, &filter, &overrides, false, &ev),
            WatchAction::Changed { .. }
        ),
        "a named file with an image head is a member"
    );
    assert!(st.contains_path(&subject_path(dir.path(), "photo.dat")));

    // an image head on a name nobody named is still the whitelist's call
    let other = dir.path().join("other.dat");
    std::fs::write(&other, b"\xff\xd8\xff\xe0\x00\x10JFIF\x00").unwrap();
    let ev = raw_event(dir.path(), Some("other.dat"), RawWatchKind::Created);
    assert_eq!(
        apply_event(&mut st, &filter, &overrides, false, &ev),
        WatchAction::Ignored(IgnoreReason::ExtensionRejected)
    );
}

// Keep a shared read handle open across remove_file. Once the name is gone,
// a REMOVED record must drop the row even while that handle is open.
#[test]
#[cfg(windows)]
fn removed_drops_the_row_after_remove_file_with_an_open_reader() {
    use std::os::windows::fs::OpenOptionsExt;
    const FILE_SHARE_READ: u32 = 0x1;
    const FILE_SHARE_WRITE: u32 = 0x2;
    const FILE_SHARE_DELETE: u32 = 0x4;

    let (mut st, dir, p) = state_with_file();
    let filter = NameFilter::from_extensions(["jpg"]);
    let overrides: std::collections::HashSet<std::path::PathBuf> = Default::default();

    let held = std::fs::OpenOptions::new()
        .read(true)
        .share_mode(FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE)
        .open(&p)
        .unwrap();
    std::fs::remove_file(&p).unwrap();

    let meta = std::fs::metadata(&p);
    assert_eq!(
        meta.as_ref().err().map(|e| e.kind()),
        Some(std::io::ErrorKind::NotFound),
        "the name is gone after remove_file"
    );

    let ev = raw_event(dir.path(), Some("a.jpg"), RawWatchKind::Deleted);
    match apply_event(&mut st, &filter, &overrides, false, &ev) {
        WatchAction::Changed {
            kind: qimgv_engine::watcher::Applied::Removed,
            ..
        } => {}
        other => panic!("unexpected: {other:?}"),
    }
    assert_eq!(
        st.file_count(),
        0,
        "REMOVED drops the row before the shared handle closes"
    );
    drop(held);
    assert!(
        std::fs::metadata(&p).is_err(),
        "the name stays gone after the shared handle closes"
    );
}
