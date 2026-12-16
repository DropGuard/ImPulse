#![no_main]

use libfuzzer_sys::fuzz_target;
use qimgv_engine_ffi::{
    QIMGV_ERR_INVALID, QIMGV_ERR_PANIC, QIMGV_OK, QIMGV_PNG_OUTPUT_BGRA32, QIMGV_PNG_OUTPUT_GRAY8,
    QIMGV_PNG_OUTPUT_INDEXED8, QimgvPngDecodeResult, qimgv_png_decode_direct,
    qimgv_png_decode_result_free,
};

const MAX_PIXELS: u64 = 1 << 18;
const MAX_OUTPUT_BYTES: usize = 1 << 22;
const PNG_SIGNATURE: &[u8; 8] = b"\x89PNG\r\n\x1a\n";

struct Header {
    width: usize,
    height: usize,
    bit_depth: u8,
    color_type: u8,
}

fn read_u32(encoded: &[u8], offset: usize) -> Option<u32> {
    let bytes: [u8; 4] = encoded.get(offset..offset + 4)?.try_into().ok()?;
    Some(u32::from_be_bytes(bytes))
}

fn parse_header(encoded: &[u8]) -> Option<Header> {
    if encoded.len() < 29
        || &encoded[..8] != PNG_SIGNATURE
        || &encoded[12..16] != b"IHDR"
        || read_u32(encoded, 8)? != 13
    {
        return None;
    }
    let width = read_u32(encoded, 16)? as usize;
    let height = read_u32(encoded, 20)? as usize;
    if width == 0 || height == 0 {
        return None;
    }
    Some(Header {
        width,
        height,
        bit_depth: encoded[24],
        color_type: encoded[25],
    })
}

fn empty_result() -> QimgvPngDecodeResult {
    QimgvPngDecodeResult {
        width: 0,
        height: 0,
        dots_per_meter_x: 0,
        dots_per_meter_y: 0,
        srgb: 0,
        has_alpha: 0,
        indexed: 0,
        palette: std::ptr::null_mut(),
        palette_len: 0,
        transparency: std::ptr::null_mut(),
        transparency_len: 0,
        icc_profile: std::ptr::null_mut(),
        icc_profile_len: 0,
    }
}

fuzz_target!(|data: &[u8]| {
    if data.len() > (1 << 20) {
        return;
    }
    let mut result = empty_result();
    let Some(header) = parse_header(data) else {
        let mut dummy = [0_u8; 1];
        // SAFETY: data and dummy are valid for their slice lengths; stride 0
        // makes the decoder reject every non-zero-width image before writing.
        let status = unsafe {
            qimgv_png_decode_direct(
                data.as_ptr(),
                data.len(),
                dummy.as_mut_ptr(),
                0,
                QIMGV_PNG_OUTPUT_BGRA32,
                &mut result,
                None,
                std::ptr::null_mut(),
            )
        };
        assert!(matches!(status, QIMGV_OK | QIMGV_ERR_INVALID));
        // SAFETY: result is zeroed or was filled by the decoder above.
        unsafe { qimgv_png_decode_result_free(&mut result) };
        return;
    };

    let pixels = (header.width as u64).checked_mul(header.height as u64);
    if pixels.is_none_or(|count| count > MAX_PIXELS) {
        let mut dummy = [0_u8; 1];
        // SAFETY: the dummy output is non-null and stride 0 cannot cover any
        // non-empty row, so the decoder rejects before touching memory.
        let status = unsafe {
            qimgv_png_decode_direct(
                data.as_ptr(),
                data.len(),
                dummy.as_mut_ptr(),
                0,
                QIMGV_PNG_OUTPUT_BGRA32,
                &mut result,
                None,
                std::ptr::null_mut(),
            )
        };
        assert!(matches!(status, QIMGV_OK | QIMGV_ERR_INVALID));
        // SAFETY: result is zeroed or was filled by the decoder above.
        unsafe { qimgv_png_decode_result_free(&mut result) };
        return;
    }

    let layout = if header.color_type == 3 {
        QIMGV_PNG_OUTPUT_INDEXED8
    } else if header.color_type == 0 && header.bit_depth == 8 {
        QIMGV_PNG_OUTPUT_GRAY8
    } else {
        QIMGV_PNG_OUTPUT_BGRA32
    };
    let bytes_per_pixel = if layout == QIMGV_PNG_OUTPUT_BGRA32 {
        4
    } else {
        1
    };
    let Some(row_bytes) = header.width.checked_mul(bytes_per_pixel) else {
        return;
    };
    let padding = usize::from(data.get(29).copied().unwrap_or(0) % 8);
    let Some(stride) = row_bytes.checked_add(padding) else {
        return;
    };
    let Some(total) = stride.checked_mul(header.height) else {
        return;
    };
    if row_bytes == 0 || total > MAX_OUTPUT_BYTES {
        return;
    }

    let mut output = vec![0xA5_u8; total];
    // SAFETY: data, output and result are valid for the entire synchronous
    // call; output was allocated for stride * height bytes.
    let status = unsafe {
        qimgv_png_decode_direct(
            data.as_ptr(),
            data.len(),
            output.as_mut_ptr(),
            stride,
            layout,
            &mut result,
            None,
            std::ptr::null_mut(),
        )
    };
    match status {
        QIMGV_OK => {
            assert_eq!(result.width as usize, header.width);
            assert_eq!(result.height as usize, header.height);
            match layout {
                QIMGV_PNG_OUTPUT_INDEXED8 => assert_ne!(result.indexed, 0),
                QIMGV_PNG_OUTPUT_GRAY8 => {
                    assert_eq!(result.indexed, 0);
                    assert_eq!(result.has_alpha, 0);
                }
                QIMGV_PNG_OUTPUT_BGRA32 => assert_eq!(result.indexed, 0),
                _ => unreachable!(),
            }
            for row in output.chunks_exact(stride) {
                assert!(
                    row[row_bytes..].iter().all(|&byte| byte == 0xA5),
                    "decoder wrote into row padding"
                );
            }
        }
        QIMGV_ERR_INVALID => {}
        QIMGV_ERR_PANIC => panic!("PNG decoder panicked instead of returning an error"),
        other => panic!("unexpected PNG decoder status {other}"),
    }
    // SAFETY: result is zeroed or was filled exactly once by the decoder.
    unsafe { qimgv_png_decode_result_free(&mut result) };
});
