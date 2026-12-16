#![allow(clippy::chunks_exact_to_as_chunks)]

use super::*;
use png::{ColorType, Decoder, Info, Transformations, Unit};
use std::io::{BufRead, Cursor, Seek};

const PNG_SIGNATURE: &[u8; 8] = b"\x89PNG\r\n\x1a\n";
const DEFAULT_DOTS_PER_METER: u32 = 3937;

#[derive(Clone, Copy, PartialEq, Eq)]
enum OutputLayout {
    Bgra32,
    Gray8,
    Indexed8,
}

impl OutputLayout {
    fn from_code(code: c_int) -> Option<Self> {
        match code {
            QIMGV_PNG_OUTPUT_BGRA32 => Some(Self::Bgra32),
            QIMGV_PNG_OUTPUT_GRAY8 => Some(Self::Gray8),
            QIMGV_PNG_OUTPUT_INDEXED8 => Some(Self::Indexed8),
            _ => None,
        }
    }

    fn bytes_per_pixel(self) -> usize {
        match self {
            Self::Bgra32 => 4,
            Self::Gray8 | Self::Indexed8 => 1,
        }
    }
}

struct PngHeader {
    width: u32,
    height: u32,
    indexed: bool,
}

fn parse_png_header(encoded: &[u8]) -> Result<PngHeader, String> {
    let header = encoded.get(..29).ok_or("PNG header is truncated")?;
    if &header[..8] != PNG_SIGNATURE || &header[12..16] != b"IHDR" {
        return Err("missing PNG IHDR chunk".to_owned());
    }
    let chunk_len = u32::from_be_bytes([header[8], header[9], header[10], header[11]]);
    if chunk_len != 13 {
        return Err("invalid PNG IHDR length".to_owned());
    }
    let width = u32::from_be_bytes([header[16], header[17], header[18], header[19]]);
    let height = u32::from_be_bytes([header[20], header[21], header[22], header[23]]);
    if width == 0 || height == 0 {
        return Err("invalid PNG dimensions".to_owned());
    }
    Ok(PngHeader {
        width,
        height,
        indexed: header[25] == 3,
    })
}

struct DecodedPng {
    width: u32,
    height: u32,
    dots_per_meter_x: u32,
    dots_per_meter_y: u32,
    srgb: bool,
    has_alpha: bool,
    indexed: bool,
    palette: Vec<u8>,
    transparency: Vec<u8>,
    profile: Vec<u8>,
}

fn decode_png_image(
    encoded: &[u8],
    header: &PngHeader,
    destination: &mut [u8],
    output_stride: usize,
    layout: OutputLayout,
    text_callback: Option<QimgvPngTextFn>,
    text_user: *mut c_void,
) -> Result<DecodedPng, String> {
    let mut decoder = Decoder::new(Cursor::new(encoded));
    decoder.set_transformations(if header.indexed {
        Transformations::IDENTITY
    } else {
        Transformations::EXPAND | Transformations::STRIP_16
    });
    let mut reader = decoder.read_info().map_err(|error| error.to_string())?;
    let info = reader.info();
    let indexed = info.color_type == ColorType::Indexed;
    let width = info.width as usize;
    let height = info.height as usize;
    if indexed != (layout == OutputLayout::Indexed8) {
        return Err("PNG color type does not match output format".to_owned());
    }
    let row_bytes = width
        .checked_mul(layout.bytes_per_pixel())
        .ok_or("PNG dimensions overflow")?;
    let required_len = output_stride
        .checked_mul(height)
        .filter(|len| *len <= isize::MAX as usize)
        .ok_or("PNG dimensions overflow")?;
    if width != header.width as usize || height != header.height as usize {
        return Err("PNG dimensions changed after header".to_owned());
    }
    if output_stride < row_bytes || required_len == 0 || destination.len() < required_len {
        return Err("QImage output buffer is too small".to_owned());
    }
    let dims = info.pixel_dims.filter(|dims| dims.unit == Unit::Meter);
    let (dots_per_meter_x, dots_per_meter_y) = dims
        .map_or((DEFAULT_DOTS_PER_METER, DEFAULT_DOTS_PER_METER), |dims| {
            (dims.xppu, dims.yppu)
        });
    let srgb = info.srgb.is_some();
    let profile = info
        .icc_profile
        .as_ref()
        .map(|p| p.to_vec())
        .unwrap_or_default();
    let palette = info
        .palette
        .as_ref()
        .map(|p| p.to_vec())
        .unwrap_or_default();
    let transparency = info.trns.as_ref().map(|t| t.to_vec()).unwrap_or_default();
    let has_alpha = matches!(
        reader.output_color_type().0,
        ColorType::GrayscaleAlpha | ColorType::Rgba
    ) || info.trns.is_some();
    let color = reader.output_color_type();
    match layout {
        OutputLayout::Indexed8 => {}
        OutputLayout::Gray8 => {
            if color.0 != ColorType::Grayscale || color.1 != png::BitDepth::Eight {
                return Err("PNG is not 8-bit opaque grayscale".to_owned());
            }
        }
        OutputLayout::Bgra32 => {
            if color.1 != png::BitDepth::Eight {
                return Err("unsupported transformed PNG bit depth".to_owned());
            }
        }
    }
    if indexed {
        decode_indexed_frame(
            &mut reader,
            color.1,
            destination,
            output_stride,
            width,
            height,
        )?;
    } else if info.interlaced {
        decode_interlaced_frame(
            &mut reader,
            color.0,
            layout,
            destination,
            output_stride,
            width,
            height,
        )?;
    } else {
        decode_rows(
            &mut reader,
            color.0,
            layout,
            destination,
            output_stride,
            row_bytes,
            height,
        )?;
    }
    emit_text(reader.info(), text_callback, text_user);
    Ok(DecodedPng {
        width: width as u32,
        height: height as u32,
        dots_per_meter_x,
        dots_per_meter_y,
        srgb,
        has_alpha,
        indexed,
        palette,
        transparency,
        profile,
    })
}

fn decode_rows<R: BufRead + Seek>(
    reader: &mut png::Reader<R>,
    color: ColorType,
    layout: OutputLayout,
    destination: &mut [u8],
    output_stride: usize,
    row_bytes: usize,
    height: usize,
) -> Result<(), String> {
    for row_index in 0..height {
        let row = reader
            .next_row()
            .map_err(|error| error.to_string())?
            .ok_or("unexpected PNG row count")?;
        let start = row_index * output_stride;
        let dst = destination
            .get_mut(start..start + row_bytes)
            .ok_or("QImage output buffer is too small")?;
        convert_row(color, layout, row.data(), dst)?;
    }
    if reader
        .next_row()
        .map_err(|error| error.to_string())?
        .is_some()
    {
        return Err("unexpected PNG row count".to_owned());
    }
    Ok(())
}

fn decode_interlaced_frame<R: BufRead + Seek>(
    reader: &mut png::Reader<R>,
    color: ColorType,
    layout: OutputLayout,
    destination: &mut [u8],
    output_stride: usize,
    width: usize,
    height: usize,
) -> Result<(), String> {
    let mut decoded = vec![
        0u8;
        reader
            .output_buffer_size()
            .ok_or("invalid PNG output size")?
    ];
    let frame = reader
        .next_frame(&mut decoded)
        .map_err(|error| error.to_string())?;
    if frame.width as usize != width || frame.height as usize != height {
        return Err("unexpected PNG dimensions".to_owned());
    }
    let channels = color.samples();
    let row_source = width
        .checked_mul(channels)
        .ok_or("PNG dimensions overflow")?;
    let row_bytes = width
        .checked_mul(layout.bytes_per_pixel())
        .ok_or("PNG dimensions overflow")?;
    let pixels = decoded
        .get(..frame.buffer_size())
        .ok_or("invalid PNG output size")?;
    let line_size = frame.line_size;
    if line_size < row_source {
        return Err("unexpected PNG row layout".to_owned());
    }
    for row_index in 0..height {
        let start = row_index * line_size;
        let src = pixels
            .get(start..start + row_source)
            .ok_or("unexpected PNG row count")?;
        let out_start = row_index * output_stride;
        let dst = destination
            .get_mut(out_start..out_start + row_bytes)
            .ok_or("QImage output buffer is too small")?;
        convert_row(color, layout, src, dst)?;
    }
    Ok(())
}

fn decode_indexed_frame<R: BufRead + Seek>(
    reader: &mut png::Reader<R>,
    bit_depth: png::BitDepth,
    destination: &mut [u8],
    output_stride: usize,
    width: usize,
    height: usize,
) -> Result<(), String> {
    let bits = bit_depth as usize;
    if !matches!(bits, 1 | 2 | 4 | 8) {
        return Err("unsupported indexed PNG bit depth".to_owned());
    }
    let mut decoded = vec![
        0u8;
        reader
            .output_buffer_size()
            .ok_or("invalid PNG output size")?
    ];
    let frame = reader
        .next_frame(&mut decoded)
        .map_err(|error| error.to_string())?;
    if frame.width as usize != width || frame.height as usize != height {
        return Err("unexpected PNG dimensions".to_owned());
    }
    let row_source = width
        .checked_mul(bits)
        .ok_or("PNG dimensions overflow")?
        .div_ceil(8);
    let line_size = frame.line_size;
    if line_size < row_source {
        return Err("unexpected PNG row layout".to_owned());
    }
    let pixels = decoded
        .get(..frame.buffer_size())
        .ok_or("invalid PNG output size")?;
    for row_index in 0..height {
        let start = row_index * line_size;
        let source = pixels
            .get(start..start + row_source)
            .ok_or("unexpected PNG row count")?;
        let out_start = row_index * output_stride;
        let target = destination
            .get_mut(out_start..out_start + width)
            .ok_or("QImage output buffer is too small")?;
        unpack_indices(source, bits, target)?;
    }
    Ok(())
}

fn unpack_indices(source: &[u8], bits: usize, target: &mut [u8]) -> Result<(), String> {
    if bits == 8 {
        let row = source
            .get(..target.len())
            .ok_or("indexed PNG row is truncated")?;
        target.copy_from_slice(row);
        return Ok(());
    }
    let mask = (1u8 << bits) - 1;
    for (x, pixel) in target.iter_mut().enumerate() {
        let bit_offset = x * bits;
        let byte = source
            .get(bit_offset / 8)
            .ok_or("indexed PNG row is truncated")?;
        let shift = 8 - bits - bit_offset % 8;
        *pixel = (byte >> shift) & mask;
    }
    Ok(())
}

fn emit_text(info: &Info<'_>, callback: Option<QimgvPngTextFn>, user: *mut c_void) {
    let Some(callback) = callback else {
        return;
    };
    let emit = |keyword: &str, text: &str| {
        callback(
            user,
            keyword.as_ptr(),
            keyword.len(),
            text.as_ptr(),
            text.len(),
        );
    };
    for chunk in &info.uncompressed_latin1_text {
        emit(&chunk.keyword, &chunk.text);
    }
    for chunk in &info.compressed_latin1_text {
        if let Ok(text) = chunk.get_text() {
            emit(&chunk.keyword, &text);
        }
    }
    for chunk in &info.utf8_text {
        if let Ok(text) = chunk.get_text() {
            emit(&chunk.keyword, &text);
        }
    }
}

fn convert_row(
    color: ColorType,
    layout: OutputLayout,
    source: &[u8],
    destination: &mut [u8],
) -> Result<(), String> {
    match layout {
        OutputLayout::Gray8 => {
            let source = source
                .get(..destination.len())
                .ok_or("PNG row is truncated")?;
            if color != ColorType::Grayscale {
                return Err("PNG row is not grayscale".to_owned());
            }
            destination.copy_from_slice(source);
        }
        OutputLayout::Bgra32 => {
            let pixels = destination.chunks_exact_mut(4);
            let count = pixels.len();
            let needed = count
                .checked_mul(color.samples())
                .ok_or("PNG dimensions overflow")?;
            let source = source.get(..needed).ok_or("PNG row is truncated")?;
            match color {
                ColorType::Grayscale => {
                    for (pixel, gray) in pixels.zip(source) {
                        pixel.copy_from_slice(&[*gray, *gray, *gray, 255]);
                    }
                }
                ColorType::Rgb => {
                    for (pixel, rgb) in pixels.zip(source.chunks_exact(3)) {
                        pixel.copy_from_slice(&[rgb[2], rgb[1], rgb[0], 255]);
                    }
                }
                ColorType::GrayscaleAlpha => {
                    for (pixel, gray_alpha) in pixels.zip(source.chunks_exact(2)) {
                        pixel.copy_from_slice(&[
                            gray_alpha[0],
                            gray_alpha[0],
                            gray_alpha[0],
                            gray_alpha[1],
                        ]);
                    }
                }
                ColorType::Rgba => {
                    for (pixel, rgba) in pixels.zip(source.chunks_exact(4)) {
                        pixel.copy_from_slice(&[rgba[2], rgba[1], rgba[0], rgba[3]]);
                    }
                }
                ColorType::Indexed => return Err("PNG row is not expanded".to_owned()),
            }
        }
        OutputLayout::Indexed8 => return Err("indexed rows require palette unpacking".to_owned()),
    }
    Ok(())
}

fn ffi_bytes(bytes: Vec<u8>) -> (*mut u8, usize) {
    let len = bytes.len();
    let boxed = bytes.into_boxed_slice();
    (Box::into_raw(boxed) as *mut u8, len)
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn qimgv_png_decode_direct(
    data: *const u8,
    len: usize,
    output: *mut u8,
    output_stride: usize,
    output_format: c_int,
    result: *mut QimgvPngDecodeResult,
    text_callback: Option<QimgvPngTextFn>,
    text_user: *mut c_void,
) -> c_int {
    let attempt = || -> Result<(), String> {
        if data.is_null() || output.is_null() || result.is_null() {
            return Err("invalid PNG decode argument".to_owned());
        }
        let layout = OutputLayout::from_code(output_format).ok_or("invalid PNG output format")?;
        // SAFETY: C++ lends the encoded bytes for this synchronous call.
        let encoded = unsafe { std::slice::from_raw_parts(data, len) };
        let header = parse_png_header(encoded)?;
        if header.indexed != (layout == OutputLayout::Indexed8) {
            return Err("PNG output format does not match image".to_owned());
        }
        let row_bytes = (header.width as usize)
            .checked_mul(layout.bytes_per_pixel())
            .ok_or("PNG dimensions overflow")?;
        if output_stride < row_bytes {
            return Err("QImage output buffer is too small".to_owned());
        }
        let output_len = output_stride
            .checked_mul(header.height as usize)
            .filter(|value| *value <= isize::MAX as usize && *value != 0)
            .ok_or("PNG dimensions overflow")?;
        // SAFETY: length was checked and C++ lends exclusive writable storage.
        let destination = unsafe { std::slice::from_raw_parts_mut(output, output_len) };
        let decoded = decode_png_image(
            encoded,
            &header,
            destination,
            output_stride,
            layout,
            text_callback,
            text_user,
        )?;
        let DecodedPng {
            width: decoded_width,
            height: decoded_height,
            dots_per_meter_x: dpm_x,
            dots_per_meter_y: dpm_y,
            srgb: is_srgb,
            has_alpha: alpha,
            indexed: is_indexed,
            palette: decoded_palette,
            transparency: decoded_transparency,
            profile: decoded_profile,
        } = decoded;
        let (palette_ptr, palette_bytes) = ffi_bytes(decoded_palette);
        let (transparency_ptr, transparency_bytes) = ffi_bytes(decoded_transparency);
        let (profile_ptr, profile_bytes) = ffi_bytes(decoded_profile);
        // SAFETY: result was checked non-null at the top of this closure; the
        // caller guarantees it is valid and writable for one result struct.
        unsafe {
            *result = QimgvPngDecodeResult {
                width: decoded_width,
                height: decoded_height,
                dots_per_meter_x: dpm_x,
                dots_per_meter_y: dpm_y,
                srgb: c_int::from(is_srgb),
                has_alpha: c_int::from(alpha),
                indexed: c_int::from(is_indexed),
                palette: palette_ptr,
                palette_len: palette_bytes,
                transparency: transparency_ptr,
                transparency_len: transparency_bytes,
                icc_profile: profile_ptr,
                icc_profile_len: profile_bytes,
            };
        }
        Ok(())
    };
    match catch_unwind(AssertUnwindSafe(attempt)) {
        Ok(Ok(())) => QIMGV_OK,
        Ok(Err(error)) => {
            set_last_error(&error);
            QIMGV_ERR_INVALID
        }
        Err(_) => {
            set_last_error("panic in qimgv_png_decode_direct");
            QIMGV_ERR_PANIC
        }
    }
}

unsafe fn free_bytes(data: *mut u8, len: usize) {
    if data.is_null() || len == 0 {
        return;
    }
    let slice = std::ptr::slice_from_raw_parts_mut(data, len); /* SAFETY: exact allocation returned by decoder */
    unsafe {
        drop(Box::from_raw(slice));
    }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn qimgv_png_decode_result_free(result: *mut QimgvPngDecodeResult) {
    if result.is_null() {
        return;
    }
    // SAFETY: result is a caller-provided writable C struct; zero is valid for
    // its integer and nullable pointer fields.
    let result = unsafe { &mut *result };
    // SAFETY: each pointer came from ffi_bytes in this decoder and is freed once.
    unsafe {
        free_bytes(result.palette, result.palette_len);
        free_bytes(result.transparency, result.transparency_len);
        free_bytes(result.icc_profile, result.icc_profile_len);
        std::ptr::write(result, std::mem::zeroed());
    }
}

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
