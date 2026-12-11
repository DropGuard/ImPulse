//! Single-entry filesystem transactions, independent of Qt and UI planning.
//! Directory traversal, merge/conflict decisions and trash policy stay with the
//! caller; names are claimed by rename itself, never check-then-rename, and a
//! failed recovery retains the backup for the caller to report.
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};

pub const SUCCESS: i32 = 0;
pub const SOURCE_DOES_NOT_EXIST: i32 = 5;
pub const DESTINATION_DIR_EXISTS: i32 = 2;
pub const OTHER_ERROR: i32 = 10;

/// Native entry displacement request encoded by the FFI as an integer.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum DisplaceOperation {
    /// Claim a destination with an atomic no-replace rename.
    RenameNoReplace = 0,
    /// Move an existing entry to a unique sibling backup path.
    Backup = 1,
    /// Restore a backup without replacing a competing destination.
    Restore = 2,
}

impl TryFrom<i32> for DisplaceOperation {
    type Error = ();

    fn try_from(value: i32) -> Result<Self, Self::Error> {
        match value {
            0 => Ok(Self::RenameNoReplace),
            1 => Ok(Self::Backup),
            2 => Ok(Self::Restore),
            _ => Err(()),
        }
    }
}

#[derive(Debug)]
pub struct Outcome {
    pub code: i32,
    pub native_error: i32,
    pub detail: String,
    pub path: PathBuf,
    pub source_removed: bool,
}
impl Outcome {
    pub fn code(code: i32) -> Self {
        Self {
            code,
            native_error: 0,
            detail: String::new(),
            path: PathBuf::new(),
            source_removed: false,
        }
    }
    fn error(error: io::Error) -> Self {
        let mut result = Self::code(OTHER_ERROR);
        result.native_error = error.raw_os_error().unwrap_or(0);
        let tag = if cfg!(windows) { "Win32" } else { "errno" };
        result.detail = format!("{tag} {}: {error}", result.native_error);
        result
    }
    fn message(message: String) -> Self {
        let mut result = Self::code(OTHER_ERROR);
        result.detail = message;
        result
    }
}

pub fn rename_no_replace(source: &Path, destination: &Path) -> Outcome {
    #[cfg(target_os = "linux")]
    {
        use std::os::unix::ffi::OsStrExt;
        let (Ok(source), Ok(destination)) = (
            std::ffi::CString::new(source.as_os_str().as_bytes()),
            std::ffi::CString::new(destination.as_os_str().as_bytes()),
        ) else {
            return Outcome::message("A filename contains NUL.".into());
        };
        // SAFETY: both CStrings are live for the syscall; no pointer escapes.
        if unsafe {
            libc::syscall(
                libc::SYS_renameat2,
                libc::AT_FDCWD,
                source.as_ptr(),
                libc::AT_FDCWD,
                destination.as_ptr(),
                libc::RENAME_NOREPLACE,
            )
        } == 0
        {
            Outcome::code(SUCCESS)
        } else {
            Outcome::error(io::Error::last_os_error())
        }
    }
    #[cfg(windows)]
    {
        use std::os::windows::ffi::OsStrExt;
        #[link(name = "kernel32")]
        unsafe extern "system" {
            fn MoveFileExW(source: *const u16, destination: *const u16, flags: u32) -> i32;
        }
        let source: Vec<u16> = source.as_os_str().encode_wide().chain(Some(0)).collect();
        let destination: Vec<u16> = destination
            .as_os_str()
            .encode_wide()
            .chain(Some(0))
            .collect();
        // SAFETY: terminated wide strings remain live for this synchronous
        // call. WRITE_THROUGH enables neither replacement nor copy fallback.
        if unsafe { MoveFileExW(source.as_ptr(), destination.as_ptr(), 8) } != 0 {
            Outcome::code(SUCCESS)
        } else {
            Outcome::error(io::Error::last_os_error())
        }
    }
    #[cfg(not(any(target_os = "linux", windows)))]
    {
        let _ = (source, destination);
        Outcome::message("No-replace rename is unsupported on this platform.".into())
    }
}

fn check_backup_entry(path: &Path, restoring: bool) -> Option<Outcome> {
    let Ok(metadata) = fs::symlink_metadata(path) else {
        return Some(Outcome::code(SOURCE_DOES_NOT_EXIST));
    };
    let is_symlink = metadata.file_type().is_symlink();
    if metadata.is_dir() && !is_symlink {
        return Some(Outcome::code(DESTINATION_DIR_EXISTS));
    }
    if !metadata.is_file() && !is_symlink {
        return Some(Outcome::message(format!(
            "Unsupported entry type cannot be {}: {}",
            if restoring { "restored" } else { "backed up" },
            path.display()
        )));
    }
    None
}

pub fn backup(path: &Path) -> Outcome {
    if let Some(result) = check_backup_entry(path, false) {
        return result;
    }
    static SEQUENCE: AtomicU64 = AtomicU64::new(0);
    let mut name = path.as_os_str().to_os_string();
    name.push(format!(
        ".impulse-tmp-{}-{}",
        std::process::id(),
        SEQUENCE.fetch_add(1, Ordering::Relaxed)
    ));
    let candidate = PathBuf::from(name);
    let mut result = rename_no_replace(path, &candidate);
    if result.code == SUCCESS {
        result.path = candidate;
    }
    result
}

pub fn restore(backup: &Path, path: &Path) -> Outcome {
    if let Some(result) = check_backup_entry(backup, true) {
        return result;
    }
    let mut result = rename_no_replace(backup, path);
    if result.code != SUCCESS {
        result.detail.push_str(&format!(
            "; the original destination is preserved at {}",
            backup.display()
        ));
    }
    result
}

pub const DESTINATION_FILE_EXISTS: i32 = 1;
pub const SOURCE_NOT_WRITABLE: i32 = 3;
pub const DESTINATION_NOT_WRITABLE: i32 = 4;
pub const DESTINATION_DOES_NOT_EXIST: i32 = 6;
pub const DIRECTORY_NOT_EMPTY: i32 = 7;
pub const NOTHING_TO_DO: i32 = 8;
pub const SOURCE_NOT_REMOVED: i32 = 9;

/// The FFI exposes these discriminants as integers; the transaction uses the
/// named variants so its policy does not depend on callers remembering codes.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum TransferOperation {
    /// Copy one file or symlink entry without removing the source.
    Copy = 0,
    /// Prefer a same-device rename, then copy and remove on cross-device moves.
    Move = 1,
    /// Rename only; never copy after a native failure.
    Rename = 2,
    /// Legacy copy/remove behavior, following the source symlink.
    LegacyCopyRemoveMove = 3,
    /// Legacy copy-to-directory behavior, following the source symlink.
    LegacyCopyToDirectory = 4,
}

impl TryFrom<i32> for TransferOperation {
    type Error = ();

    fn try_from(value: i32) -> Result<Self, Self::Error> {
        match value {
            0 => Ok(Self::Copy),
            1 => Ok(Self::Move),
            2 => Ok(Self::Rename),
            3 => Ok(Self::LegacyCopyRemoveMove),
            4 => Ok(Self::LegacyCopyToDirectory),
            _ => Err(()),
        }
    }
}

impl TransferOperation {
    fn moves_source(self) -> bool {
        matches!(self, Self::Move | Self::Rename | Self::LegacyCopyRemoveMove)
    }

    fn is_rename_only(self) -> bool {
        self == Self::Rename
    }

    fn uses_copy_remove_move(self) -> bool {
        self == Self::LegacyCopyRemoveMove
    }

    fn follows_source_symlink(self) -> bool {
        matches!(
            self,
            Self::LegacyCopyRemoveMove | Self::LegacyCopyToDirectory
        )
    }

    fn checks_canonical_identity(self) -> bool {
        matches!(self, Self::Copy | Self::Move | Self::Rename)
    }
}

fn entry_exists(path: &Path) -> bool {
    fs::symlink_metadata(path).is_ok()
}

fn access_writable(path: &Path) -> bool {
    #[cfg(unix)]
    {
        use std::os::unix::ffi::OsStrExt;
        let Ok(name) = std::ffi::CString::new(path.as_os_str().as_bytes()) else {
            return false;
        };
        // SAFETY: the NUL-terminated path remains live for the access call.
        unsafe { libc::access(name.as_ptr(), libc::W_OK) == 0 }
    }
    #[cfg(windows)]
    {
        fs::metadata(path)
            .map(|metadata| !metadata.permissions().readonly())
            .unwrap_or(false)
    }
    #[cfg(not(any(unix, windows)))]
    {
        path.is_dir()
    }
}

fn copy_entry(
    source: &Path,
    destination: &Path,
    metadata: &fs::Metadata,
    follow_source_symlink: bool,
) -> io::Result<()> {
    if metadata.file_type().is_symlink() && !follow_source_symlink {
        let target = fs::read_link(source)?;
        #[cfg(unix)]
        {
            std::os::unix::fs::symlink(target, destination)
        }
        #[cfg(windows)]
        {
            use std::os::windows::fs::FileTypeExt;
            if metadata.file_type().is_symlink_dir() {
                std::os::windows::fs::symlink_dir(target, destination)
            } else {
                std::os::windows::fs::symlink_file(target, destination)
            }
        }
        #[cfg(not(any(unix, windows)))]
        {
            let _ = target;
            Err(io::Error::new(
                io::ErrorKind::Unsupported,
                "symbolic links unsupported",
            ))
        }
    } else {
        copy_regular_file(source, destination, metadata)
    }
}

// Create the final name exclusively. Besides matching QFile::copy's refusal
// to overwrite an entry that appears after preflight, this keeps a competing
// creator's contents safe when an operation has already displaced an older
// destination to a recovery path.
fn copy_regular_file(source: &Path, destination: &Path, metadata: &fs::Metadata) -> io::Result<()> {
    let mut input = File::open(source)?;
    let mut output = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(destination)?;
    let copied = (|| {
        // Keep this as explicit read/write calls. `io::copy` can select a
        // kernel file-to-file fast path whose cross-device error is not a
        // terminal read/write failure and must fall back to ordinary copying.
        let mut buffer = [0_u8; 64 * 1024];
        loop {
            let read = input.read(&mut buffer)?;
            if read == 0 {
                break;
            }
            output.write_all(&buffer[..read])?;
        }
        output.flush()?;
        output.set_permissions(metadata.permissions())
    })();
    drop(output);
    if let Err(error) = copied {
        // A failed copy must not leave a partial destination that blocks
        // restoration of the previous entry. Preserve the original I/O error;
        // if cleanup also fails, the later restore attempt reports the backup
        // path that still contains the old destination.
        let _ = fs::remove_file(destination);
        return Err(error);
    }
    Ok(())
}

fn absolute_lexical_path(path: &Path) -> io::Result<PathBuf> {
    let absolute = if path.is_absolute() {
        path.to_path_buf()
    } else {
        std::env::current_dir()?.join(path)
    };
    let mut normalized = PathBuf::new();
    for component in absolute.components() {
        match component {
            std::path::Component::CurDir => {}
            std::path::Component::ParentDir => {
                if !normalized.pop() && !normalized.has_root() {
                    normalized.push(component.as_os_str());
                }
            }
            other => normalized.push(other.as_os_str()),
        }
    }
    Ok(normalized)
}

#[cfg(windows)]
fn is_case_only_rename(source: &Path, destination: &Path, operation: TransferOperation) -> bool {
    if !operation.is_rename_only() {
        return false;
    }
    let (Ok(source), Ok(destination)) = (
        absolute_lexical_path(source),
        absolute_lexical_path(destination),
    ) else {
        return false;
    };
    use std::os::windows::ffi::OsStrExt;
    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn CompareStringOrdinal(
            string1: *const u16,
            count1: i32,
            string2: *const u16,
            count2: i32,
            ignore_case: i32,
        ) -> i32;
    }
    let source: Vec<u16> = source.as_os_str().encode_wide().collect();
    let destination: Vec<u16> = destination.as_os_str().encode_wide().collect();
    let (Ok(source_len), Ok(destination_len)) = (
        i32::try_from(source.len()),
        i32::try_from(destination.len()),
    ) else {
        return false;
    };
    if source == destination {
        return false;
    }
    // SAFETY: both UTF-16 slices remain live for the synchronous comparison;
    // explicit lengths mean neither requires a terminator.
    unsafe {
        CompareStringOrdinal(
            source.as_ptr(),
            source_len,
            destination.as_ptr(),
            destination_len,
            1,
        ) == 2 // CSTR_EQUAL
    }
}

#[cfg(not(windows))]
fn is_case_only_rename(_source: &Path, _destination: &Path, _operation: TransferOperation) -> bool {
    false
}

fn is_cross_device_error(error: i32) -> bool {
    #[cfg(windows)]
    {
        error == 17 // ERROR_NOT_SAME_DEVICE
    }
    #[cfg(unix)]
    {
        error == libc::EXDEV
    }
    #[cfg(not(any(unix, windows)))]
    {
        let _ = error;
        false
    }
}

/// Restore entry timestamps supplied by the Qt adapter as Unix milliseconds.
/// Copy transactions use the same native primitive with full source precision.
pub fn restore_entry_timestamps(path: &Path, modified_ms: i64, accessed_ms: i64) -> Outcome {
    fn system_time(millis: i64) -> Option<std::time::SystemTime> {
        let duration = std::time::Duration::from_millis(millis.unsigned_abs());
        if millis < 0 {
            std::time::UNIX_EPOCH.checked_sub(duration)
        } else {
            std::time::UNIX_EPOCH.checked_add(duration)
        }
    }
    let result = match (system_time(modified_ms), system_time(accessed_ms)) {
        (Some(modified), Some(accessed)) => restore_timestamps(path, modified, accessed),
        _ => Err(io::Error::from_raw_os_error(if cfg!(windows) {
            87
        } else {
            22
        })),
    };
    match result {
        Ok(()) => Outcome::code(SUCCESS),
        Err(error) => Outcome::error(error),
    }
}

fn restore_timestamps(
    path: &Path,
    modified: std::time::SystemTime,
    accessed: std::time::SystemTime,
) -> io::Result<()> {
    #[cfg(unix)]
    {
        use std::os::unix::ffi::OsStrExt;
        let name = std::ffi::CString::new(path.as_os_str().as_bytes())
            .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "filename contains NUL"))?;
        fn ts(value: std::time::SystemTime) -> io::Result<libc::timespec> {
            let (seconds, nanoseconds, before_epoch) =
                match value.duration_since(std::time::UNIX_EPOCH) {
                    Ok(duration) => (duration.as_secs(), duration.subsec_nanos(), false),
                    Err(error) => {
                        let duration = error.duration();
                        (duration.as_secs(), duration.subsec_nanos(), true)
                    }
                };
            let (seconds, nanoseconds) = if before_epoch && nanoseconds != 0 {
                (
                    seconds.checked_add(1).ok_or_else(invalid_timestamp)?,
                    1_000_000_000 - nanoseconds,
                )
            } else {
                (seconds, nanoseconds)
            };
            let signed_seconds = if before_epoch {
                i128::from(seconds)
                    .checked_neg()
                    .ok_or_else(invalid_timestamp)?
            } else {
                i128::from(seconds)
            };
            let seconds =
                libc::time_t::try_from(signed_seconds).map_err(|_| invalid_timestamp())?;
            // A subsecond field is below one billion, so it fits a 32-bit
            // c_long as well as the wider Unix variants.
            let nanoseconds = nanoseconds as libc::c_long;
            Ok(libc::timespec {
                tv_sec: seconds,
                tv_nsec: nanoseconds,
            })
        }
        fn invalid_timestamp() -> io::Error {
            io::Error::from_raw_os_error(libc::EINVAL)
        }
        let times = [ts(accessed)?, ts(modified)?];
        // SAFETY: path/times live through the syscall; NOFOLLOW stamps the entry.
        if unsafe {
            libc::utimensat(
                libc::AT_FDCWD,
                name.as_ptr(),
                times.as_ptr(),
                libc::AT_SYMLINK_NOFOLLOW,
            )
        } == 0
        {
            Ok(())
        } else {
            Err(io::Error::last_os_error())
        }
    }
    #[cfg(windows)]
    {
        use std::os::windows::ffi::OsStrExt;
        type Handle = usize;
        #[repr(C)]
        struct FileTime {
            low: u32,
            high: u32,
        }
        #[link(name = "kernel32")]
        unsafe extern "system" {
            fn CreateFileW(
                name: *const u16,
                access: u32,
                share: u32,
                security: *mut core::ffi::c_void,
                disposition: u32,
                flags: u32,
                template: Handle,
            ) -> Handle;
            fn SetFileTime(
                handle: Handle,
                creation: *const FileTime,
                access: *const FileTime,
                write: *const FileTime,
            ) -> i32;
            fn CloseHandle(handle: Handle) -> i32;
        }
        fn ft(value: std::time::SystemTime) -> io::Result<FileTime> {
            const WINDOWS_EPOCH_TICKS: i128 = 116_444_736_000_000_000;
            let unix_ticks = match value.duration_since(std::time::UNIX_EPOCH) {
                Ok(duration) => i128::from(duration.as_secs())
                    .checked_mul(10_000_000)
                    .and_then(|ticks| ticks.checked_add(i128::from(duration.subsec_nanos() / 100)))
                    .ok_or_else(invalid_timestamp)?,
                Err(error) => {
                    let duration = error.duration();
                    i128::from(duration.as_secs())
                        .checked_mul(10_000_000)
                        .and_then(|ticks| {
                            ticks.checked_add(i128::from(duration.subsec_nanos() / 100))
                        })
                        .and_then(i128::checked_neg)
                        .ok_or_else(invalid_timestamp)?
                }
            };
            let ticks = WINDOWS_EPOCH_TICKS
                .checked_add(unix_ticks)
                .and_then(|ticks| u64::try_from(ticks).ok())
                .ok_or_else(invalid_timestamp)?;
            Ok(FileTime {
                low: ticks as u32,
                high: (ticks >> 32) as u32,
            })
        }
        fn invalid_timestamp() -> io::Error {
            io::Error::from_raw_os_error(87) // ERROR_INVALID_PARAMETER
        }
        // Convert before acquiring the native handle so a rejected timestamp
        // cannot leak it on the Windows error path.
        let access_time = ft(accessed)?;
        let write_time = ft(modified)?;
        let name: Vec<u16> = path.as_os_str().encode_wide().chain(Some(0)).collect();
        // SAFETY: terminated path stays live; OPEN_REPARSE_POINT avoids following links.
        let handle = unsafe {
            CreateFileW(
                name.as_ptr(),
                0x100,
                0x7,
                std::ptr::null_mut(),
                3,
                0x0220_0000,
                0,
            )
        };
        if handle == Handle::MAX {
            return Err(io::Error::last_os_error());
        }
        // SAFETY: handle and FILETIME values are live for this synchronous call.
        let ok = unsafe { SetFileTime(handle, std::ptr::null(), &access_time, &write_time) };
        let error = (ok == 0).then(io::Error::last_os_error);
        // SAFETY: this function owns the handle from CreateFileW.
        unsafe {
            CloseHandle(handle);
        }
        match error {
            Some(error) => Err(error),
            None => Ok(()),
        }
    }
    #[cfg(not(any(unix, windows)))]
    {
        let _ = (path, modified, accessed);
        Err(io::Error::new(
            io::ErrorKind::Unsupported,
            "timestamp restore unsupported",
        ))
    }
}

fn remove_entry(path: &Path) -> io::Result<()> {
    let metadata = fs::symlink_metadata(path)?;
    if metadata.file_type().is_symlink() {
        #[cfg(windows)]
        {
            use std::os::windows::fs::FileTypeExt;
            if metadata.file_type().is_symlink_dir() {
                return fs::remove_dir(path);
            }
        }
        fs::remove_file(path)
    } else if metadata.is_dir() {
        fs::remove_dir(path)
    } else {
        fs::remove_file(path)
    }
}

/// One-entry transfer semantics after the integer FFI code has been converted.
/// Directory plans stay in the caller; this owns one file or link entry.
/// Caller-side preflight is for conflict UI only: this function rechecks the
/// paths and entry kinds because a decision can sit pending while the filesystem changes.
pub fn transfer(
    source: &Path,
    destination: &Path,
    operation: TransferOperation,
    overwrite: bool,
) -> Outcome {
    // The legacy copy-to-directory methods use QFile::copy, which follows a
    // source symlink and copies its target. Explicit one-entry transactions
    // copy symlink entries themselves instead.
    let follow_source_symlink = operation.follows_source_symlink();
    let metadata = match if follow_source_symlink {
        fs::metadata(source)
    } else {
        fs::symlink_metadata(source)
    } {
        Ok(value) => value,
        Err(error) if error.kind() == io::ErrorKind::NotFound => {
            return Outcome::code(SOURCE_DOES_NOT_EXIST);
        }
        Err(error) => return Outcome::error(error),
    };
    if metadata.is_dir() && !operation.is_rename_only() {
        return Outcome::message("A directory requires the file-operation service.".into());
    }
    if !metadata.is_dir() && !metadata.is_file() && !metadata.file_type().is_symlink() {
        return Outcome::message(format!(
            "Unsupported source entry type: {}",
            source.display()
        ));
    }
    let case_only_rename = is_case_only_rename(source, destination, operation);
    let same_path = match (
        absolute_lexical_path(source),
        absolute_lexical_path(destination),
    ) {
        (Ok(source), Ok(destination)) => source == destination,
        _ => false,
    };
    if same_path && !case_only_rename {
        return Outcome::code(NOTHING_TO_DO);
    }
    if operation.checks_canonical_identity()
        && !case_only_rename
        && !metadata.file_type().is_symlink()
        && entry_exists(destination)
        && let (Ok(source_real), Ok(destination_real)) =
            (fs::canonicalize(source), fs::canonicalize(destination))
        && source_real == destination_real
    {
        return Outcome::code(NOTHING_TO_DO);
    }
    #[cfg(windows)]
    if operation.moves_source()
        && !metadata.file_type().is_symlink()
        && metadata.permissions().readonly()
    {
        return Outcome::code(SOURCE_NOT_WRITABLE);
    }
    let parent = destination
        .parent()
        .filter(|parent| !parent.as_os_str().is_empty())
        .unwrap_or_else(|| Path::new("."));
    if !parent.is_dir() {
        return Outcome::code(DESTINATION_DOES_NOT_EXIST);
    }
    if !access_writable(parent) {
        return Outcome::code(DESTINATION_NOT_WRITABLE);
    }
    let destination_meta = if case_only_rename {
        None
    } else {
        fs::symlink_metadata(destination).ok()
    };
    let destination_entry_exists = destination_meta.is_some();
    if destination_entry_exists {
        let existing = destination_meta.as_ref().expect("present");
        #[cfg(windows)]
        if let Ok(target) = fs::metadata(destination)
            && target.permissions().readonly()
        {
            return Outcome::code(DESTINATION_NOT_WRITABLE);
        }
        let target_is_directory = (existing.is_dir() && !existing.file_type().is_symlink())
            || (follow_source_symlink
                && fs::metadata(destination)
                    .map(|target| target.is_dir())
                    .unwrap_or(false));
        if target_is_directory {
            return Outcome::code(DESTINATION_DIR_EXISTS);
        }
        if !overwrite {
            return Outcome::code(DESTINATION_FILE_EXISTS);
        }
    }
    let backup = if destination_entry_exists {
        let displaced = backup(destination);
        if displaced.code != SUCCESS {
            return displaced;
        }
        Some(displaced.path)
    } else {
        None
    };

    let modified = metadata.modified().ok();
    let accessed = metadata.accessed().ok();
    let mut result = Outcome::code(SUCCESS);
    let mut renamed = false;
    if operation.moves_source() && !operation.uses_copy_remove_move() {
        result = rename_no_replace(source, destination);
        renamed = result.code == SUCCESS;
        if renamed {
            result.source_removed = true;
        }
        let cross_device = is_cross_device_error(result.native_error);
        if !renamed && !(cross_device && !operation.is_rename_only()) {
            if let Some(backup_path) = &backup {
                let restored = restore(backup_path, destination);
                if restored.code != SUCCESS {
                    result.detail.push_str(&format!("; {}", restored.detail));
                }
            }
            return result;
        }
    }
    if !renamed {
        // A cross-device native move is only the failed optimization attempt;
        // do not leak its EXDEV result into the successful copy/remove
        // outcome (or misreport it if only source removal later fails).
        result = Outcome::code(SUCCESS);
        if let Err(error) = copy_entry(source, destination, &metadata, follow_source_symlink) {
            result = Outcome::error(error);
            if let Some(backup_path) = &backup {
                let restored = restore(backup_path, destination);
                if restored.code != SUCCESS {
                    result.detail.push_str(&format!("; {}", restored.detail));
                }
            }
            return result;
        }
    }
    if !renamed
        && !metadata.file_type().is_symlink()
        && let (Some(modified), Some(accessed)) = (modified, accessed)
        && let Err(error) = restore_timestamps(destination, modified, accessed)
    {
        result.detail = format!(
            "Could not restore timestamps for {}: {}",
            destination.display(),
            Outcome::error(error).detail
        );
    }
    if operation.moves_source() && !renamed {
        match remove_entry(source) {
            Ok(()) => result.source_removed = true,
            Err(error) => {
                result.code = SOURCE_NOT_REMOVED;
                let remove_error = Outcome::error(error);
                result.native_error = remove_error.native_error;
                result.detail = if result.detail.is_empty() {
                    remove_error.detail
                } else {
                    format!("{}; {}", remove_error.detail, result.detail)
                };
            }
        }
    }
    if let Some(backup_path) = backup
        && let Err(error) = remove_entry(&backup_path)
    {
        let remove_error = Outcome::error(error);
        if result.code == SUCCESS {
            result.code = OTHER_ERROR;
        }
        result.detail = if result.detail.is_empty() {
            format!(
                "The previous destination is preserved at {}: {}",
                backup_path.display(),
                remove_error.detail
            )
        } else {
            format!(
                "{}; The previous destination is preserved at {}: {}",
                result.detail,
                backup_path.display(),
                remove_error.detail
            )
        };
        if result.native_error == 0 {
            result.native_error = remove_error.native_error;
        }
    }
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn millisecond_timestamp_adapter_preserves_signed_times_and_native_failures() {
        use std::time::{Duration, UNIX_EPOCH};
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("entry");
        fs::write(&path, b"unchanged").unwrap();
        for entry in [&path, &dir.path().to_path_buf()] {
            assert_eq!(
                restore_entry_timestamps(entry, -123, 1_234_567_890_123).code,
                SUCCESS
            );
            let metadata = fs::symlink_metadata(entry).unwrap();
            assert_eq!(
                metadata.modified().unwrap(),
                UNIX_EPOCH - Duration::from_millis(123)
            );
            assert_eq!(
                metadata.accessed().unwrap(),
                UNIX_EPOCH + Duration::from_millis(1_234_567_890_123)
            );
        }
        let missing = restore_entry_timestamps(&dir.path().join("missing"), 0, 0);
        assert_eq!(missing.code, OTHER_ERROR);
        assert_ne!(missing.native_error, 0);
        assert!(!missing.detail.is_empty());
        #[cfg(windows)]
        {
            let invalid = restore_entry_timestamps(&path, i64::MIN, 0);
            assert_eq!(invalid.code, OTHER_ERROR);
            assert_eq!(invalid.native_error, 87);
        }
        assert_eq!(fs::read(path).unwrap(), b"unchanged");
    }

    #[test]
    fn displacement_and_recovery_never_replace_a_competing_entry() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("destination");
        fs::write(&path, b"old").unwrap();
        let displaced = backup(&path);
        assert_eq!(displaced.code, SUCCESS);
        assert!(!path.exists());
        fs::write(&path, b"competitor").unwrap();
        let refused = restore(&displaced.path, &path);
        assert_eq!(refused.code, OTHER_ERROR);
        assert_ne!(refused.native_error, 0);
        assert!(refused.detail.contains(displaced.path.to_str().unwrap()));
        assert_eq!(fs::read(&path).unwrap(), b"competitor");
        assert_eq!(fs::read(&displaced.path).unwrap(), b"old");
        fs::remove_file(&path).unwrap();
        assert_eq!(restore(&displaced.path, &path).code, SUCCESS);
        assert_eq!(fs::read(&path).unwrap(), b"old");
    }
    #[test]
    fn directory_and_missing_backup_are_refused() {
        let dir = tempfile::tempdir().unwrap();
        assert_eq!(backup(dir.path()).code, DESTINATION_DIR_EXISTS);
        assert_eq!(
            backup(&dir.path().join("absent")).code,
            SOURCE_DOES_NOT_EXIST
        );
    }
    #[cfg(unix)]
    #[test]
    fn dangling_symlink_is_displaced_as_an_entry() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("link");
        std::os::unix::fs::symlink("missing-relative-target", &path).unwrap();
        let displaced = backup(&path);
        assert_eq!(displaced.code, SUCCESS);
        assert_eq!(
            fs::read_link(&displaced.path).unwrap(),
            Path::new("missing-relative-target")
        );
        assert_eq!(restore(&displaced.path, &path).code, SUCCESS);
        assert_eq!(
            fs::read_link(path).unwrap(),
            Path::new("missing-relative-target")
        );
    }

    #[test]
    fn copy_collision_and_overwrite_keep_transaction_results_distinct() {
        let dir = tempfile::tempdir().unwrap();
        let source = dir.path().join("source");
        let destination = dir.path().join("destination");
        fs::write(&source, b"new").unwrap();
        fs::write(&destination, b"old").unwrap();
        assert_eq!(
            transfer(&source, &destination, TransferOperation::Copy, false).code,
            DESTINATION_FILE_EXISTS
        );
        let replaced = transfer(&source, &destination, TransferOperation::Copy, true);
        assert_eq!(replaced.code, SUCCESS);
        assert_eq!(fs::read(&destination).unwrap(), b"new");
        assert_eq!(fs::read(&source).unwrap(), b"new");
        assert_eq!(fs::read_dir(dir.path()).unwrap().count(), 2);
    }

    #[test]
    fn copy_uses_exclusive_creation_and_preserves_a_competing_destination() {
        let dir = tempfile::tempdir().unwrap();
        let source = dir.path().join("source");
        let destination = dir.path().join("destination");
        fs::write(&source, b"source").unwrap();
        fs::write(&destination, b"competitor").unwrap();
        let metadata = fs::metadata(&source).unwrap();

        let result = copy_regular_file(&source, &destination, &metadata);
        assert_eq!(result.unwrap_err().kind(), io::ErrorKind::AlreadyExists);
        assert_eq!(fs::read(&destination).unwrap(), b"competitor");
    }

    #[cfg(unix)]
    #[test]
    fn legacy_directory_copy_follows_file_symlinks_and_move_removes_only_the_link() {
        let dir = tempfile::tempdir().unwrap();
        let target = dir.path().join("target");
        let copy_link = dir.path().join("copy-link");
        let copied = dir.path().join("copied");
        let entry_link = dir.path().join("entry-link");
        let entry_copy = dir.path().join("entry-copy");
        let move_link = dir.path().join("move-link");
        let moved = dir.path().join("moved");
        fs::write(&target, b"target bytes").unwrap();
        std::os::unix::fs::symlink("target", &copy_link).unwrap();
        std::os::unix::fs::symlink("target", &entry_link).unwrap();
        std::os::unix::fs::symlink("target", &move_link).unwrap();

        let copied_result = transfer(
            &copy_link,
            &copied,
            TransferOperation::LegacyCopyToDirectory,
            false,
        );
        assert_eq!(copied_result.code, SUCCESS);
        assert!(
            fs::symlink_metadata(&copy_link)
                .unwrap()
                .file_type()
                .is_symlink()
        );
        assert!(
            !fs::symlink_metadata(&copied)
                .unwrap()
                .file_type()
                .is_symlink()
        );
        assert_eq!(fs::read(&copied).unwrap(), b"target bytes");

        let entry_result = transfer(&entry_link, &entry_copy, TransferOperation::Copy, false);
        assert_eq!(entry_result.code, SUCCESS);
        assert!(
            fs::symlink_metadata(&entry_copy)
                .unwrap()
                .file_type()
                .is_symlink()
        );
        assert_eq!(fs::read_link(&entry_copy).unwrap(), Path::new("target"));

        let moved_result = transfer(
            &move_link,
            &moved,
            TransferOperation::LegacyCopyRemoveMove,
            false,
        );
        assert_eq!(moved_result.code, SUCCESS);
        assert!(moved_result.source_removed);
        assert!(!entry_exists(&move_link));
        assert!(
            !fs::symlink_metadata(&moved)
                .unwrap()
                .file_type()
                .is_symlink()
        );
        assert_eq!(fs::read(&moved).unwrap(), b"target bytes");
        assert_eq!(fs::read(&target).unwrap(), b"target bytes");
    }

    #[test]
    fn legacy_copy_treats_a_hardlink_as_a_collision_instead_of_a_noop() {
        #[cfg(unix)]
        use std::os::unix::fs::MetadataExt;

        let dir = tempfile::tempdir().unwrap();
        let source = dir.path().join("source");
        let destination = dir.path().join("destination");
        fs::write(&source, b"source bytes").unwrap();
        fs::hard_link(&source, &destination).unwrap();

        let refused = transfer(
            &source,
            &destination,
            TransferOperation::LegacyCopyToDirectory,
            false,
        );
        assert_eq!(refused.code, DESTINATION_FILE_EXISTS);
        #[cfg(unix)]
        let source_inode = fs::metadata(&source).unwrap().ino();
        let replaced = transfer(
            &source,
            &destination,
            TransferOperation::LegacyCopyToDirectory,
            true,
        );
        assert_eq!(replaced.code, SUCCESS, "{}", replaced.detail);
        assert_eq!(fs::read(&source).unwrap(), b"source bytes");
        assert_eq!(fs::read(&destination).unwrap(), b"source bytes");
        #[cfg(unix)]
        assert_ne!(fs::metadata(&destination).unwrap().ino(), source_inode);
        fs::write(&destination, b"independent copy").unwrap();
        assert_eq!(fs::read(&source).unwrap(), b"source bytes");
    }

    #[cfg(unix)]
    #[test]
    fn legacy_copy_refuses_a_destination_symlink_to_a_directory() {
        let dir = tempfile::tempdir().unwrap();
        let source = dir.path().join("source");
        let target = dir.path().join("target-directory");
        let destination = dir.path().join("destination-link");
        fs::write(&source, b"source bytes").unwrap();
        fs::create_dir(&target).unwrap();
        std::os::unix::fs::symlink(&target, &destination).unwrap();

        let refused = transfer(
            &source,
            &destination,
            TransferOperation::LegacyCopyToDirectory,
            true,
        );
        assert_eq!(refused.code, DESTINATION_DIR_EXISTS);
        assert!(
            fs::symlink_metadata(&destination)
                .unwrap()
                .file_type()
                .is_symlink()
        );
        assert!(fs::read_dir(&target).unwrap().next().is_none());
    }

    #[cfg(windows)]
    #[test]
    fn rename_only_can_change_case_without_displacing_the_source() {
        let dir = tempfile::tempdir().unwrap();
        let source = dir.path().join("Mixed-File.bin");
        let destination = dir.path().join("mixed-file.bin");
        fs::write(&source, b"source").unwrap();

        let result = transfer(&source, &destination, TransferOperation::Rename, false);
        assert_eq!(result.code, SUCCESS, "{}", result.detail);
        assert!(result.source_removed);
        assert_eq!(fs::read(&destination).unwrap(), b"source");
        let names: Vec<_> = fs::read_dir(dir.path())
            .unwrap()
            .map(|entry| entry.unwrap().file_name().to_string_lossy().into_owned())
            .collect();
        assert!(names.contains(&"mixed-file.bin".to_owned()));
        assert!(!names.contains(&"Mixed-File.bin".to_owned()));
    }

    #[cfg(windows)]
    #[test]
    fn directory_symlink_copy_backup_and_removal_keep_the_link_entry() {
        use std::os::windows::fs::FileTypeExt;
        let dir = tempfile::tempdir().unwrap();
        let target = dir.path().join("target-directory");
        let source = dir.path().join("source-link");
        let destination = dir.path().join("copied-link");
        fs::create_dir(&target).unwrap();
        if std::os::windows::fs::symlink_dir("target-directory", &source).is_err() {
            return; // Windows developer mode or symlink privilege is unavailable.
        }

        let copied = transfer(&source, &destination, TransferOperation::Copy, false);
        assert_eq!(copied.code, SUCCESS, "{}", copied.detail);
        assert!(
            fs::symlink_metadata(&destination)
                .unwrap()
                .file_type()
                .is_symlink_dir()
        );
        assert_eq!(
            fs::read_link(&destination).unwrap(),
            Path::new("target-directory")
        );

        let displaced = backup(&source);
        assert_eq!(displaced.code, SUCCESS, "{}", displaced.detail);
        assert_eq!(restore(&displaced.path, &source).code, SUCCESS);
        remove_entry(&source).unwrap();
        assert!(!entry_exists(&source));
        assert!(target.is_dir());

        // Overwriting a directory link must remove its displaced backup with
        // RemoveDirectory, while leaving the target directory untouched.
        let replacement = dir.path().join("replacement.bin");
        fs::write(&replacement, b"replacement").unwrap();
        let replaced = transfer(&replacement, &destination, TransferOperation::Move, true);
        assert_eq!(replaced.code, SUCCESS, "{}", replaced.detail);
        assert!(replaced.source_removed);
        assert_eq!(fs::read(&destination).unwrap(), b"replacement");
        assert!(target.is_dir());
        assert_eq!(fs::read_dir(dir.path()).unwrap().count(), 2);
    }

    #[test]
    fn move_preserves_source_removed_fact_and_symlink_text() {
        let dir = tempfile::tempdir().unwrap();
        let source = dir.path().join("source-link");
        let destination = dir.path().join("destination-link");
        #[cfg(unix)]
        std::os::unix::fs::symlink("relative-missing-target", &source).unwrap();
        #[cfg(windows)]
        std::os::windows::fs::symlink_file("relative-missing-target", &source).unwrap();
        let moved = transfer(&source, &destination, TransferOperation::Move, false);
        assert_eq!(moved.code, SUCCESS);
        assert!(moved.source_removed);
        assert!(!entry_exists(&source));
        assert_eq!(
            fs::read_link(destination).unwrap(),
            Path::new("relative-missing-target")
        );
    }

    #[test]
    fn rename_only_does_not_copy_on_a_native_failure() {
        let dir = tempfile::tempdir().unwrap();
        let source_dir = dir.path().join("source-dir");
        let other_dir = dir.path().join("other-dir");
        fs::create_dir(&source_dir).unwrap();
        fs::create_dir(&other_dir).unwrap();
        let source = source_dir.join("entry");
        let destination = other_dir.join("entry");
        fs::write(&source, b"source").unwrap();
        fs::write(&destination, b"destination").unwrap();
        let result = transfer(&source, &destination, TransferOperation::Rename, false);
        assert_eq!(result.code, DESTINATION_FILE_EXISTS);
        assert_eq!(fs::read(&source).unwrap(), b"source");
        assert_eq!(fs::read(&destination).unwrap(), b"destination");
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn cross_device_move_falls_back_to_copy_and_remove() {
        use std::os::unix::fs::MetadataExt;

        let source_dir = tempfile::tempdir().unwrap();
        let destination_dir = match tempfile::Builder::new()
            .prefix("qimgv-fileops-")
            .tempdir_in("/dev/shm")
        {
            Ok(directory) => directory,
            Err(_) => return,
        };
        if fs::metadata(source_dir.path()).unwrap().dev()
            == fs::metadata(destination_dir.path()).unwrap().dev()
        {
            return;
        }
        let source = source_dir.path().join("source");
        let destination = destination_dir.path().join("destination");
        fs::write(&source, b"cross-device payload").unwrap();

        let moved = transfer(&source, &destination, TransferOperation::Move, false);
        assert_eq!(moved.code, SUCCESS, "{}", moved.detail);
        assert!(moved.source_removed);
        assert!(!entry_exists(&source));
        assert_eq!(fs::read(&destination).unwrap(), b"cross-device payload");
    }
}
