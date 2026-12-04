use std::time::{Duration, SystemTime};

use qimgv_engine::{DirectoryState, EntryData, SortMode};

fn entry(name: &str, size: u64, age_secs: u64) -> EntryData {
    EntryData {
        name: name.to_owned(),
        path: format!("/tmp/{name}"),
        is_dir: false,
        size,
        mtime: SystemTime::now() - Duration::from_secs(age_secs),
    }
}

#[test]
fn overwrite_rename_publishes_one_revision() {
    let mut state = DirectoryState::new(SortMode::Name);
    state.replace_all(
        "/tmp".into(),
        vec![entry("a.jpg", 1, 0), entry("b.jpg", 2, 0)],
        vec![],
    );
    let revision = state.revision();
    assert_eq!(
        state.rename_entry("/tmp/a.jpg", "/tmp/b.jpg", "b.jpg", 1, SystemTime::now()),
        Some(0)
    );
    assert_eq!(state.revision(), revision + 1);
    assert_eq!(state.file_count(), 1);
    assert_eq!(state.file_at(0).unwrap().name, "b.jpg");
    assert_eq!(state.file_at(0).unwrap().size, 1);
}
