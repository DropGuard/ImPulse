//! Live watching through a real engine: the session discipline, the
//! watch's delivery, the burst, the named file's per-session admission, and
//! the atomic replace as the kernel actually reports it. These drive the
//! real fd machinery and carry #[cfg_attr(miri, ignore)] - the interpreter
//! never sees them. The replace rule's synthetic half is
//! watcher_apply_tests'.

use std::sync::atomic::AtomicBool;
use std::sync::{Arc, mpsc};
use std::time::Duration;

use qimgv_engine::{Command, Engine, EngineConfig, Event, NameFilter, SortMode, WatchChangeKind};

// the listing's wire form of a path: what assertions on paths compare against
fn s(p: &std::path::Path) -> String {
    qimgv_engine::scan::wire_path(p)
}

// --- live watching through a real engine ---------------------------------------

#[cfg_attr(miri, allow(dead_code))]
fn config() -> EngineConfig {
    EngineConfig {
        show_hidden: Arc::new(AtomicBool::new(false)),
        filter: NameFilter::from_extensions(["jpg"]),
        initial_sort: SortMode::Name,
    }
}

#[cfg_attr(miri, allow(dead_code))]
fn wait_for(engine: &Engine, pred: impl Fn(&qimgv_engine::DirectoryState) -> bool, secs: u64) {
    let deadline = std::time::Instant::now() + Duration::from_secs(secs);
    loop {
        if pred(&engine.state.read().unwrap()) {
            return;
        }
        assert!(
            std::time::Instant::now() < deadline,
            "timed out waiting on engine state"
        );
        std::thread::sleep(Duration::from_millis(5));
    }
}

/// Drains until an event carrying a session id shows up, and returns that id.
#[cfg_attr(miri, allow(dead_code))]
fn next_session_event(engine: &qimgv_engine::Engine) -> u64 {
    let deadline = std::time::Instant::now() + Duration::from_secs(10);
    loop {
        match engine.try_event() {
            Some(Event::DirListed { epoch, .. }) | Some(Event::OpenFailed { epoch, .. }) => {
                return epoch;
            }
            Some(_) => {}
            None => assert!(
                std::time::Instant::now() < deadline,
                "no listing event arrived"
            ),
        }
        std::thread::sleep(Duration::from_millis(5));
    }
}

#[test]
#[cfg_attr(miri, ignore = "drives the real fd machinery: no interpreter")]
fn an_engine_initiated_rescan_answers_the_session_it_belongs_to() {
    // The stale-scan guard asks "is this job the newest session", so the only
    // thing allowed to start a session is a request. Deleting the watched folder
    // makes the engine re-scan it on its own initiative — and that rescan used to
    // ALLOCATE a session id. The instant it did, an open the caller had just
    // allocated looked older than the engine's own bookkeeping, so the loop threw
    // its result away and emitted nothing about the decision: the caller waits
    // forever for a listing nobody cancelled out loud.
    let (tx, _rx) = mpsc::channel::<()>();
    let engine = Engine::spawn(
        config(),
        Arc::new(move || {
            let _ = tx.send(());
        }),
    );

    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("a.jpg"), b"x").unwrap();
    let opened = engine.next_epoch();
    engine
        .send(Command::Open {
            target: dir.path().to_owned(),
            sort: None,
            epoch: opened,
        })
        .unwrap();
    assert_eq!(next_session_event(&engine), opened);

    // the engine's own reason to re-scan: the watched folder is gone
    std::fs::remove_dir_all(dir.path()).unwrap();
    assert_eq!(
        next_session_event(&engine),
        opened,
        "an internal rescan started a new session and can cancel an open in flight"
    );
}

#[test]
#[cfg_attr(miri, ignore = "drives the real fd machinery: no interpreter")]
fn live_watch_applies_creates_and_deletes() {
    let (notify_tx, _notify_rx) = mpsc::channel::<()>();
    let engine = Engine::spawn(
        config(),
        Arc::new(move || {
            let _ = notify_tx.send(());
        }),
    );

    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("a.jpg"), b"x").unwrap();
    engine
        .send(Command::Open {
            target: dir.path().to_owned(),
            sort: None,
            epoch: engine.next_epoch(),
        })
        .unwrap();
    wait_for(&engine, |st| st.file_count() == 1, 10);

    // create → watch → state gains the entry without a rescan
    std::fs::write(dir.path().join("b.jpg"), b"x").unwrap();
    wait_for(&engine, |st| st.file_count() == 2, 10);

    // delete → gone
    std::fs::remove_file(dir.path().join("b.jpg")).unwrap();
    wait_for(&engine, |st| st.file_count() == 1, 10);
}

#[test]
#[cfg_attr(miri, ignore = "drives the real fd machinery: no interpreter")]
fn the_watcher_pairs_a_live_rename_into_one_event() {
    // The unit tests say what a paired event means; this says the kernel really
    // gives the watcher thread something pairable. A rename inside a watched
    // folder is one MOVED_FROM and one MOVED_TO sharing a cookie, and the cookie
    // exists nowhere else in the pipeline — so if the pairing is wrong, the
    // consumer gets the old Removed+Added pair (silent, and the reason this was
    // worth changing) or nothing at all (the row vanishes). Both are asserted
    // against, and so is the count: one event, not two.
    let (tx, _rx) = mpsc::channel::<()>();
    let engine = Engine::spawn(
        config(),
        Arc::new(move || {
            let _ = tx.send(());
        }),
    );

    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("a.jpg"), b"x").unwrap();
    engine
        .send(Command::Open {
            target: dir.path().to_owned(),
            sort: None,
            epoch: engine.next_epoch(),
        })
        .unwrap();
    wait_for(&engine, |st| st.file_count() == 1, 10);
    // the listing event this open produced is not what this test is about
    while engine.try_event().is_some() {}

    let old = dir.path().join("a.jpg");
    let new = dir.path().join("z.jpg");
    let (want_old, want_new) = (s(&old), s(&new));
    std::fs::rename(&old, &new).unwrap();

    let deadline = std::time::Instant::now() + Duration::from_secs(10);
    let mut renamed: Vec<(String, String)> = Vec::new();
    let mut other_mutations = 0;
    loop {
        if let Some(Event::Mutated { kind, path, .. }) = engine.try_event() {
            match kind {
                WatchChangeKind::Renamed { from } => renamed.push((from, path)),
                _ => other_mutations += 1,
            }
        }
        if !renamed.is_empty() || std::time::Instant::now() >= deadline {
            break;
        }
        std::thread::sleep(Duration::from_millis(5));
    }
    // give a second half a chance to show up before judging the count
    std::thread::sleep(Duration::from_millis(200));
    while let Some(ev) = engine.try_event() {
        if matches!(ev, Event::Mutated { .. }) {
            other_mutations += 1;
        }
    }
    assert_eq!(
        renamed.len(),
        1,
        "no rename event arrived (other mutations: {other_mutations})"
    );
    assert_eq!(
        renamed[0].0, want_old,
        "the event names the path the entry had"
    );
    assert_eq!(renamed[0].1, want_new);
    assert_eq!(
        other_mutations, 0,
        "a paired rename must not also arrive as the remove+add pair it replaced"
    );

    wait_for(
        &engine,
        |st| st.file_count() == 1 && st.contains_path(&want_new),
        10,
    );
}

#[test]
#[cfg_attr(miri, ignore = "drives the real fd machinery: no interpreter")]
fn live_watch_burst_keeps_up() {
    // the drain discipline: 2000 creates in a burst must all land in the
    // state (the kernel queue must not lose events at this scale)
    let (notify_tx, _notify_rx) = mpsc::channel::<()>();
    let engine = Engine::spawn(
        config(),
        Arc::new(move || {
            let _ = notify_tx.send(());
        }),
    );

    let dir = tempfile::tempdir().unwrap();
    engine
        .send(Command::Open {
            target: dir.path().to_owned(),
            sort: None,
            epoch: engine.next_epoch(),
        })
        .unwrap();
    wait_for(&engine, |st| st.dir() == Some(dir.path()), 10);

    for i in 0..2000 {
        std::fs::write(dir.path().join(format!("f{i:05}.jpg")), b"x").unwrap();
    }
    wait_for(&engine, |st| st.file_count() == 2000, 60);
}

fn wire(path: &std::path::Path) -> String {
    qimgv_engine::scan::wire_path(path)
}

#[test]
#[cfg_attr(miri, ignore = "drives the real fd machinery: no interpreter")]
fn the_named_file_is_listed_past_the_whitelist_and_the_hidden_rule_for_its_session_only() {
    let (notify_tx, _notify_rx) = mpsc::channel::<()>();
    let engine = Engine::spawn(
        config(),
        Arc::new(move || {
            let _ = notify_tx.send(());
        }),
    );

    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("a.jpg"), b"x").unwrap();
    // named past the whitelist only on an image head (meta::sniff); .cover.jpg
    // is on the whitelist, so its content is not asked
    std::fs::write(
        dir.path().join("photo.jpg_bak"),
        b"\xff\xd8\xff\xe0\x00\x10JFIF\x00",
    )
    .unwrap();
    std::fs::write(dir.path().join(".cover.jpg"), b"x").unwrap();
    std::fs::write(dir.path().join(".other.jpg"), b"x").unwrap();
    let listed = |engine: &Engine| -> Vec<String> {
        let st = engine.state.read().unwrap();
        (0..st.file_count())
            .map(|i| st.file_at(i).unwrap().name.clone())
            .collect()
    };

    // an unlisted extension, named: listed from the first scan, kept by a resort
    engine
        .send(Command::Open {
            target: dir.path().join("photo.jpg_bak"),
            sort: None,
            epoch: engine.next_epoch(),
        })
        .unwrap();
    wait_for(
        &engine,
        |st| st.dir() == Some(dir.path()) && st.file_count() == 2,
        10,
    );
    engine.send(Command::SetSort(SortMode::NameDesc)).unwrap();
    wait_for(&engine, |st| st.sort() == SortMode::NameDesc, 10);
    assert_eq!(
        listed(&engine),
        vec!["photo.jpg_bak", "a.jpg"],
        "the named file is not a member"
    );

    // a hidden file, named: listed, and the other hidden file still is not
    engine
        .send(Command::Open {
            target: dir.path().join(".cover.jpg"),
            sort: Some(SortMode::Name),
            epoch: engine.next_epoch(),
        })
        .unwrap();
    wait_for(
        &engine,
        |st| st.sort() == SortMode::Name && st.contains_path(&wire(&dir.path().join(".cover.jpg"))),
        10,
    );
    assert_eq!(
        listed(&engine),
        vec![".cover.jpg", "a.jpg"],
        "hidden rule: only the named file passes"
    );

    // the next open names nothing: neither earlier named file survives it
    engine
        .send(Command::Open {
            target: dir.path().to_owned(),
            sort: None,
            epoch: engine.next_epoch(),
        })
        .unwrap();
    wait_for(&engine, |st| st.file_count() == 1, 10);
    assert_eq!(
        listed(&engine),
        vec!["a.jpg"],
        "a named file outlived its session"
    );
}

#[test]
#[cfg_attr(miri, ignore = "drives the real fd machinery: no interpreter")]
fn operations_on_a_settled_folder_all_land_in_the_listing() {
    // The C++ suite's remaining divergence happens with the folder already
    // settled: everything below occurs after the initial scan landed, so this
    // reproduces the shape without racing a watch installation. If an operation
    // is lost, it was lost by something named here — a filter, a membership test,
    // or the kernel not telling us at all — and the message says which end state
    // was reached.
    let (tx, _rx) = mpsc::channel::<()>();
    let engine = Engine::spawn(
        config(),
        Arc::new(move || {
            let _ = tx.send(());
        }),
    );
    let dir = tempfile::tempdir().unwrap();
    for name in ["img1.jpg", "img2.jpg", "img10.jpg"] {
        std::fs::write(dir.path().join(name), b"x").unwrap();
    }
    std::fs::create_dir(dir.path().join("subdir")).unwrap();
    engine
        .send(Command::Open {
            target: dir.path().to_owned(),
            sort: None,
            epoch: engine.next_epoch(),
        })
        .unwrap();
    // settled first: three jpgs listed, skip-nothing, and the folder is quiet
    wait_for(&engine, |st| st.file_count() == 3, 10);
    std::thread::sleep(Duration::from_millis(50));

    std::fs::write(dir.path().join("IMG2.jpg"), b"x").unwrap();
    std::fs::write(dir.path().join("img 10.jpg"), b"x").unwrap();
    std::fs::write(dir.path().join("10.jpg"), b"x").unwrap();
    std::fs::remove_file(dir.path().join("img1.jpg")).unwrap();
    let f = dir.path().join("img2.jpg");
    let mut h = std::fs::OpenOptions::new().append(true).open(&f).unwrap();
    std::io::Write::write_all(&mut h, b"appended").unwrap();
    drop(h);

    let want: Vec<String> = {
        let mut v: Vec<String> = std::fs::read_dir(dir.path())
            .unwrap()
            .filter_map(|e| e.ok())
            .map(|e| e.file_name().to_string_lossy().into_owned())
            .filter(|n| n.ends_with(".jpg"))
            .collect();
        v.sort();
        v
    };
    let deadline = std::time::Instant::now() + Duration::from_secs(5);
    let got = loop {
        // the read guard dies with this block, BEFORE the sleep: a guard held
        // across the wait starves the engine loop's writer for the whole
        // deadline (std's RwLock has no writer priority), and the state this
        // loop is waiting for can never land
        let v: Vec<String> = {
            let st = engine.state.read().unwrap();
            (0..st.file_count())
                .filter_map(|i| st.file_at(i).map(|r| r.name.clone()))
                .collect()
        };
        let mut sorted = v;
        sorted.sort();
        if sorted == want || std::time::Instant::now() >= deadline {
            break sorted;
        }
        std::thread::sleep(Duration::from_millis(5));
    };
    assert_eq!(
        got, want,
        "engine listing holds {:?} while the folder holds {:?}",
        got, want
    );
}

#[test]
#[cfg_attr(miri, ignore = "drives the real fd machinery: no interpreter")]
fn an_atomic_replace_of_a_listed_file_keeps_its_row() {
    // The live half, on both platforms: whatever the kernel reports for a
    // rename over a listed name, and however a read splits it, the engine must
    // answer one Modified for that path — a Removed+Added pair is the new-ID
    // answer the disk check exists to end. On Windows this needs CPU load to
    // split the records; idle it passes either way.
    let (tx, _rx) = mpsc::channel::<()>();
    let engine = Engine::spawn(
        config(),
        Arc::new(move || {
            let _ = tx.send(());
        }),
    );
    let dir = tempfile::tempdir().unwrap();
    let target = dir.path().join("b.jpg");
    std::fs::write(&target, b"b").unwrap();
    engine
        .send(Command::Open {
            target: dir.path().to_owned(),
            sort: None,
            epoch: engine.next_epoch(),
        })
        .unwrap();
    wait_for(&engine, |st| st.file_count() == 1, 10);
    while engine.try_event().is_some() {}

    let tmp = dir.path().join("b.jpg.tmp");
    std::fs::write(&tmp, b"bbbb").unwrap();
    std::fs::rename(&tmp, &target).unwrap();

    let want = s(&target);
    let mut seen: Vec<String> = Vec::new();
    let deadline = std::time::Instant::now() + Duration::from_secs(10);
    let mut modified = false;
    while !modified && std::time::Instant::now() < deadline {
        if let Some(Event::Mutated {
            kind, path, size, ..
        }) = engine.try_event()
        {
            modified = matches!(kind, WatchChangeKind::Modified) && path == want && size == 4;
            seen.push(format!("{kind:?} {path} size={size}"));
        } else {
            std::thread::sleep(Duration::from_millis(5));
        }
    }
    // give a late second answer the chance to show up before judging the count
    std::thread::sleep(Duration::from_millis(200));
    while let Some(ev) = engine.try_event() {
        if let Event::Mutated {
            kind, path, size, ..
        } = ev
        {
            seen.push(format!("{kind:?} {path} size={size}"));
        }
    }
    assert!(modified, "no Modified for the replaced file: {seen:?}");
    assert_eq!(
        seen.len(),
        1,
        "one answer, not a removal and an arrival: {seen:?}"
    );
}
