use std::sync::atomic::AtomicBool;
use std::sync::{Arc, mpsc};
use std::time::{Duration, Instant};

use qimgv_engine::{Command, Engine, EngineConfig, Event, NameFilter, SortMode};

fn config(extensions: &[&str]) -> EngineConfig {
    EngineConfig {
        show_hidden: Arc::new(AtomicBool::new(false)),
        filter: NameFilter::from_extensions(extensions.to_vec()),
        initial_sort: SortMode::Name,
    }
}

/// Waits until `pred` holds on the engine state, with a deadline.
fn wait_for(engine: &Engine, pred: impl Fn(&qimgv_engine::DirectoryState) -> bool) {
    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        if pred(&engine.read_state()) {
            return;
        }
        assert!(
            Instant::now() < deadline,
            "timed out waiting on engine state"
        );
        std::thread::sleep(Duration::from_millis(5));
    }
}

fn make_dir_with(ext: &str, count: usize) -> tempfile::TempDir {
    let dir = tempfile::tempdir().unwrap();
    for i in 0..count {
        std::fs::write(dir.path().join(format!("img{i:03}.{ext}")), b"x").unwrap();
    }
    dir
}

#[test]
fn open_dir_lists_filtered_files() {
    let (notify_tx, notify_rx) = mpsc::channel::<()>();
    let engine = Engine::spawn(
        config(&["jpg"]),
        Arc::new(move || {
            let _ = notify_tx.send(());
        }),
    );

    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("a.jpg"), b"x").unwrap();
    std::fs::write(dir.path().join("b.png"), b"x").unwrap(); // filtered out
    std::fs::write(dir.path().join(".hidden.jpg"), b"x").unwrap(); // hidden
    std::fs::create_dir(dir.path().join("subdir")).unwrap();

    engine
        .send(Command::Open {
            target: dir.path().to_owned(),
            sort: None,
            epoch: engine.next_epoch(),
        })
        .unwrap();
    notify_rx
        .recv_timeout(Duration::from_secs(5))
        .expect("no notify");

    let ev = engine.try_event().expect("no event");
    assert!(matches!(ev, Event::DirListed { .. }));
    let st = engine.read_state();
    assert_eq!(st.dir(), Some(dir.path()));
    assert_eq!(st.file_count(), 1);
    assert_eq!(st.dir_count(), 1);
    assert_eq!(st.file_at(0).unwrap().name, "a.jpg");
}

#[test]
fn open_failed_event_on_missing_dir() {
    let (notify_tx, notify_rx) = mpsc::channel::<()>();
    let engine = Engine::spawn(
        config(&["jpg"]),
        Arc::new(move || {
            let _ = notify_tx.send(());
        }),
    );

    let missing = std::env::temp_dir().join("qimgv-engine-test-does-not-exist-42");
    engine
        .send(Command::Open {
            target: missing.clone(),
            sort: None,
            epoch: engine.next_epoch(),
        })
        .unwrap();
    notify_rx
        .recv_timeout(Duration::from_secs(5))
        .expect("no notify");

    match engine.try_event().expect("no event") {
        Event::OpenFailed { dir, .. } => assert_eq!(dir, missing),
        other => panic!("unexpected event: {other:?}"),
    }
}

#[test]
fn rapid_open_dir_keeps_only_latest() {
    // Two OpenDirs fired back-to-back: whichever scan finishes second must
    // win; the stale result must never land in the state.
    let (notify_tx, _notify_rx) = mpsc::channel::<()>();
    let engine = Engine::spawn(
        config(&["jpg"]),
        Arc::new(move || {
            let _ = notify_tx.send(());
        }),
    );

    let dir_a = make_dir_with("jpg", 1);
    let dir_b = make_dir_with("jpg", 3);

    engine
        .send(Command::Open {
            target: dir_a.path().to_owned(),
            sort: None,
            epoch: engine.next_epoch(),
        })
        .unwrap();
    engine
        .send(Command::Open {
            target: dir_b.path().to_owned(),
            sort: None,
            epoch: engine.next_epoch(),
        })
        .unwrap();

    wait_for(&engine, |st| {
        st.dir() == Some(dir_b.path()) && st.file_count() == 3
    });
    // drain whatever events accumulated. The engine's contract is per-session:
    // every DirListed carries its own epoch so the mirror can drop stale
    // sessions, and nothing here can promise that dir_a's scan did not finish
    // before the dir_b command was picked off the command channel — a
    // one-entry directory usually does. What is pinned: the current session's
    // event names dir_b, and a stale one can only name dir_a.
    while let Some(ev) = engine.try_event() {
        if let Event::DirListed { dir, epoch, .. } = ev {
            if epoch == engine.epoch() {
                assert_eq!(dir, dir_b.path());
            } else {
                assert_eq!(
                    dir,
                    dir_a.path(),
                    "a stale session's listing may only be dir_a's"
                );
            }
        }
    }
}

// The comparator's contract, pinned: character classes weighted
// punctuation < digits < letters — a bracket-led name heads a listing, a
// digit-led one follows (the pair that motivated the weights) — with
// numeric runs by value and case-blind letters.
#[test]
fn natural_weights_punctuation_before_digits_and_runs_digits_by_value() {
    let bracket = "[Album] VOL.003 title_a [12P-34.5 MB]_00004.jpg";
    let digit_led = "0gallery1234567890 (2)_00-00-26.367.jpg";
    assert_eq!(
        qimgv_engine::natural(bracket, digit_led),
        std::cmp::Ordering::Less
    );

    // numeric runs by value, the natural-sort core
    assert_eq!(
        qimgv_engine::natural("2.jpg", "10.jpg"),
        std::cmp::Ordering::Less
    );
    // class ordering inside a mixed pair: letters before digits at the same position
    assert_eq!(
        qimgv_engine::natural("1 (24)-0001.png", "1 (24)-a.png"),
        std::cmp::Ordering::Less
    );
    // equal-modulo-case falls back to the byte tiebreak (the old contract):
    // the wrapper has always byte-compared a case-insensitive tie
    assert_eq!(
        qimgv_engine::natural("IMG.png", "img.png"),
        std::cmp::Ordering::Less
    );
}

// The model sorts by cached keys (sort_key), never by calling natural() per
// comparison — so the two orderings must decide identically for every pair,
// or the cached sort quietly rewrites the contract the tests above pin. The
// corpus mixes the classes, digit runs, zero padding and CJK the live
// directories actually carry; the fuzz adds deterministic-random pairs on
// top.
#[test]
fn sort_keys_decide_identically_to_natural() {
    let corpus = [
        "a",
        "a1",
        "a01",
        "a001b",
        "A2",
        "b10",
        "b9",
        "01",
        "1",
        "0",
        "00",
        "IMG.png",
        "img.png",
        "[Album] VOL.003",
        "0gallery (2)",
        "（3447）Sample",
        "【示例】101-200期",
        "测试集_101期_01.jpeg",
        "测试集_395期_68.jpeg",
        "",
        "x",
        "X",
    ];
    for a in corpus {
        for b in corpus {
            assert_eq!(
                qimgv_engine::natural(a, b),
                qimgv_engine::sort_key(a).cmp(&qimgv_engine::sort_key(b)),
                "key order diverged from natural: {a:?} vs {b:?}"
            );
        }
    }

    let mut seed = 0x2545_F491_4F6C_DD1Du64;
    let mut next = || {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        seed
    };
    let alphabet = ['a', 'B', '0', '9', '（', '【', '测', '1', '.', '-'];
    for _ in 0..3000 {
        let name_a: String = (0..1 + next() % 12)
            .map(|_| alphabet[(next() % alphabet.len() as u64) as usize])
            .collect();
        let name_b: String = (0..1 + next() % 12)
            .map(|_| alphabet[(next() % alphabet.len() as u64) as usize])
            .collect();
        assert_eq!(
            qimgv_engine::natural(&name_a, &name_b),
            qimgv_engine::sort_key(&name_a).cmp(&qimgv_engine::sort_key(&name_b)),
            "key order diverged from natural: {name_a:?} vs {name_b:?}"
        );
    }
}

#[test]
fn mutated_event_carries_the_engine_position() {
    // The event's mutation position must agree with the published listing.
    // State polling drives the waits; the event can arrive after the state.
    let (notify_tx, _notify_rx) = mpsc::channel::<()>();
    let engine = Engine::spawn(
        config(&["jpg"]),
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
    wait_for(&engine, |st| st.file_count() == 1);

    std::fs::write(dir.path().join("b.jpg"), b"xx").unwrap();
    wait_for(&engine, |st| st.file_count() == 2);

    // drain the queued events down to the Added mutation: the create may also
    // echo a modify for the same write, and the DirListed from the open is
    // still queued ahead of both
    let deadline = std::time::Instant::now() + Duration::from_secs(5);
    loop {
        match engine.try_event() {
            Some(Event::Mutated {
                kind: qimgv_engine::WatchChangeKind::Added,
                index,
                is_dir,
                ..
            }) => {
                assert_eq!(index, 1, "b.jpg sits after a.jpg in natural order");
                assert!(!is_dir);
                break;
            }
            Some(_) => continue,
            None => {
                assert!(
                    std::time::Instant::now() < deadline,
                    "no Added mutation event within 5s"
                );
                std::thread::sleep(Duration::from_millis(5));
            }
        }
    }
    let st = engine.read_state();
    assert_eq!(st.file_at(1).unwrap().name, "b.jpg");
}

/// Opens `dir` naming `named` and returns the listed file names once the
/// listing has landed (a.jpg is the always-present landing marker).
fn listed_with_named(engine: &Engine, dir: &std::path::Path, named: &str) -> Vec<String> {
    let epoch = engine.next_epoch();
    engine
        .send(Command::Open {
            target: dir.join(named),
            sort: None,
            epoch,
        })
        .unwrap();
    // this open's own listing: reopening the same folder leaves the previous
    // session's rows (a.jpg included) in place until the new scan commits
    wait_for(engine, |st| st.session() == epoch && st.dir() == Some(dir));
    let st = engine.read_state();
    (0..st.file_count())
        .map(|i| st.file_at(i).unwrap().name.clone())
        .collect()
}

const JPEG_HEAD: &[u8] = b"\xff\xd8\xff\xe0\x00\x10JFIF\x00";

#[test]
fn the_named_file_is_listed_past_the_whitelist_only_when_its_head_is_an_image() {
    // The whitelist answers for every file; the file the user named gets a
    // second question, asked of its content: a renamed JPEG opens, a text
    // file does not, whatever either is called.
    let engine = Engine::spawn(config(&["jpg"]), Arc::new(|| {}));
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("a.jpg"), b"x").unwrap();
    std::fs::write(dir.path().join("photo.dat"), JPEG_HEAD).unwrap();
    std::fs::write(dir.path().join("notes.txt"), b"just some text").unwrap();
    std::fs::write(dir.path().join("empty.dat"), b"").unwrap();
    std::fs::write(dir.path().join(".hidden.dat"), JPEG_HEAD).unwrap();

    let names = listed_with_named(&engine, dir.path(), "photo.dat");
    assert!(names.contains(&"photo.dat".to_owned()), "{names:?}");

    let names = listed_with_named(&engine, dir.path(), "notes.txt");
    assert!(!names.contains(&"notes.txt".to_owned()), "{names:?}");
    // the previous open's named file is not carried over
    assert!(!names.contains(&"photo.dat".to_owned()), "{names:?}");

    let names = listed_with_named(&engine, dir.path(), "empty.dat");
    assert!(!names.contains(&"empty.dat".to_owned()), "{names:?}");

    // named past the hidden rule too, on the same content condition
    let names = listed_with_named(&engine, dir.path(), ".hidden.dat");
    assert!(names.contains(&".hidden.dat".to_owned()), "{names:?}");
}

#[test]
fn a_named_file_on_the_whitelist_is_listed_without_a_content_check() {
    // The whitelist still answers first: a named a.jpg holding no JPEG head is
    // listed as it always was, and its decode reports the damage.
    let engine = Engine::spawn(config(&["jpg"]), Arc::new(|| {}));
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("a.jpg"), b"not a jpeg").unwrap();
    let names = listed_with_named(&engine, dir.path(), "a.jpg");
    assert_eq!(names, vec!["a.jpg".to_owned()]);
}

#[cfg(target_os = "linux")]
#[test]
fn navigation_defers_only_ordinary_files_and_preserves_membership() {
    use std::os::unix::fs::symlink;
    let dir = tempfile::tempdir().unwrap();
    let root = dir.path();
    std::fs::write(root.join(".cover.dat"), JPEG_HEAD).unwrap();
    std::fs::write(root.join(".hidden.jpg"), b"hidden").unwrap();
    std::fs::write(root.join("other.dat"), JPEG_HEAD).unwrap();
    std::fs::write(root.join("empty.jpg"), []).unwrap();
    std::fs::create_dir(root.join("sub")).unwrap();
    symlink("sub", root.join("alias")).unwrap();
    symlink("absent", root.join("broken.jpg")).unwrap();
    symlink("other.dat", root.join("link.jpg")).unwrap();
    let engine = Engine::spawn_for_navigation(config(&["jpg"]), Arc::new(|| {}));
    let names = listed_with_named(&engine, root, ".cover.dat");
    assert_eq!(names, [".cover.dat", "empty.jpg", "link.jpg"]);
    let st = engine.read_state();
    assert_eq!(st.dir_count(), 2);
    assert_eq!(st.file_at(0).unwrap().size, JPEG_HEAD.len() as u64);
    assert!(st.file_at(1).unwrap().metadata().is_none());
    assert_eq!(st.file_at(2).unwrap().size, JPEG_HEAD.len() as u64);
}

#[test]
fn navigation_resorts_with_real_attributes_and_the_latest_requested_order() {
    let dir = tempfile::tempdir().unwrap();
    for (name, size, age) in [("a.jpg", 3, 1), ("b.jpg", 0, 3), ("c.jpg", 1, 2)] {
        let file = std::fs::File::create(dir.path().join(name)).unwrap();
        file.set_len(size).unwrap();
        file.set_modified(std::time::UNIX_EPOCH + Duration::from_secs(age * 86400))
            .unwrap();
    }
    let engine = Engine::spawn_for_navigation(config(&["jpg"]), Arc::new(|| {}));
    for initial in [
        SortMode::NameDesc,
        SortMode::Name,
        SortMode::Time,
        SortMode::SizeDesc,
    ] {
        let epoch = engine.next_epoch();
        engine
            .send(Command::Open {
                target: dir.path().into(),
                sort: Some(initial),
                epoch,
            })
            .unwrap();
        wait_for(&engine, |st| st.session() == epoch && st.siblings_known());
        {
            let st = engine.read_state();
            assert_eq!(st.sort(), initial);
            let deferred =
                cfg!(not(windows)) && matches!(initial, SortMode::Name | SortMode::NameDesc);
            assert_eq!(st.file_count(), 3);
            for index in 0..3 {
                assert_eq!(st.file_at(index).unwrap().metadata().is_none(), deferred);
            }
        }
        for (mode, first) in [
            (SortMode::Size, "b.jpg"),
            (SortMode::TimeDesc, "b.jpg"),
            (SortMode::SizeDesc, "a.jpg"),
            (SortMode::Time, "a.jpg"),
        ] {
            engine.send(Command::SetSort(mode)).unwrap();
            wait_for(&engine, |st| st.sort() == mode);
            let st = engine.read_state();
            assert_eq!(st.session(), epoch);
            assert_eq!(st.file_at(0).unwrap().name, first);
            assert_eq!(st.file_at(1).unwrap().name, "c.jpg");
            assert_eq!(st.file_at(1).unwrap().size, 1);
            assert_eq!(
                st.file_at(1).unwrap().mtime,
                std::time::UNIX_EPOCH + Duration::from_secs(172800)
            );
        }
    }
    let epoch = engine.next_epoch();
    engine
        .send(Command::Open {
            target: dir.path().into(),
            sort: Some(SortMode::Name),
            epoch,
        })
        .unwrap();
    engine.send(Command::SetSort(SortMode::Size)).unwrap();
    engine.send(Command::Rescan(dir.path().into())).unwrap();
    engine.send(Command::SetSort(SortMode::NameDesc)).unwrap();
    engine.send(Command::SetSort(SortMode::TimeDesc)).unwrap();
    wait_for(&engine, |st| {
        st.session() == epoch && st.siblings_known() && st.sort() == SortMode::TimeDesc
    });
    assert_eq!(engine.read_state().file_at(0).unwrap().name, "b.jpg");
}
