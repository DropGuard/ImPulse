use super::*;

// --- header probe -----------------------------------------------------------

/// Pure function (thread-safe, does not touch the engine instance): one file
/// open, header-only parse. Parse failures are QIMGV_OK with FMT_UNKNOWN and
/// zero dimensions; only an unreadable file is ERR_IO.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn qimgv_engine_probe(
    path: *const c_char,
    out: *mut QimgvProbeResult,
) -> c_int {
    let attempt = || -> Result<c_int, c_int> {
        if out.is_null() {
            return Err(QIMGV_ERR_INVALID);
        }
        let p = read_path(path)?;
        let info = qimgv_engine::meta::probe(&p).map_err(|e| map_engine_error(&e))?;
        // SAFETY: `out` was checked non-null at the top of this closure; the
        // caller guarantees it is valid and writable for one QimgvProbeResult
        // (a repr(C) struct of c_int fields).
        unsafe { *out = probe_result(info) };
        Ok(QIMGV_OK)
    };
    match catch_unwind(AssertUnwindSafe(attempt)) {
        Ok(Ok(code)) => code,
        Ok(Err(code)) => {
            set_last_error_by_code(code);
            code
        }
        Err(_) => {
            set_last_error("panic in qimgv_engine_probe");
            QIMGV_ERR_PANIC
        }
    }
}

/// Probes bytes already captured by the caller. Unlike `qimgv_engine_probe`,
/// this never opens a path; `data` is borrowed only for this call. A null data
/// pointer is accepted only when `len` is zero. Malformed and unsupported data
/// returns `QIMGV_OK` with `QIMGV_FMT_UNKNOWN` and zero dimensions.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn qimgv_engine_probe_bytes(
    data: *const u8,
    len: usize,
    out: *mut QimgvProbeResult,
) -> c_int {
    let attempt = || -> Result<c_int, c_int> {
        if out.is_null() || (data.is_null() && len != 0) {
            return Err(QIMGV_ERR_INVALID);
        }
        let bytes = if len == 0 {
            &[]
        } else {
            // SAFETY: non-null was checked above; the C caller guarantees a
            // readable span of `len` bytes for the duration of this call.
            unsafe { std::slice::from_raw_parts(data, len) }
        };
        let info = qimgv_engine::meta::probe_bytes(bytes);
        // SAFETY: `out` was checked non-null above and the C caller guarantees
        // it is valid and writable for one QimgvProbeResult.
        unsafe { *out = probe_result(info) };
        Ok(QIMGV_OK)
    };
    match catch_unwind(AssertUnwindSafe(attempt)) {
        Ok(Ok(code)) => code,
        Ok(Err(code)) => {
            set_last_error_by_code(code);
            code
        }
        Err(_) => {
            set_last_error("panic in qimgv_engine_probe_bytes");
            QIMGV_ERR_PANIC
        }
    }
}

fn packed_pixels(width: u32, height: u32, len: usize) -> bool {
    len > 0
        && len <= isize::MAX as usize
        && (width as usize)
            .checked_mul(height as usize)
            .and_then(|pixels| pixels.checked_mul(4))
            == Some(len)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn qimgv_engine_resample(
    src: *const u8,
    src_len: usize,
    width: u32,
    height: u32,
    dst: *mut u8,
    dst_len: usize,
    dst_width: u32,
    dst_height: u32,
) -> c_int {
    let attempt = || {
        if src.is_null()
            || dst.is_null()
            || !packed_pixels(width, height, src_len)
            || !packed_pixels(dst_width, dst_height, dst_len)
        {
            return false;
        }
        // SAFETY: both sizes and non-null pointers were checked above. The caller
        // lends disjoint initialized spans, with exclusive access to dst.
        let (input, output) = unsafe {
            (
                std::slice::from_raw_parts(src, src_len),
                std::slice::from_raw_parts_mut(dst, dst_len),
            )
        };
        qimgv_engine::resample::resize(input, (width, height), output, (dst_width, dst_height))
    };
    match catch_unwind(attempt) {
        Ok(true) => QIMGV_OK,
        Ok(false) => {
            set_last_error_by_code(QIMGV_ERR_INVALID);
            QIMGV_ERR_INVALID
        }
        Err(_) => {
            set_last_error("panic in qimgv_engine_resample");
            QIMGV_ERR_PANIC
        }
    }
}

/// Sharpens one tightly packed, opaque four-channel image in place.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn qimgv_engine_sharpen(
    pixels: *mut u8,
    len: usize,
    width: u32,
    height: u32,
) -> c_int {
    let attempt = || {
        if pixels.is_null() || qimgv_engine::sharpen::required_len(width, height) != Some(len) {
            return false;
        }

        // SAFETY: pointer, dimensions, and exact byte length were checked above.
        // The C caller guarantees that `pixels` is readable and writable for
        // `len` bytes for the duration of this call.
        let pixels = unsafe { std::slice::from_raw_parts_mut(pixels, len) };
        qimgv_engine::sharpen::sharpen(pixels, width, height)
    };
    match catch_unwind(attempt) {
        Ok(true) => QIMGV_OK,
        Ok(false) => {
            set_last_error_by_code(QIMGV_ERR_INVALID);
            QIMGV_ERR_INVALID
        }
        Err(_) => {
            set_last_error("panic in qimgv_engine_sharpen");
            QIMGV_ERR_PANIC
        }
    }
}

// --- PNG text metadata -----------------------------------------------------

/// Walk PNG metadata chunks through IDAT/IEND and report readable tEXt,
/// zTXt and iTXt values. Malformed chunks are deliberately treated as an
/// absent key. The callback borrows both byte slices only for its duration.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn qimgv_png_text_keys(
    path: *const c_char,
    callback: Option<QimgvPngTextFn>,
    user: *mut c_void,
) -> c_int {
    if path.is_null() {
        set_last_error("invalid argument");
        return QIMGV_ERR_INVALID;
    }
    let Some(callback) = callback else {
        set_last_error("invalid argument");
        return QIMGV_ERR_INVALID;
    };
    let result = catch_unwind(AssertUnwindSafe(|| {
        let path = read_path(path)?;
        qimgv_engine::png_text::read_text(&path, |key, value| {
            callback(user, key.as_ptr(), key.len(), value.as_ptr(), value.len());
        })
        .map_err(|_| QIMGV_ERR_IO)
    }));
    match result {
        Ok(Ok(())) => QIMGV_OK,
        Ok(Err(code)) => {
            set_last_error_by_code(code);
            code
        }
        Err(_) => {
            set_last_error("panic in qimgv_png_text_keys");
            QIMGV_ERR_PANIC
        }
    }
}
