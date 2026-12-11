use super::*;

pub const QIMGV_FILE_DISPLACE_RENAME_NO_REPLACE: c_int = 0;
pub const QIMGV_FILE_DISPLACE_BACKUP: c_int = 1;
pub const QIMGV_FILE_DISPLACE_RESTORE: c_int = 2;
pub const QIMGV_FILE_TRANSFER_COPY: c_int = 0;
pub const QIMGV_FILE_TRANSFER_MOVE: c_int = 1;
pub const QIMGV_FILE_TRANSFER_RENAME: c_int = 2;
pub const QIMGV_FILE_TRANSFER_LEGACY_COPY_REMOVE_MOVE: c_int = 3;
pub const QIMGV_FILE_TRANSFER_LEGACY_COPY_TO_DIRECTORY: c_int = 4;

const _: () = {
    assert!(QIMGV_FILE_RESULT_SUCCESS == qimgv_engine::file_ops::SUCCESS);
    assert!(
        QIMGV_FILE_RESULT_DESTINATION_FILE_EXISTS
            == qimgv_engine::file_ops::DESTINATION_FILE_EXISTS
    );
    assert!(
        QIMGV_FILE_RESULT_DESTINATION_DIR_EXISTS == qimgv_engine::file_ops::DESTINATION_DIR_EXISTS
    );
    assert!(QIMGV_FILE_RESULT_SOURCE_NOT_WRITABLE == qimgv_engine::file_ops::SOURCE_NOT_WRITABLE);
    assert!(
        QIMGV_FILE_RESULT_DESTINATION_NOT_WRITABLE
            == qimgv_engine::file_ops::DESTINATION_NOT_WRITABLE
    );
    assert!(
        QIMGV_FILE_RESULT_SOURCE_DOES_NOT_EXIST == qimgv_engine::file_ops::SOURCE_DOES_NOT_EXIST
    );
    assert!(
        QIMGV_FILE_RESULT_DESTINATION_DOES_NOT_EXIST
            == qimgv_engine::file_ops::DESTINATION_DOES_NOT_EXIST
    );
    assert!(QIMGV_FILE_RESULT_DIRECTORY_NOT_EMPTY == qimgv_engine::file_ops::DIRECTORY_NOT_EMPTY);
    assert!(QIMGV_FILE_RESULT_NOTHING_TO_DO == qimgv_engine::file_ops::NOTHING_TO_DO);
    assert!(QIMGV_FILE_RESULT_SOURCE_NOT_REMOVED == qimgv_engine::file_ops::SOURCE_NOT_REMOVED);
    assert!(QIMGV_FILE_RESULT_OTHER_ERROR == qimgv_engine::file_ops::OTHER_ERROR);
    assert!(
        QIMGV_FILE_DISPLACE_RENAME_NO_REPLACE
            == qimgv_engine::file_ops::DisplaceOperation::RenameNoReplace as c_int
    );
    assert!(
        QIMGV_FILE_DISPLACE_BACKUP == qimgv_engine::file_ops::DisplaceOperation::Backup as c_int
    );
    assert!(
        QIMGV_FILE_DISPLACE_RESTORE == qimgv_engine::file_ops::DisplaceOperation::Restore as c_int
    );
    assert!(QIMGV_FILE_TRANSFER_COPY == qimgv_engine::file_ops::TransferOperation::Copy as c_int);
    assert!(QIMGV_FILE_TRANSFER_MOVE == qimgv_engine::file_ops::TransferOperation::Move as c_int);
    assert!(
        QIMGV_FILE_TRANSFER_RENAME == qimgv_engine::file_ops::TransferOperation::Rename as c_int
    );
    assert!(
        QIMGV_FILE_TRANSFER_LEGACY_COPY_REMOVE_MOVE
            == qimgv_engine::file_ops::TransferOperation::LegacyCopyRemoveMove as c_int
    );
    assert!(
        QIMGV_FILE_TRANSFER_LEGACY_COPY_TO_DIRECTORY
            == qimgv_engine::file_ops::TransferOperation::LegacyCopyToDirectory as c_int
    );
};

/// The callback receives a synchronous borrowed result. It must not unwind.
pub type QimgvFileResultFn = extern "C" fn(
    user: *mut c_void,
    code: c_int,
    native_error: c_int,
    detail: *const u8,
    detail_len: usize,
    path: *const u8,
    path_len: usize,
    source_removed: c_int,
);

fn publish_file_result(
    callback: QimgvFileResultFn,
    user: *mut c_void,
    result: qimgv_engine::file_ops::Outcome,
) {
    let path = result.path.to_string_lossy();
    callback(
        user,
        result.code,
        result.native_error,
        result.detail.as_ptr(),
        result.detail.len(),
        path.as_ptr(),
        path.len(),
        result.source_removed as c_int,
    );
}

/// Native displacement selected by `DisplaceOperation`. All result strings
/// are borrowed only during the callback; no transaction is repeated to resize
/// a result buffer. Stateless and callable from worker threads.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn qimgv_file_displace(
    operation: c_int,
    source: *const c_char,
    destination: *const c_char,
    callback: Option<QimgvFileResultFn>,
    user: *mut c_void,
) -> c_int {
    let attempt = || -> Result<(), c_int> {
        let callback = callback.ok_or(QIMGV_ERR_INVALID)?;
        let source = read_path(source)?;
        let operation = qimgv_engine::file_ops::DisplaceOperation::try_from(operation);
        let destination = if matches!(
            operation,
            Ok(qimgv_engine::file_ops::DisplaceOperation::Backup)
        ) {
            PathBuf::new()
        } else {
            read_path(destination)?
        };
        let operation = operation.map_err(|_| QIMGV_ERR_INVALID)?;
        let result = match operation {
            qimgv_engine::file_ops::DisplaceOperation::RenameNoReplace => {
                qimgv_engine::file_ops::rename_no_replace(&source, &destination)
            }
            qimgv_engine::file_ops::DisplaceOperation::Backup => {
                qimgv_engine::file_ops::backup(&source)
            }
            qimgv_engine::file_ops::DisplaceOperation::Restore => {
                qimgv_engine::file_ops::restore(&source, &destination)
            }
        };
        publish_file_result(callback, user, result);
        Ok(())
    };
    match catch_unwind(AssertUnwindSafe(attempt)) {
        Ok(Ok(())) => QIMGV_OK,
        Ok(Err(code)) => {
            set_last_error_by_code(code);
            code
        }
        Err(_) => {
            set_last_error("panic in qimgv_file_displace");
            QIMGV_ERR_PANIC
        }
    }
}

/// Performs one file/symlink transaction selected by `TransferOperation`.
/// Directory copy/move planning remains with the caller; native directory
/// rename is supported.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn qimgv_file_transfer(
    source: *const c_char,
    destination: *const c_char,
    operation: c_int,
    overwrite: c_int,
    callback: Option<QimgvFileResultFn>,
    user: *mut c_void,
) -> c_int {
    let attempt = || -> Result<(), c_int> {
        let callback = callback.ok_or(QIMGV_ERR_INVALID)?;
        let operation = qimgv_engine::file_ops::TransferOperation::try_from(operation)
            .map_err(|_| QIMGV_ERR_INVALID)?;
        let source = read_path(source)?;
        let destination = read_path(destination)?;
        let result =
            qimgv_engine::file_ops::transfer(&source, &destination, operation, overwrite != 0);
        publish_file_result(callback, user, result);
        Ok(())
    };
    match catch_unwind(AssertUnwindSafe(attempt)) {
        Ok(Ok(())) => QIMGV_OK,
        Ok(Err(code)) => {
            set_last_error_by_code(code);
            code
        }
        Err(_) => {
            set_last_error("panic in qimgv_file_transfer");
            QIMGV_ERR_PANIC
        }
    }
}

/// Restore timestamps on the entry itself (including links and directories).
/// Values are signed milliseconds since the Unix epoch; strings are borrowed
/// only during the callback, as for the other file primitives.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn qimgv_file_restore_timestamps(
    path: *const c_char,
    modified_ms: i64,
    accessed_ms: i64,
    callback: Option<QimgvFileResultFn>,
    user: *mut c_void,
) -> c_int {
    let attempt = || -> Result<(), c_int> {
        let callback = callback.ok_or(QIMGV_ERR_INVALID)?;
        let path = read_path(path)?;
        publish_file_result(
            callback,
            user,
            qimgv_engine::file_ops::restore_entry_timestamps(&path, modified_ms, accessed_ms),
        );
        Ok(())
    };
    match catch_unwind(AssertUnwindSafe(attempt)) {
        Ok(Ok(())) => QIMGV_OK,
        Ok(Err(code)) => {
            set_last_error_by_code(code);
            code
        }
        Err(_) => {
            set_last_error("panic in qimgv_file_restore_timestamps");
            QIMGV_ERR_PANIC
        }
    }
}
