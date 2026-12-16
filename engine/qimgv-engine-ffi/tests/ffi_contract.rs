//! Contract tests for the C ABI surface, run from the Rust side.
//!
//! Ownership rule (agreed): business semantics live in the qimgv-engine
//! tests; THIS file owns the C-ABI semantics — status codes, buffer
//! truncation, null rejection, event marshalling. The C++ consumption side
//! (symbols, struct layout, linkage) is verified by
//! qimgv/tests/test_engine_contract.cpp. One behavior, one owner.

// This file IS a C caller of the ABI: every `unsafe` in it is a call across
// that boundary whose preconditions are the contract under test (valid handle,
// NUL-terminated buffer, live user pointer). Restating them per call site would
// be 35 copies of the same sentence; the library's own `unsafe` carries its
// SAFETY comments.
#![allow(clippy::undocumented_unsafe_blocks)]

use std::ffi::{CStr, CString, c_char, c_int, c_void};
use std::sync::Mutex;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

use qimgv_engine_ffi::*;

type LogRecord = (u8, Vec<u8>, Vec<u8>);
static LOG_RECORDS: Mutex<Vec<LogRecord>> = Mutex::new(Vec::new());

extern "C" fn collect_log(
    level: u8,
    target: *const u8,
    target_len: usize,
    message: *const u8,
    message_len: usize,
) {
    let target = unsafe { std::slice::from_raw_parts(target, target_len) }.to_vec();
    let message = unsafe { std::slice::from_raw_parts(message, message_len) }.to_vec();
    LOG_RECORDS.lock().unwrap().push((level, target, message));
}

#[derive(Default)]
struct FileResult {
    code: c_int,
    native_error: c_int,
    detail: Vec<u8>,
    path: Vec<u8>,
    source_removed: c_int,
}

extern "C" fn collect_png_text(
    user: *mut c_void,
    key: *const u8,
    key_len: usize,
    value: *const u8,
    value_len: usize,
) {
    let values = unsafe { &mut *(user as *mut Vec<(Vec<u8>, Vec<u8>)>) };
    let key = unsafe { std::slice::from_raw_parts(key, key_len) };
    let value = unsafe { std::slice::from_raw_parts(value, value_len) };
    values.push((key.to_vec(), value.to_vec()));
}

extern "C" fn collect_file_result(
    user: *mut c_void,
    code: c_int,
    native_error: c_int,
    detail: *const u8,
    detail_len: usize,
    path: *const u8,
    path_len: usize,
    source_removed: c_int,
) {
    let result = unsafe { &mut *(user as *mut FileResult) };
    result.code = code;
    result.native_error = native_error;
    result.detail = unsafe { std::slice::from_raw_parts(detail, detail_len) }.to_vec();
    result.path = unsafe { std::slice::from_raw_parts(path, path_len) }.to_vec();
    result.source_removed = source_removed;
}

extern "C" fn set_flag(user: *mut c_void) {
    let flag = unsafe { &*(user as *const AtomicBool) };
    flag.store(true, Ordering::SeqCst);
}

fn wait_flag(flag: &AtomicBool, timeout: Duration) -> bool {
    let deadline = Instant::now() + timeout;
    while !flag.load(Ordering::SeqCst) {
        if Instant::now() >= deadline {
            return false;
        }
        std::thread::sleep(Duration::from_millis(5));
    }
    true
}

/// Drains events until one arrives or the deadline passes.
/// Returns (kind, code, dir) of the first event, if any.
fn take_event(engine: *mut QimgvEngine, timeout: Duration) -> Option<(c_int, c_int, String)> {
    let deadline = Instant::now() + timeout;
    loop {
        let mut ev = QimgvEvent {
            kind: QIMGV_EVENT_NONE,
            code: QIMGV_OK,
            epoch: 0,
            seq: 0,
            revision: 0,
        };
        let mut buf = [0 as c_char; 512];
        let mut old = [0 as c_char; 512];
        let mut m = QimgvMutation {
            kind: 0,
            is_dir: 0,
            size: 0,
            mtime_ms: 0,
            index: 0,
        };
        let r = unsafe {
            qimgv_engine_take_event(
                engine,
                &mut ev,
                buf.as_mut_ptr(),
                buf.len(),
                old.as_mut_ptr(),
                old.len(),
                &mut m,
            )
        };
        // 1 is the only value that wrote anything into `ev`: the error codes are
        // positive enum values, so treating any r > 0 as an event would hand
        // back the PREVIOUS event's subject and call it this one.
        if r == 1 {
            let dir = unsafe { CStr::from_ptr(buf.as_ptr()) }
                .to_string_lossy()
                .into_owned();
            return Some((ev.kind, ev.code, dir));
        }
        assert_eq!(r, 0, "take_event refused with code {r}: {}", unsafe {
            CStr::from_ptr(qimgv_last_error()).to_string_lossy()
        });
        if Instant::now() >= deadline {
            return None;
        }
        std::thread::sleep(Duration::from_millis(5));
    }
}

fn new_engine(extensions: Option<&str>, notify: bool, flag: &AtomicBool) -> *mut QimgvEngine {
    let exts = extensions.map(CString::new).map(Result::unwrap);
    unsafe {
        qimgv_engine_new(
            if notify { Some(set_flag) } else { None },
            flag as *const AtomicBool as *mut c_void,
            exts.as_ref().map_or(std::ptr::null(), |c| c.as_ptr()),
        )
    }
}

#[test]
fn argument_validation_and_last_error() {
    let flag = AtomicBool::new(false);
    let engine = new_engine(None, false, &flag);
    assert!(!engine.is_null());
    unsafe {
        assert_eq!(
            qimgv_engine_open(engine, std::ptr::null(), 0, std::ptr::null_mut()),
            QIMGV_ERR_INVALID
        );
        assert_eq!(qimgv_engine_set_sort(engine, 99), QIMGV_ERR_BAD_SORT);

        // no directory opened yet → any index is out of range
        let mut meta = QimgvEntryMeta {
            size: 0,
            mtime_ms: 0,
            is_dir: 0,
            has_metadata: 0,
        };
        let mut name = [0 as c_char; 64];
        let mut path = [0 as c_char; 512];
        assert_eq!(
            qimgv_engine_file_entry_at(
                engine,
                0,
                &mut meta,
                name.as_mut_ptr(),
                name.len(),
                path.as_mut_ptr(),
                path.len()
            ),
            QIMGV_ERR_EMPTY
        );

        // an error must leave a readable diagnostic
        assert!(!qimgv_last_error().is_null());
        qimgv_engine_free(engine);
    }
}

#[test]
fn log_sink_registration_rejects_null_and_is_process_global() {
    if std::env::var_os("QIMGV_FFI_LOG_CHILD").is_none() {
        let output = std::process::Command::new(std::env::current_exe().unwrap())
            .args([
                "--exact",
                "log_sink_registration_rejects_null_and_is_process_global",
                "--nocapture",
            ])
            .env("QIMGV_FFI_LOG_CHILD", "1")
            .env("QIMGV_RUST_LOG", "warn,qimgv_engine::scan=debug")
            .env("RUST_BACKTRACE", "0")
            .output()
            .unwrap();
        assert!(output.status.success(), "{output:?}");
        return;
    }
    assert_eq!(qimgv_engine_install_log_sink(None), 0);
    assert_eq!(qimgv_engine_install_log_sink(Some(collect_log)), 1);
    assert_eq!(qimgv_engine_install_log_sink(Some(collect_log)), 0);
    let dir = tempfile::tempdir().unwrap();
    let path = CString::new(dir.path().to_str().unwrap()).unwrap();
    let engine = new_engine(None, false, &AtomicBool::new(false));
    assert!(!engine.is_null());
    assert_eq!(
        unsafe { qimgv_engine_open(engine, path.as_ptr(), 0, std::ptr::null_mut()) },
        QIMGV_OK
    );
    let event = take_event(engine, Duration::from_secs(5)).unwrap();
    unsafe { qimgv_engine_free(engine) };
    assert_eq!(event.0, QIMGV_EVENT_DIR_LISTED);
    let _ = std::panic::catch_unwind(|| panic!("borrowed UTF-8\0目录"));
    let records = LOG_RECORDS.lock().unwrap().clone();
    assert!(records.iter().any(|(level, target, message)| {
        *level == 4 && target == b"qimgv_engine::scan" && message.starts_with(b"scan installed")
    }));
    let panics: Vec<_> = records
        .iter()
        .filter(|(_, target, _)| target == b"qimgv_engine::panic")
        .collect();
    assert_eq!(panics.len(), 1);
    assert_eq!(panics[0].0, 1);
    assert!(panics[0].2.ends_with("borrowed UTF-8\0目录".as_bytes()));
}

#[test]
fn bad_utf8_path_rejected() {
    let flag = AtomicBool::new(false);
    let engine = new_engine(None, false, &flag);
    assert!(!engine.is_null());
    // "\xff\xfe" is not valid UTF-8; trailing NUL terminates the C string
    let bad = b"\xff\xfe\x00";
    unsafe {
        assert_eq!(
            qimgv_engine_open(
                engine,
                bad.as_ptr() as *const c_char,
                0,
                std::ptr::null_mut()
            ),
            QIMGV_ERR_BAD_UTF8
        );
        qimgv_engine_free(engine);
    }
}

#[test]
fn png_text_ffi_reports_borrowed_metadata_and_rejects_nulls() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("meta.png");
    let body = b"Software\0ImPulse";
    let mut png = b"\x89PNG\r\n\x1a\n".to_vec();
    png.extend_from_slice(&(body.len() as u32).to_be_bytes());
    png.extend_from_slice(b"tEXt");
    png.extend_from_slice(body);
    png.extend_from_slice(&[0; 4]);
    png.extend_from_slice(&0_u32.to_be_bytes());
    png.extend_from_slice(b"IEND");
    png.extend_from_slice(&[0; 4]);
    std::fs::write(&path, png).unwrap();
    let path_c = CString::new(path.to_str().unwrap()).unwrap();
    let mut values: Vec<(Vec<u8>, Vec<u8>)> = Vec::new();
    unsafe {
        assert_eq!(
            qimgv_png_text_keys(
                path_c.as_ptr(),
                Some(collect_png_text),
                &mut values as *mut _ as *mut c_void
            ),
            QIMGV_OK
        );
        assert_eq!(
            qimgv_png_text_keys(
                std::ptr::null(),
                Some(collect_png_text),
                std::ptr::null_mut()
            ),
            QIMGV_ERR_INVALID
        );
        assert_eq!(
            qimgv_png_text_keys(path_c.as_ptr(), None, std::ptr::null_mut()),
            QIMGV_ERR_INVALID
        );
    }
    assert_eq!(values, vec![(b"Software".to_vec(), b"ImPulse".to_vec())]);
}

#[test]
fn sharpen_ffi_validates_the_span_and_preserves_alpha_and_input_on_error() {
    let (width, height) = (24_u32, 20_u32);
    let mut pixels = Vec::with_capacity(width as usize * height as usize * 4);
    for y in 0..height {
        for x in 0..width {
            let color: u8 = if x < width / 2 { 24 } else { 208 };
            pixels.extend_from_slice(&[color, color.saturating_sub(y as u8), color / 2, 255]);
        }
    }
    let len = pixels.len();
    let original = pixels.clone();

    unsafe {
        assert_eq!(
            qimgv_engine_sharpen(pixels.as_mut_ptr(), len, width, height),
            QIMGV_OK
        );
    }
    assert_ne!(pixels, original);
    let (colors, _) = pixels.as_chunks::<4>();
    assert!(colors.iter().all(|pixel| pixel[3] == 255));

    let sharpened = pixels.clone();
    unsafe {
        assert_eq!(
            qimgv_engine_sharpen(pixels.as_mut_ptr(), len - 1, width, height),
            QIMGV_ERR_INVALID
        );
        assert_eq!(
            qimgv_engine_sharpen(std::ptr::null_mut(), len, width, height),
            QIMGV_ERR_INVALID
        );
        assert_eq!(
            qimgv_engine_sharpen(pixels.as_mut_ptr(), len, u32::MAX, 1),
            QIMGV_ERR_INVALID
        );
    }
    assert_eq!(pixels, sharpened);
}

#[test]
fn file_transfer_ffi_copies_and_reports_the_stable_result_fields() {
    let dir = tempfile::tempdir().unwrap();
    let source = dir.path().join("source.bin");
    let destination = dir.path().join("destination.bin");
    std::fs::write(&source, b"payload").unwrap();
    let source_c = CString::new(source.to_str().unwrap()).unwrap();
    let destination_c = CString::new(destination.to_str().unwrap()).unwrap();
    let mut result = FileResult::default();
    unsafe {
        assert_eq!(
            qimgv_file_transfer(
                source_c.as_ptr(),
                destination_c.as_ptr(),
                qimgv_engine::file_ops::TransferOperation::Copy as c_int,
                0,
                Some(collect_file_result),
                &mut result as *mut _ as *mut c_void,
            ),
            QIMGV_OK
        );
    }
    assert_eq!(result.code, 0);
    assert_eq!(result.native_error, 0);
    assert!(result.detail.is_empty());
    assert!(result.path.is_empty());
    assert_eq!(result.source_removed, 0);
    assert_eq!(std::fs::read(destination).unwrap(), b"payload");

    let mut collision = FileResult::default();
    unsafe {
        assert_eq!(
            qimgv_file_transfer(
                source_c.as_ptr(),
                destination_c.as_ptr(),
                qimgv_engine::file_ops::TransferOperation::Copy as c_int,
                0,
                Some(collect_file_result),
                &mut collision as *mut _ as *mut c_void,
            ),
            QIMGV_OK
        );
    }
    assert_eq!(
        collision.code,
        qimgv_engine::file_ops::DESTINATION_FILE_EXISTS
    );
    assert_eq!(collision.native_error, 0);
}

#[test]
fn file_transfer_ffi_rejects_unknown_operation_codes() {
    let source = CString::new("source").unwrap();
    let destination = CString::new("destination").unwrap();
    let mut result = FileResult {
        code: -1,
        ..FileResult::default()
    };
    // Removed historical selectors must not revive implicit QFile behavior.
    for operation in [3, 4, 99] {
        let status = unsafe {
            qimgv_file_transfer(
                source.as_ptr(),
                destination.as_ptr(),
                operation,
                0,
                Some(collect_file_result),
                &mut result as *mut _ as *mut c_void,
            )
        };
        assert_eq!(status, QIMGV_ERR_INVALID);
        assert_eq!(
            result.code, -1,
            "invalid calls must not invoke the result callback"
        );
    }
}

#[cfg(windows)]
#[test]
fn windows_transfer_ffi_preserves_sharing_errors_recovery_and_case_only_rename() {
    use std::os::windows::fs::OpenOptionsExt;

    let dir = tempfile::tempdir().unwrap();
    let source = dir.path().join("Mixed-Source.bin");
    let destination = dir.path().join("destination.bin");
    std::fs::write(&source, b"new bytes").unwrap();
    std::fs::write(&destination, b"old bytes").unwrap();
    let source_c = CString::new(source.to_str().unwrap()).unwrap();
    let destination_c = CString::new(destination.to_str().unwrap()).unwrap();
    // Refuse read sharing so the copy fails after displacing the destination.
    let holder = std::fs::OpenOptions::new()
        .read(true)
        .share_mode(0)
        .open(&source)
        .unwrap();
    let mut result = FileResult::default();
    let status = unsafe {
        qimgv_file_transfer(
            source_c.as_ptr(),
            destination_c.as_ptr(),
            qimgv_engine::file_ops::TransferOperation::Copy as c_int,
            1,
            Some(collect_file_result),
            &mut result as *mut _ as *mut c_void,
        )
    };
    assert_eq!(status, QIMGV_OK);
    assert_eq!(result.code, qimgv_engine::file_ops::OTHER_ERROR);
    assert_eq!(result.native_error, 32); // ERROR_SHARING_VIOLATION
    assert!(!result.detail.is_empty());
    assert_eq!(result.source_removed, 0);
    assert_eq!(std::fs::read(&destination).unwrap(), b"old bytes");
    assert_eq!(std::fs::read_dir(dir.path()).unwrap().count(), 2);
    drop(holder);

    let renamed = dir.path().join("mixed-source.bin");
    let renamed_c = CString::new(renamed.to_str().unwrap()).unwrap();
    let status = unsafe {
        qimgv_file_transfer(
            source_c.as_ptr(),
            renamed_c.as_ptr(),
            qimgv_engine::file_ops::TransferOperation::Rename as c_int,
            0,
            Some(collect_file_result),
            &mut result as *mut _ as *mut c_void,
        )
    };
    assert_eq!(status, QIMGV_OK);
    assert_eq!(result.code, qimgv_engine::file_ops::SUCCESS);
    assert_eq!(result.native_error, 0);
    assert!(result.detail.is_empty());
    assert_eq!(result.source_removed, 1);
    assert!(
        std::fs::read_dir(dir.path())
            .unwrap()
            .any(|entry| { entry.unwrap().file_name() == "mixed-source.bin" })
    );
}

#[cfg(unix)]
#[test]
fn file_copy_ffi_preserves_a_source_symlink() {
    let dir = tempfile::tempdir().unwrap();
    let target = dir.path().join("target");
    let source = dir.path().join("source-link");
    let destination = dir.path().join("destination");
    std::fs::write(&target, b"target bytes").unwrap();
    std::os::unix::fs::symlink("target", &source).unwrap();
    let source_c = CString::new(source.to_str().unwrap()).unwrap();
    let destination_c = CString::new(destination.to_str().unwrap()).unwrap();
    let mut result = FileResult::default();

    unsafe {
        assert_eq!(
            qimgv_file_transfer(
                source_c.as_ptr(),
                destination_c.as_ptr(),
                qimgv_engine::file_ops::TransferOperation::Copy as c_int,
                0,
                Some(collect_file_result),
                &mut result as *mut _ as *mut c_void,
            ),
            QIMGV_OK
        );
    }
    assert_eq!(result.code, 0);
    assert!(
        std::fs::symlink_metadata(&source)
            .unwrap()
            .file_type()
            .is_symlink()
    );
    assert!(
        std::fs::symlink_metadata(&destination)
            .unwrap()
            .file_type()
            .is_symlink()
    );
    assert_eq!(std::fs::read(destination).unwrap(), b"target bytes");
}

#[test]
fn open_dir_event_queries_and_truncation() {
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("a.jpg"), b"x").unwrap();
    std::fs::write(dir.path().join("b.jpg"), b"x").unwrap();

    let flag = AtomicBool::new(false);
    let engine = new_engine(Some("jpg\npng"), true, &flag);
    assert!(!engine.is_null());

    let path_c = CString::new(dir.path().to_str().unwrap()).unwrap();
    assert_eq!(
        unsafe { qimgv_engine_open(engine, path_c.as_ptr(), 0, std::ptr::null_mut(),) },
        QIMGV_OK
    );

    assert!(wait_flag(&flag, Duration::from_secs(5)), "notify not fired");
    let (kind, code, ev_dir) =
        take_event(engine, Duration::from_secs(5)).expect("no DirListed event");
    assert_eq!(kind, QIMGV_EVENT_DIR_LISTED);
    assert_eq!(code, QIMGV_OK);
    assert!(
        ev_dir.starts_with(dir.path().to_str().unwrap()),
        "event dir: {ev_dir}"
    );

    unsafe {
        assert_eq!(qimgv_engine_file_count(engine), 2);
        assert_eq!(qimgv_engine_dir_count(engine), 0);

        let mut meta = QimgvEntryMeta {
            size: 0,
            mtime_ms: 0,
            is_dir: 0,
            has_metadata: 0,
        };
        let mut name = [0 as c_char; 64];
        let mut path = [0 as c_char; 512];
        assert_eq!(
            qimgv_engine_file_entry_at(
                engine,
                0,
                &mut meta,
                name.as_mut_ptr(),
                name.len(),
                path.as_mut_ptr(),
                path.len()
            ),
            QIMGV_OK
        );
        assert_eq!(CStr::from_ptr(name.as_ptr()).to_str().unwrap(), "a.jpg");

        // name buffer too small for "a.jpg\0" (6 bytes needed, 2 given)
        assert_eq!(
            qimgv_engine_file_entry_at(
                engine,
                0,
                &mut meta,
                name.as_mut_ptr(),
                2,
                path.as_mut_ptr(),
                path.len()
            ),
            QIMGV_ERR_TRUNCATED
        );

        // an open answers with two events: the listing, then the folder's
        // neighbours, read after it (SIBLINGS_LISTED); after those, nothing
        let (kind, code, sib_dir) =
            take_event(engine, Duration::from_secs(5)).expect("no SiblingsListed event");
        assert_eq!(kind, QIMGV_EVENT_SIBLINGS_LISTED);
        assert_eq!(code, QIMGV_OK);
        assert_eq!(
            sib_dir, ev_dir,
            "the neighbours belong to the folder listed"
        );
        let mut ev = QimgvEvent {
            kind: QIMGV_EVENT_NONE,
            code: QIMGV_OK,
            epoch: 0,
            seq: 0,
            revision: 0,
        };
        let mut buf = [0 as c_char; 64];
        let mut m = QimgvMutation {
            kind: 0,
            is_dir: 0,
            size: 0,
            mtime_ms: 0,
            index: 0,
        };
        assert_eq!(
            qimgv_engine_take_event(
                engine,
                &mut ev,
                buf.as_mut_ptr(),
                buf.len(),
                std::ptr::null_mut(),
                0,
                &mut m
            ),
            0
        );

        qimgv_engine_free(engine);
    }
}

#[test]
fn probe_via_ffi() {
    // minimal CRC-free PNG (parsers don't validate chunk CRCs)
    fn png_chunk(tag: &[u8], data: &[u8]) -> Vec<u8> {
        let mut out = (data.len() as u32).to_be_bytes().to_vec();
        out.extend_from_slice(tag);
        out.extend_from_slice(data);
        out
    }
    let mut png = b"\x89PNG\r\n\x1a\n".to_vec();
    let mut ihdr = 64u32.to_be_bytes().to_vec();
    ihdr.extend_from_slice(&32u32.to_be_bytes());
    ihdr.extend_from_slice(&[8, 2, 0, 0, 0]);
    png.extend_from_slice(&png_chunk(b"IHDR", &ihdr));
    png.extend_from_slice(&png_chunk(b"IDAT", &[0]));
    png.extend_from_slice(&png_chunk(b"IEND", &[]));

    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("t.png");
    std::fs::write(&path, &png).unwrap();
    let path_c = CString::new(path.to_str().unwrap()).unwrap();

    let mut out = QimgvProbeResult {
        format: 0,
        animated: 0,
        orientation: 0,
        width: 0,
        height: 0,
    };
    unsafe {
        assert_eq!(qimgv_engine_probe(path_c.as_ptr(), &mut out), QIMGV_OK);
        assert_eq!(out.format, QIMGV_FMT_PNG);
        assert_eq!((out.width, out.height), (64, 32));
        assert_eq!(out.animated, 0);
        assert!(out.orientation >= 1 && out.orientation <= 8);

        let path_result = (
            out.format,
            out.animated,
            out.orientation,
            out.width,
            out.height,
        );
        assert_eq!(
            qimgv_engine_probe_bytes(png.as_ptr(), png.len(), &mut out),
            QIMGV_OK
        );
        assert_eq!(
            (
                out.format,
                out.animated,
                out.orientation,
                out.width,
                out.height
            ),
            path_result,
            "path and captured-byte probes must share the same parser"
        );
        assert_eq!(
            qimgv_engine_probe_bytes(png.as_ptr(), png.len(), std::ptr::null_mut()),
            QIMGV_ERR_INVALID
        );
        assert_eq!(
            qimgv_engine_probe_bytes(std::ptr::null(), 1, &mut out),
            QIMGV_ERR_INVALID
        );
        assert_eq!(
            qimgv_engine_probe_bytes(std::ptr::null(), 0, &mut out),
            QIMGV_OK
        );
        assert_eq!(out.format, QIMGV_FMT_UNKNOWN);
        assert_eq!((out.width, out.height), (0, 0));

        assert_eq!(
            qimgv_engine_probe(path_c.as_ptr(), std::ptr::null_mut()),
            QIMGV_ERR_INVALID
        );
        assert_eq!(
            qimgv_engine_probe(c"\xff\xfe".as_ptr(), &mut out),
            QIMGV_ERR_BAD_UTF8
        );
        assert_eq!(
            qimgv_engine_probe(c"/nonexistent/qimgv-probe".as_ptr(), &mut out),
            QIMGV_ERR_IO
        );
    }
}

#[test]
fn extension_filter_via_ffi() {
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("keep.jpg"), b"x").unwrap();
    std::fs::write(dir.path().join("drop.txt"), b"x").unwrap();
    std::fs::write(dir.path().join("UPPER.JPG"), b"x").unwrap(); // case-insensitive

    let flag = AtomicBool::new(false);
    let engine = new_engine(Some("jpg"), true, &flag);
    assert!(!engine.is_null());

    let path_c = CString::new(dir.path().to_str().unwrap()).unwrap();
    assert_eq!(
        unsafe { qimgv_engine_open(engine, path_c.as_ptr(), 0, std::ptr::null_mut(),) },
        QIMGV_OK
    );
    take_event(engine, Duration::from_secs(5)).expect("no DirListed event");

    unsafe {
        assert_eq!(
            qimgv_engine_file_count(engine),
            2,
            "txt filtered out, JPG matched case-insensitively"
        );
        qimgv_engine_free(engine);
    }
}

#[test]
fn null_extension_list_accepts_everything_via_ffi() {
    // the NULL arm of qimgv_engine_new, documented as "accept everything". The
    // bridge passes NULL whenever Settings has no formats configured, and an
    // empty whitelist used to be read as "accept nothing" — every folder empty.
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("a.jpg"), b"x").unwrap();
    std::fs::write(dir.path().join("b.xyz"), b"x").unwrap();

    let flag = AtomicBool::new(false);
    let engine = new_engine(None, false, &flag);
    assert!(!engine.is_null());
    let path_c = CString::new(dir.path().to_str().unwrap()).unwrap();
    assert_eq!(
        unsafe { qimgv_engine_open(engine, path_c.as_ptr(), 0, std::ptr::null_mut(),) },
        QIMGV_OK
    );
    take_event(engine, Duration::from_secs(5)).expect("no DirListed event");

    unsafe {
        assert_eq!(
            qimgv_engine_file_count(engine),
            2,
            "NULL whitelist must not hide files"
        );
        qimgv_engine_free(engine);
    }
}

// --- sort codes --------------------------------------------------------------

fn file_names(engine: *mut QimgvEngine, count: usize) -> Vec<String> {
    (0..count)
        .map(|i| {
            let mut meta = QimgvEntryMeta {
                size: 0,
                mtime_ms: 0,
                is_dir: 0,
                has_metadata: 0,
            };
            let mut name = [0 as c_char; 256];
            let mut path = [0 as c_char; 1024];
            let r = unsafe {
                qimgv_engine_file_entry_at(
                    engine,
                    i as c_int,
                    &mut meta,
                    name.as_mut_ptr(),
                    name.len(),
                    path.as_mut_ptr(),
                    path.len(),
                )
            };
            assert_eq!(r, QIMGV_OK, "no entry at index {i}");
            unsafe { CStr::from_ptr(name.as_ptr()) }
                .to_string_lossy()
                .into_owned()
        })
        .collect()
}

/// `set_sort` re-orders asynchronously on the engine thread: poll until the
/// listing reads as expected.
fn wait_for_names(engine: *mut QimgvEngine, expected: &[&str]) {
    let want: Vec<String> = expected.iter().map(|s| s.to_string()).collect();
    let deadline = Instant::now() + Duration::from_secs(5);
    loop {
        let got = file_names(engine, expected.len());
        if got == want {
            return;
        }
        assert!(
            Instant::now() < deadline,
            "resort timed out: got {got:?}, want {want:?}"
        );
        std::thread::sleep(Duration::from_millis(10));
    }
}

#[test]
fn sort_codes_map_to_the_documented_orders() {
    // qimgv's SortingMode (settings.h), the wire codes (qimgv_engine.h) and
    // SortMode (sort.rs) are three hand-maintained orderings of the same six
    // modes. The codes are pinned literally here by behavior — the C++ side
    // asserts the enum->macro mapping and the macro values themselves, so a
    // renumbering on either end lands in a test. Sorting by the wrong column is
    // the kind of bug that never crashes and looks completely plausible, so name,
    // size and mtime are chosen to be mutually contradictory.
    let dir = tempfile::tempdir().unwrap();
    let t0 = std::time::SystemTime::UNIX_EPOCH + Duration::from_secs(1_700_000_000);
    // (name, size, mtime) chosen so that all six orders are different
    // permutations: name a<b<c, size a<c<b, time b<a<c.
    let layout = [
        ("a.jpg", 10usize, t0 + Duration::from_secs(3600)),
        ("b.jpg", 30, t0), // oldest
        ("c.jpg", 20, t0 + Duration::from_secs(7200)),
    ]; // newest
    for &(name, size, mtime) in &layout {
        let p = dir.path().join(name);
        std::fs::write(&p, vec![b'x'; size]).unwrap();
        // the handle must carry write access for the time set to succeed:
        // Windows SetFileTime demands FILE_WRITE_ATTRIBUTES (a read-only
        // File::open handle is refused), while Linux futimens only asked for
        // file ownership — the platform assumption this fixture carried
        // unnoticed until the Windows port surfaced it
        std::fs::OpenOptions::new()
            .write(true)
            .open(&p)
            .unwrap()
            .set_modified(mtime)
            .unwrap();
    }

    let flag = AtomicBool::new(false);
    let engine = new_engine(Some("jpg"), false, &flag);
    assert!(!engine.is_null());
    let path_c = CString::new(dir.path().to_str().unwrap()).unwrap();
    assert_eq!(
        unsafe { qimgv_engine_open(engine, path_c.as_ptr(), 0, std::ptr::null_mut(),) },
        QIMGV_OK
    );
    take_event(engine, Duration::from_secs(5)).expect("no DirListed event");
    assert_eq!(
        file_names(engine, 3),
        vec!["a.jpg", "b.jpg", "c.jpg"],
        "sort rides with OpenDir"
    );

    for (code, expected) in [
        (0, ["a.jpg", "b.jpg", "c.jpg"]), // QIMGV_SORT_NAME
        (1, ["c.jpg", "b.jpg", "a.jpg"]), // QIMGV_SORT_NAME_DESC
        (2, ["b.jpg", "a.jpg", "c.jpg"]), // QIMGV_SORT_TIME: oldest first
        (3, ["c.jpg", "a.jpg", "b.jpg"]), // QIMGV_SORT_TIME_DESC
        (4, ["a.jpg", "c.jpg", "b.jpg"]), // QIMGV_SORT_SIZE: smallest first
        (5, ["b.jpg", "c.jpg", "a.jpg"]), // QIMGV_SORT_SIZE_DESC
    ] {
        assert_eq!(unsafe { qimgv_engine_set_sort(engine, code) }, QIMGV_OK);
        wait_for_names(engine, &expected);
    }

    // an unknown code must be refused, not silently fall back to a sort order
    assert_eq!(
        unsafe { qimgv_engine_set_sort(engine, 6) },
        QIMGV_ERR_BAD_SORT
    );
    unsafe { qimgv_engine_free(engine) };
}

// --- teardown ---------------------------------------------------------------

static NOTIFY_STARTED: AtomicBool = AtomicBool::new(false);
static NOTIFY_FINISHED: AtomicBool = AtomicBool::new(false);

/// Stands in for EngineBridge::notifyCb, which writes through a pointer to a
/// member of the C++ object that owns the engine. Such a callback must not be
/// running once qimgv_engine_free returns: ~EngineBridge frees the engine and
/// then closes its eventfd.
extern "C" fn slow_notify(_: *mut c_void) {
    NOTIFY_STARTED.store(true, Ordering::SeqCst);
    std::thread::sleep(Duration::from_millis(200));
    NOTIFY_FINISHED.store(true, Ordering::SeqCst);
}

#[test]
fn free_waits_for_a_notify_callback_that_is_already_running() {
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("a.jpg"), b"x").unwrap();
    let path_c = CString::new(dir.path().to_str().unwrap()).unwrap();

    let engine =
        unsafe { qimgv_engine_new(Some(slow_notify), std::ptr::null_mut(), c"jpg".as_ptr()) };
    assert!(!engine.is_null());
    assert_eq!(
        unsafe { qimgv_engine_open(engine, path_c.as_ptr(), 0, std::ptr::null_mut(),) },
        QIMGV_OK
    );

    // free while the callback is provably mid-flight
    let deadline = Instant::now() + Duration::from_secs(5);
    while !NOTIFY_STARTED.load(Ordering::SeqCst) {
        assert!(Instant::now() < deadline, "the notify callback never ran");
        std::thread::sleep(Duration::from_millis(5));
    }
    unsafe { qimgv_engine_free(engine) };

    assert!(
        NOTIFY_FINISHED.load(Ordering::SeqCst),
        "qimgv_engine_free returned while the caller's callback was still running"
    );
}

#[test]
fn a_truncated_take_event_still_owes_the_same_event() {
    // take_event pops before it marshals. Without a place to put what it cannot
    // write, a caller holding a too-small buffer DESTROYS the event — and a
    // DirListed that never arrives is indistinguishable from an open that never
    // answers. This file owns C-ABI buffer semantics, so the guarantee is pinned
    // here rather than only in the C++ consumer's retry loop.
    let flag = AtomicBool::new(false);
    let engine = new_engine(Some("jpg"), true, &flag);

    // a subject longer than the tiny buffer below, in components the kernel
    // accepts (255 bytes each)
    let dir = tempfile::tempdir().unwrap();
    let mut deep = dir.path().to_path_buf();
    for _ in 0..3 {
        deep = deep.join("d".repeat(200));
    }
    std::fs::create_dir_all(&deep).unwrap();
    let path_c = CString::new(deep.to_str().unwrap()).unwrap();
    unsafe {
        assert_eq!(
            qimgv_engine_open(engine, path_c.as_ptr(), 0, std::ptr::null_mut()),
            QIMGV_OK
        );
    }
    assert!(
        wait_flag(&flag, Duration::from_secs(5)),
        "no notify for the open"
    );

    let mut ev = QimgvEvent {
        kind: QIMGV_EVENT_NONE,
        code: QIMGV_OK,
        epoch: 0,
        seq: 0,
        revision: 0,
    };
    let mut tiny = [0 as c_char; 8];
    let mut m = QimgvMutation {
        kind: 0,
        is_dir: 0,
        size: 0,
        mtime_ms: 0,
        index: 0,
    };
    let r = unsafe {
        qimgv_engine_take_event(
            engine,
            &mut ev,
            tiny.as_mut_ptr(),
            tiny.len(),
            std::ptr::null_mut(),
            0,
            &mut m,
        )
    };
    assert_eq!(
        r, QIMGV_ERR_TRUNCATED,
        "a short buffer must report truncation, got {r}"
    );

    // and the event is still owed: the same call with room to spare must return it
    let mut ev2 = QimgvEvent {
        kind: QIMGV_EVENT_NONE,
        code: QIMGV_OK,
        epoch: 0,
        seq: 0,
        revision: 0,
    };
    let mut big = vec![0 as c_char; 4096];
    let deadline = Instant::now() + Duration::from_secs(5);
    let kind = loop {
        let rr = unsafe {
            qimgv_engine_take_event(
                engine,
                &mut ev2,
                big.as_mut_ptr(),
                big.len(),
                std::ptr::null_mut(),
                0,
                &mut m,
            )
        };
        assert!(
            rr != QIMGV_ERR_TRUNCATED,
            "the retry with a large buffer still truncated"
        );
        if rr > 0 {
            break ev2.kind;
        }
        assert!(
            Instant::now() < deadline,
            "the truncated event was lost, not deferred"
        );
        std::thread::sleep(Duration::from_millis(5));
    };
    assert_eq!(kind, QIMGV_EVENT_DIR_LISTED);
    let written = unsafe { CStr::from_ptr(big.as_ptr()) }
        .to_string_lossy()
        .into_owned();
    assert_eq!(
        written,
        deep.to_str().unwrap(),
        "the deferred event must still name its directory"
    );

    unsafe { qimgv_engine_free(engine) };
}

#[test]
fn compare_names_is_the_engines_order_exposed_purely() {
    // qimgv_engine_compare_names is the engine's own comparator behind an
    // extern "C" boundary, so a caller that sorts outside the mirror (sibling
    // navigation) agrees with the view instead of approximating it with a
    // collator. It touches no engine instance, so this test owns the pure
    // semantics: sign convention, numeric digit runs, the ascending/descending
    // mirror, and the null-input answer.
    let a = CString::new("a").unwrap();
    let b = CString::new("b").unwrap();
    let ab = |x: &CString, y: &CString, mode| unsafe {
        qimgv_engine_compare_names(x.as_ptr(), y.as_ptr(), mode)
    };
    // strcmp sign convention: the argument order decides the sign
    assert!(ab(&a, &b, QIMGV_SORT_NAME) < 0);
    assert!(ab(&b, &a, QIMGV_SORT_NAME) > 0);
    assert_eq!(ab(&a, &a, QIMGV_SORT_NAME), 0);
    // NAME_DESC is the exact mirror, not a different rule
    assert!(ab(&a, &b, QIMGV_SORT_NAME_DESC) > 0);
    assert!(ab(&b, &a, QIMGV_SORT_NAME_DESC) < 0);
    // numeric digit runs compare by value, not lexically: "img2" < "img10"
    let img2 = CString::new("img2.jpg").unwrap();
    let img10 = CString::new("img10.jpg").unwrap();
    assert!(ab(&img2, &img10, QIMGV_SORT_NAME) < 0);
    // null inputs answer 0 rather than panicking across the ABI
    unsafe {
        assert_eq!(
            qimgv_engine_compare_names(std::ptr::null(), b.as_ptr(), QIMGV_SORT_NAME),
            0
        );
    }
}

#[test]
fn export_listing_header_and_row_identity() {
    // The arena's header (file_count, dir_count, session, revision,
    // applied_sort, directory) and the per-row id/content_revision are the
    // snapshot contract: a consumer reads identity and the applied sort from
    // here, not from the mutation notices. Getting an offset wrong yields a
    // plausible but wrong listing, so the bytes are decoded and checked here
    // where the C-ABI semantics are owned.
    let flag = AtomicBool::new(false);
    let engine = new_engine(Some("jpg"), true, &flag);
    assert!(!engine.is_null());
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("a.jpg"), b"x").unwrap();
    std::fs::write(dir.path().join("b.jpg"), b"y").unwrap();
    std::fs::create_dir(dir.path().join("sub")).unwrap();
    let path_c = CString::new(dir.path().to_str().unwrap()).unwrap();
    let mut open_epoch: u64 = 0;
    unsafe {
        assert_eq!(
            qimgv_engine_open(engine, path_c.as_ptr(), QIMGV_SORT_NAME, &mut open_epoch),
            QIMGV_OK
        );
    }
    assert!(wait_flag(&flag, Duration::from_secs(5)));
    let mut event = std::mem::MaybeUninit::uninit();
    let mut times = QimgvListingTimes {
        scan_ms: u64::MAX,
        metadata_ms: u64::MAX,
        install_ms: u64::MAX,
        queue_ms: u64::MAX,
    };
    unsafe {
        assert_eq!(
            qimgv_engine_take_notice(engine, event.as_mut_ptr(), &mut times),
            1
        );
        let notice = event.assume_init();
        assert_eq!(notice.kind, QIMGV_EVENT_DIR_LISTED);
        assert_eq!(notice.epoch, open_epoch);
    }
    assert_ne!(times.scan_ms, u64::MAX);
    assert!(times.metadata_ms <= times.scan_ms);
    assert_ne!(times.install_ms, u64::MAX);
    assert_ne!(times.queue_ms, u64::MAX);

    let rd32 = |b: &[u8], off: usize| -> u32 {
        u32::from_le_bytes([b[off], b[off + 1], b[off + 2], b[off + 3]])
    };
    let rd64 =
        |b: &[u8], off: usize| -> u64 { u64::from_le_bytes(b[off..off + 8].try_into().unwrap()) };
    let mut needed: u32 = 0;
    let (mut fc, mut dc, mut rev) = (0u32, 0u32, 0u64);
    unsafe {
        assert_eq!(
            qimgv_engine_export_listing(
                engine,
                std::ptr::null_mut(),
                0,
                &mut needed,
                &mut fc,
                &mut dc,
                &mut rev
            ),
            QIMGV_ERR_TRUNCATED
        );
        assert!(
            needed > 32,
            "the header alone is 32 bytes plus the directory"
        );
        let mut arena = vec![0u8; needed as usize];
        assert_eq!(
            qimgv_engine_export_listing(
                engine,
                arena.as_mut_ptr(),
                arena.len(),
                &mut needed,
                &mut fc,
                &mut dc,
                &mut rev
            ),
            QIMGV_OK
        );
        assert_eq!((fc, dc), (2, 1));
        assert_eq!(rd32(&arena, 0), 2);
        assert_eq!(rd32(&arena, 4), 1);
        assert_eq!(
            rd64(&arena, 8),
            open_epoch,
            "header session must be the open's"
        );
        assert_eq!(
            rd64(&arena, 16),
            rev,
            "header revision must match revision_out"
        );
        assert_eq!(rd32(&arena, 24) as c_int, QIMGV_SORT_NAME);
        let dir_len = rd32(&arena, 28) as usize;
        assert_eq!(
            &arena[32..32 + dir_len],
            dir.path().to_str().unwrap().as_bytes(),
            "the header carries the directory the rows belong to"
        );
        // the sibling section: a 0/1 flag and two lengths, then the bytes. The
        // export may come before or after the neighbours arrive; both are whole
        let mut off = 32 + dir_len;
        // what the open named: a folder here, so no name
        assert_eq!(rd32(&arena, off) as c_int, QIMGV_OPENED_DIR);
        assert_eq!(rd32(&arena, off + 4), 0, "a folder open names no file");
        off += 8;
        assert!(rd32(&arena, off) <= 1, "siblings_known is a flag");
        off += 12 + rd32(&arena, off + 4) as usize + rd32(&arena, off + 8) as usize;
        // walk the rows: distinct non-zero ids, and the arena consumed exactly
        let mut ids = Vec::new();
        for _ in 0..(fc + dc) {
            let id = rd64(&arena, off);
            assert_ne!(id, 0, "a row with no identity cannot be followed");
            assert_ne!(rd64(&arena, off + 8), 0, "content_revision starts at 1");
            ids.push(id);
            assert!(rd32(&arena, off + 32) <= 1, "has_metadata is a flag");
            off += 44 + rd32(&arena, off + 36) as usize + rd32(&arena, off + 40) as usize;
        }
        assert_eq!(off, arena.len(), "the arena must be consumed exactly");
        ids.sort_unstable();
        ids.dedup();
        assert_eq!(ids.len(), (fc + dc) as usize, "ids are unique");
        qimgv_engine_free(engine);
    }
}

#[test]
fn timestamps_ffi_distinguishes_argument_errors_from_native_outcomes() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("entry");
    std::fs::write(&path, b"unchanged").unwrap();
    let encoded = CString::new(path.to_str().unwrap()).unwrap();
    let mut result = FileResult::default();
    unsafe {
        assert_eq!(
            qimgv_file_restore_timestamps(
                encoded.as_ptr(),
                1234,
                5678,
                Some(collect_file_result),
                &mut result as *mut _ as *mut c_void
            ),
            QIMGV_OK
        );
        assert_eq!(result.code, 0);
        assert_eq!(result.native_error, 0);
        assert!(result.detail.is_empty());
        assert_eq!(result.source_removed, 0);
        assert_eq!(
            std::fs::metadata(&path).unwrap().modified().unwrap(),
            std::time::UNIX_EPOCH + Duration::from_millis(1234)
        );
        assert_eq!(
            qimgv_file_restore_timestamps(
                std::ptr::null(),
                0,
                0,
                Some(collect_file_result),
                &mut result as *mut _ as *mut c_void
            ),
            QIMGV_ERR_INVALID
        );
        assert_eq!(
            qimgv_file_restore_timestamps(encoded.as_ptr(), 0, 0, None, std::ptr::null_mut()),
            QIMGV_ERR_INVALID
        );
        std::fs::remove_file(path).unwrap();
        assert_eq!(
            qimgv_file_restore_timestamps(
                encoded.as_ptr(),
                0,
                0,
                Some(collect_file_result),
                &mut result as *mut _ as *mut c_void
            ),
            QIMGV_OK
        );
    }
    assert_eq!(result.code, qimgv_engine::file_ops::OTHER_ERROR);
    assert_ne!(result.native_error, 0);
    assert!(!result.detail.is_empty());
}

#[cfg(target_os = "linux")]
#[test]
fn navigation_wire_distinguishes_unknown_from_empty_and_preserves_row_versions() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("a.jpg");
    std::fs::write(&path, []).unwrap();
    let root = CString::new(dir.path().to_str().unwrap()).unwrap();
    let engine =
        unsafe { qimgv_engine_new_for_navigation(None, std::ptr::null_mut(), c"jpg".as_ptr()) };
    assert!(!engine.is_null());
    let read_row = || unsafe {
        let mut bytes = [0u8; 4096];
        let (mut needed, mut files, mut dirs, mut revision) = (0, 0, 0, 0);
        assert_eq!(
            qimgv_engine_export_listing(
                engine,
                bytes.as_mut_ptr(),
                bytes.len(),
                &mut needed,
                &mut files,
                &mut dirs,
                &mut revision
            ),
            QIMGV_OK
        );
        assert_eq!((files, dirs), (1, 0));
        let len = |at| u32::from_le_bytes(bytes[at..at + 4].try_into().unwrap()) as usize;
        let siblings = 32 + len(28) + 8;
        let row = siblings + 12 + len(siblings + 4) + len(siblings + 8);
        let field = |at| u64::from_le_bytes(bytes[at..at + 8].try_into().unwrap());
        let mut meta = std::mem::MaybeUninit::uninit();
        let mut name = [0; 32];
        let mut path = [0; 1024];
        assert_eq!(
            qimgv_engine_file_entry_at(
                engine,
                0,
                meta.as_mut_ptr(),
                name.as_mut_ptr(),
                name.len(),
                path.as_mut_ptr(),
                path.len()
            ),
            QIMGV_OK
        );
        assert_eq!(meta.assume_init().size, field(row + 16));
        (field(row), field(row + 8), field(row + 16))
    };
    let wait = |kind| {
        let deadline = Instant::now() + Duration::from_secs(5);
        loop {
            let event =
                take_event(engine, deadline.saturating_duration_since(Instant::now())).unwrap();
            if event.0 == kind {
                break;
            }
        }
    };
    unsafe {
        assert_eq!(
            qimgv_engine_open(engine, root.as_ptr(), QIMGV_SORT_NAME, std::ptr::null_mut()),
            QIMGV_OK
        );
        wait(QIMGV_EVENT_DIR_LISTED);
        let (id, version, size) = read_row();
        assert_eq!(size, QIMGV_UNKNOWN_SIZE);
        let renamed = dir.path().join("b.jpg");
        std::fs::rename(&path, &renamed).unwrap();
        wait(QIMGV_EVENT_DIR_MUTATED);
        assert_eq!(read_row(), (id, version, 0));
        assert_eq!(
            qimgv_engine_open(
                engine,
                root.as_ptr(),
                QIMGV_SORT_NAME_DESC,
                std::ptr::null_mut()
            ),
            QIMGV_OK
        );
        wait(QIMGV_EVENT_DIR_LISTED);
        let (id, version, size) = read_row();
        assert_eq!(size, QIMGV_UNKNOWN_SIZE);
        assert_eq!(
            qimgv_engine_set_sort(engine, 4 /* QIMGV_SORT_SIZE */),
            QIMGV_OK
        );
        wait(QIMGV_EVENT_SORT_CHANGED);
        assert_eq!(read_row(), (id, version, 0));
        assert_eq!(
            qimgv_engine_open(engine, root.as_ptr(), QIMGV_SORT_NAME, std::ptr::null_mut()),
            QIMGV_OK
        );
        wait(QIMGV_EVENT_DIR_LISTED);
        let (id, version, size) = read_row();
        assert_eq!(size, QIMGV_UNKNOWN_SIZE);
        use std::io::Write;
        std::fs::OpenOptions::new()
            .append(true)
            .open(renamed)
            .unwrap()
            .write_all(b"updated")
            .unwrap();
        wait(QIMGV_EVENT_DIR_MUTATED);
        assert_eq!(read_row(), (id, version + 1, 7));
        qimgv_engine_free(engine);
    }
}

fn encode_test_png(
    color: png::ColorType,
    depth: png::BitDepth,
    width: u32,
    height: u32,
    palette: Option<&[u8]>,
    data: &[u8],
) -> Vec<u8> {
    let mut bytes = Vec::new();
    {
        let mut encoder = png::Encoder::new(&mut bytes, width, height);
        encoder.set_color(color);
        encoder.set_depth(depth);
        if let Some(palette) = palette {
            encoder.set_palette(palette.to_vec());
        }
        let mut writer = encoder.write_header().unwrap();
        writer.write_image_data(data).unwrap();
    }
    bytes
}

struct DirectPng {
    output: Vec<u8>,
    result: QimgvPngDecodeResult,
}

impl DirectPng {
    fn decode(encoded: &[u8], stride: usize, height: usize, output_format: c_int) -> (c_int, Self) {
        let mut output = vec![0xAA; stride * height];
        let mut result: QimgvPngDecodeResult = unsafe { std::mem::zeroed() };
        let status = unsafe {
            qimgv_png_decode_direct(
                encoded.as_ptr(),
                encoded.len(),
                output.as_mut_ptr(),
                stride,
                output_format,
                &mut result,
                None,
                std::ptr::null_mut(),
            )
        };
        (status, Self { output, result })
    }
}

impl Drop for DirectPng {
    fn drop(&mut self) {
        unsafe {
            qimgv_png_decode_result_free(&mut self.result);
        }
    }
}

#[test]
fn png_direct_emits_text_metadata_through_the_callback() {
    let mut encoded = Vec::new();
    {
        let mut encoder = png::Encoder::new(&mut encoded, 1, 1);
        encoder.set_color(png::ColorType::Rgb);
        encoder.set_depth(png::BitDepth::Eight);
        encoder
            .add_text_chunk("Software".to_owned(), "ImPulse".to_owned())
            .unwrap();
        encoder
            .add_ztxt_chunk("Comment".to_owned(), "compressed".to_owned())
            .unwrap();
        encoder
            .add_itxt_chunk("XML:com.adobe.xmp".to_owned(), "<x/>".to_owned())
            .unwrap();
        let mut writer = encoder.write_header().unwrap();
        writer.write_image_data(&[1, 2, 3]).unwrap();
    }
    let mut output = vec![0_u8; 4];
    let mut result: QimgvPngDecodeResult = unsafe { std::mem::zeroed() };
    let mut values: Vec<(Vec<u8>, Vec<u8>)> = Vec::new();
    let status = unsafe {
        qimgv_png_decode_direct(
            encoded.as_ptr(),
            encoded.len(),
            output.as_mut_ptr(),
            4,
            QIMGV_PNG_OUTPUT_BGRA32,
            &mut result,
            Some(collect_png_text),
            &mut values as *mut _ as *mut c_void,
        )
    };
    assert_eq!(status, QIMGV_OK);
    unsafe {
        qimgv_png_decode_result_free(&mut result);
    }
    assert_eq!(
        values,
        vec![
            (b"Software".to_vec(), b"ImPulse".to_vec()),
            (b"Comment".to_vec(), b"compressed".to_vec()),
            (b"XML:com.adobe.xmp".to_vec(), b"<x/>".to_vec()),
        ]
    );
}

#[test]
fn png_direct_writes_packed_indices_with_the_requested_row_stride() {
    let palette = [255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 0];
    // 5 pixels at 4 bits each: 3 bytes per row, with a padding nibble.
    let pixels = [0x01, 0x23, 0x10, 0x32, 0x10, 0x20];
    let encoded = encode_test_png(
        png::ColorType::Indexed,
        png::BitDepth::Four,
        5,
        2,
        Some(&palette),
        &pixels,
    );
    let stride = 8; // QImage pads Indexed8 rows to four bytes
    let (status, decoded) = DirectPng::decode(&encoded, stride, 2, QIMGV_PNG_OUTPUT_INDEXED8);
    assert_eq!(status, QIMGV_OK);
    assert_eq!((decoded.result.width, decoded.result.height), (5, 2));
    assert_eq!(decoded.result.indexed, 1);
    assert_eq!(decoded.result.has_alpha, 0);
    assert_eq!(decoded.result.palette_len, palette.len());
    let expected = [[0, 1, 2, 3, 1], [3, 2, 1, 0, 2]];
    for (row, values) in expected.iter().enumerate() {
        let start = row * stride;
        assert_eq!(&decoded.output[start..start + 5], values);
        assert!(
            decoded.output[start + 5..start + 8]
                .iter()
                .all(|byte| *byte == 0xAA)
        );
    }
    let palette_bytes =
        unsafe { std::slice::from_raw_parts(decoded.result.palette, decoded.result.palette_len) };
    assert_eq!(palette_bytes, palette);
}

#[test]
fn png_direct_converts_rgb_rows_to_display_order() {
    let encoded = encode_test_png(
        png::ColorType::Rgb,
        png::BitDepth::Eight,
        2,
        2,
        None,
        &[1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12],
    );
    let (status, decoded) = DirectPng::decode(&encoded, 8, 2, QIMGV_PNG_OUTPUT_BGRA32);
    assert_eq!(status, QIMGV_OK);
    assert_eq!((decoded.result.width, decoded.result.height), (2, 2));
    assert_eq!(decoded.result.indexed, 0);
    assert_eq!(decoded.result.has_alpha, 0);
    assert_eq!(
        &decoded.output[..16],
        &[3, 2, 1, 255, 6, 5, 4, 255, 9, 8, 7, 255, 12, 11, 10, 255]
    );
}

#[test]
fn png_direct_writes_straight_alpha_and_default_resolution() {
    let encoded = encode_test_png(
        png::ColorType::Rgba,
        png::BitDepth::Eight,
        1,
        1,
        None,
        &[10, 20, 30, 128],
    );
    let (status, decoded) = DirectPng::decode(&encoded, 4, 1, QIMGV_PNG_OUTPUT_BGRA32);
    assert_eq!(status, QIMGV_OK);
    assert_eq!(decoded.result.indexed, 0);
    assert_eq!(decoded.result.has_alpha, 1);
    assert_eq!(&decoded.output[..4], &[30, 20, 10, 128]);
    assert_eq!(
        (
            decoded.result.dots_per_meter_x,
            decoded.result.dots_per_meter_y
        ),
        (3937, 3937)
    );
}

#[test]
fn png_direct_writes_grayscale_rows_and_rejects_layout_mismatch() {
    let encoded = encode_test_png(
        png::ColorType::Grayscale,
        png::BitDepth::Eight,
        2,
        1,
        None,
        &[0, 200],
    );
    let (status, decoded) = DirectPng::decode(&encoded, 4, 1, QIMGV_PNG_OUTPUT_GRAY8);
    assert_eq!(status, QIMGV_OK);
    assert_eq!((decoded.result.width, decoded.result.height), (2, 1));
    assert_eq!(decoded.result.indexed, 0);
    assert_eq!(decoded.result.has_alpha, 0);
    assert_eq!(&decoded.output[..4], &[0, 200, 0xAA, 0xAA]);

    let (status, _) = DirectPng::decode(&encoded, 4, 1, 99);
    assert_eq!(status, QIMGV_ERR_INVALID);
    let indexed = encode_test_png(
        png::ColorType::Indexed,
        png::BitDepth::Eight,
        1,
        1,
        Some(&[255, 0, 0]),
        &[0],
    );
    let (status, _) = DirectPng::decode(&indexed, 4, 1, QIMGV_PNG_OUTPUT_BGRA32);
    assert_eq!(status, QIMGV_ERR_INVALID);
}
