use png::{ColorType, Decoder, Transformations, Unit};
use sha2::{Digest, Sha256};
use std::io::Cursor;
use zune_core::{bytestream::ZCursor, options::DecoderOptions, result::DecodingResult};
use zune_png::PngDecoder;

pub struct Pixels {
    pub width: usize,
    pub height: usize,
    pub channels: usize,
    pub bit_depth: usize,
    pub bytes: Vec<u8>,
    pub dots_per_meter_x: Option<u32>,
    pub dots_per_meter_y: Option<u32>,
    pub srgb: bool,
    pub icc_profile: Vec<u8>,
}

pub fn to_qimage_layout(decoded: Pixels) -> Pixels {
    let channels = decoded.channels;
    if !(1..=4).contains(&channels) {
        return decoded;
    }
    let bytes = decoded.bytes;
    let pixels = decoded.width * decoded.height;
    let mut expanded = Vec::with_capacity(pixels * 4);
    match channels {
        1 => {
            for gray in bytes {
                expanded.extend_from_slice(&[gray, gray, gray, 255]);
            }
        }
        2 => {
            let (gray_alpha, _) = bytes.as_chunks::<2>();
            for gray_alpha in gray_alpha {
                let gray = gray_alpha[0];
                let alpha = gray_alpha[1];
                let premultiplied = ((u16::from(gray) * u16::from(alpha) + 127) / 255) as u8;
                expanded.extend_from_slice(&[premultiplied, premultiplied, premultiplied, alpha]);
            }
        }
        3 => {
            let (rgb, _) = bytes.as_chunks::<3>();
            for rgb in rgb {
                expanded.extend_from_slice(&[rgb[2], rgb[1], rgb[0], 255]);
            }
        }
        4 => {
            let (rgba, _) = bytes.as_chunks::<4>();
            for rgba in rgba {
                let alpha = u16::from(rgba[3]);
                let blue = ((u16::from(rgba[2]) * alpha + 127) / 255) as u8;
                let green = ((u16::from(rgba[1]) * alpha + 127) / 255) as u8;
                let red = ((u16::from(rgba[0]) * alpha + 127) / 255) as u8;
                expanded.extend_from_slice(&[blue, green, red, rgba[3]]);
            }
        }
        _ => unreachable!(),
    }
    Pixels {
        width: decoded.width,
        height: decoded.height,
        channels: 4,
        bit_depth: 8,
        bytes: expanded,
        dots_per_meter_x: decoded.dots_per_meter_x,
        dots_per_meter_y: decoded.dots_per_meter_y,
        srgb: decoded.srgb,
        icc_profile: decoded.icc_profile,
    }
}

pub fn digest(bytes: &[u8]) -> String {
    let mut hasher = Sha256::new();
    hasher.update(bytes);
    format!("{:x}", hasher.finalize())
}

fn premultiply(channel: u8, alpha: u8) -> u8 {
    let product = u16::from(channel) * u16::from(alpha);
    ((product + ((product >> 8) & 0xff) + 0x80) >> 8) as u8
}

pub fn decode_png(bytes: &[u8]) -> Result<Pixels, String> {
    let mut decoder = Decoder::new(Cursor::new(bytes));
    decoder.set_transformations(Transformations::EXPAND);
    let mut reader = decoder.read_info().map_err(|error| error.to_string())?;
    let output_size = reader.output_buffer_size().ok_or("missing output size")?;
    let metadata = reader.info();
    let dots_per_meter_x = metadata
        .pixel_dims
        .filter(|dims| dims.unit == Unit::Meter)
        .map(|dims| dims.xppu);
    let dots_per_meter_y = metadata
        .pixel_dims
        .filter(|dims| dims.unit == Unit::Meter)
        .map(|dims| dims.yppu);
    let srgb = metadata.srgb.is_some();
    let icc_profile = metadata
        .icc_profile
        .as_ref()
        .map(|profile| profile.to_vec())
        .unwrap_or_default();
    let mut pixels = vec![0; output_size];
    let info = reader
        .next_frame(&mut pixels)
        .map_err(|error| error.to_string())?;
    pixels.truncate(info.buffer_size());
    Ok(Pixels {
        width: info.width as usize,
        height: info.height as usize,
        channels: match info.color_type {
            ColorType::Grayscale => 1,
            ColorType::Rgb => 3,
            ColorType::GrayscaleAlpha => 2,
            ColorType::Rgba => 4,
            ColorType::Indexed => unreachable!("EXPAND must remove indexed pixels"),
        },
        bit_depth: match info.bit_depth {
            png::BitDepth::Sixteen => 16,
            _ => 8,
        },
        bytes: pixels,
        dots_per_meter_x,
        dots_per_meter_y,
        srgb,
        icc_profile,
    })
}

#[allow(clippy::too_many_arguments)]
#[allow(clippy::chunks_exact_to_as_chunks)]
unsafe fn decode_png_into_qimage(
    input: &[u8],
    output: *mut u8,
    output_len: usize,
    width: *mut u32,
    height: *mut u32,
    channels: *mut u32,
    dots_per_meter_x: *mut u32,
    dots_per_meter_y: *mut u32,
    srgb: *mut bool,
    icc_profile: *mut *mut u8,
    icc_profile_len: *mut usize,
) -> Result<(), String> {
    let mut decoder = Decoder::new(Cursor::new(input));
    decoder.set_transformations(Transformations::EXPAND);
    let mut reader = decoder.read_info().map_err(|error| error.to_string())?;
    let info = reader.info();
    if info.interlaced || info.bit_depth != png::BitDepth::Eight {
        return Err("direct output only supports non-interlaced 8-bit PNG".to_owned());
    }
    let (color_type, bit_depth) = reader.output_color_type();
    if bit_depth != png::BitDepth::Eight {
        return Err("unsupported transformed bit depth".to_owned());
    }
    let channels_value = match color_type {
        ColorType::Grayscale => 1,
        ColorType::Rgb => 3,
        ColorType::GrayscaleAlpha => 2,
        ColorType::Rgba => 4,
        ColorType::Indexed => return Err("indexed output was not expanded".to_owned()),
    };
    let frame_width = info.width as usize;
    let frame_height = info.height as usize;
    let required = frame_width
        .checked_mul(frame_height)
        .and_then(|pixels| pixels.checked_mul(4))
        .ok_or("image dimensions overflow")?;
    if output.is_null() || output_len < required {
        return Err("QImage output buffer is too small".to_owned());
    }
    let dpm_x = info
        .pixel_dims
        .filter(|dims| dims.unit == Unit::Meter)
        .map(|dims| dims.xppu)
        .unwrap_or(0);
    let dpm_y = info
        .pixel_dims
        .filter(|dims| dims.unit == Unit::Meter)
        .map(|dims| dims.yppu)
        .unwrap_or(0);
    let srgb_value = info.srgb.is_some();
    let profile_bytes = info
        .icc_profile
        .as_ref()
        .map(|profile| profile.to_vec())
        .unwrap_or_default();
    let output = unsafe { std::slice::from_raw_parts_mut(output, required) };
    let mut row_index = 0;
    while let Some(row) = reader.next_row().map_err(|error| error.to_string())? {
        let source = row.data();
        let destination =
            &mut output[row_index * frame_width * 4..(row_index + 1) * frame_width * 4];
        match channels_value {
            1 => {
                for (pixel, gray) in destination.chunks_exact_mut(4).zip(source) {
                    pixel.copy_from_slice(&[*gray, *gray, *gray, 255]);
                }
            }
            2 => {
                for (pixel, gray_alpha) in
                    destination.chunks_exact_mut(4).zip(source.chunks_exact(2))
                {
                    let gray = gray_alpha[0];
                    let alpha = gray_alpha[1];
                    let gray = premultiply(gray, alpha);
                    pixel.copy_from_slice(&[gray, gray, gray, alpha]);
                }
            }
            3 => {
                for (pixel, rgb) in destination.chunks_exact_mut(4).zip(source.chunks_exact(3)) {
                    pixel.copy_from_slice(&[rgb[2], rgb[1], rgb[0], 255]);
                }
            }
            4 => {
                for (pixel, rgba) in destination.chunks_exact_mut(4).zip(source.chunks_exact(4)) {
                    let blue = premultiply(rgba[2], rgba[3]);
                    let green = premultiply(rgba[1], rgba[3]);
                    let red = premultiply(rgba[0], rgba[3]);
                    pixel.copy_from_slice(&[blue, green, red, rgba[3]]);
                }
            }
            _ => unreachable!(),
        }
        row_index += 1;
    }
    if row_index != frame_height {
        return Err("decoder returned an unexpected row count".to_owned());
    }
    let mut profile = profile_bytes.into_boxed_slice();
    unsafe {
        *width = frame_width as u32;
        *height = frame_height as u32;
        *channels = channels_value as u32;
        *dots_per_meter_x = dpm_x;
        *dots_per_meter_y = dpm_y;
        *srgb = srgb_value;
        *icc_profile_len = profile.len();
        *icc_profile = profile.as_mut_ptr();
    }
    std::mem::forget(profile);
    Ok(())
}

#[unsafe(no_mangle)]
/// # Safety
/// All pointers must reference valid ranges for their lengths. `output` must
/// have room for at least four bytes per pixel at the supplied dimensions.
pub unsafe extern "C" fn png_probe_decode_png_into(
    input: *const u8,
    input_len: usize,
    output: *mut u8,
    output_len: usize,
    width: *mut u32,
    height: *mut u32,
    channels: *mut u32,
    dots_per_meter_x: *mut u32,
    dots_per_meter_y: *mut u32,
    srgb: *mut bool,
    icc_profile: *mut *mut u8,
    icc_profile_len: *mut usize,
) -> i32 {
    if input.is_null()
        || width.is_null()
        || height.is_null()
        || channels.is_null()
        || dots_per_meter_x.is_null()
        || dots_per_meter_y.is_null()
        || srgb.is_null()
        || icc_profile.is_null()
        || icc_profile_len.is_null()
    {
        return 1;
    }
    let input = unsafe { std::slice::from_raw_parts(input, input_len) };
    match unsafe {
        decode_png_into_qimage(
            input,
            output,
            output_len,
            width,
            height,
            channels,
            dots_per_meter_x,
            dots_per_meter_y,
            srgb,
            icc_profile,
            icc_profile_len,
        )
    } {
        Ok(()) => 0,
        Err(_) => 2,
    }
}

pub fn decode_zune(bytes: &[u8]) -> Result<Pixels, String> {
    let options = DecoderOptions::default().png_set_strip_to_8bit(true);
    let mut decoder = PngDecoder::new_with_options(ZCursor::new(bytes), options);
    let output = decoder.decode().map_err(|error| format!("{error:?}"))?;
    let info = decoder.info().ok_or("missing PNG info")?;
    let channels = decoder
        .colorspace()
        .ok_or("missing PNG colorspace")?
        .num_components();
    let pixels = match output {
        DecodingResult::U8(bytes) => bytes,
        DecodingResult::U16(values) => values.into_iter().flat_map(u16::to_ne_bytes).collect(),
        DecodingResult::F32(values) => values.into_iter().flat_map(f32::to_ne_bytes).collect(),
        _ => return Err("unsupported zune output".to_owned()),
    };
    Ok(Pixels {
        width: info.width,
        height: info.height,
        channels,
        bit_depth: 8,
        bytes: pixels,
        dots_per_meter_x: None,
        dots_per_meter_y: None,
        srgb: false,
        icc_profile: Vec::new(),
    })
}

#[unsafe(no_mangle)]
/// # Safety
/// Input and output pointers must reference valid readable or writable ranges
/// for their lengths. The returned allocation must be released once with
/// `png_probe_free` using the reported output length.
pub unsafe extern "C" fn png_probe_decode_png(
    input: *const u8,
    input_len: usize,
    width: *mut u32,
    height: *mut u32,
    channels: *mut u32,
    bit_depth: *mut u32,
    dots_per_meter_x: *mut u32,
    dots_per_meter_y: *mut u32,
    srgb: *mut bool,
    icc_profile: *mut *mut u8,
    icc_profile_len: *mut usize,
    output: *mut *mut u8,
    output_len: *mut usize,
) -> i32 {
    if input.is_null()
        || width.is_null()
        || height.is_null()
        || channels.is_null()
        || bit_depth.is_null()
        || dots_per_meter_x.is_null()
        || dots_per_meter_y.is_null()
        || srgb.is_null()
        || icc_profile.is_null()
        || icc_profile_len.is_null()
        || output.is_null()
        || output_len.is_null()
    {
        return 1;
    }
    let input = unsafe { std::slice::from_raw_parts(input, input_len) };
    let decoded = match decode_png(input) {
        Ok(pixels) => pixels,
        Err(_) => return 2,
    };
    let mut bytes = decoded.bytes.into_boxed_slice();
    let mut profile = decoded.icc_profile.into_boxed_slice();
    unsafe {
        *width = decoded.width as u32;
        *height = decoded.height as u32;
        *channels = decoded.channels as u32;
        *bit_depth = decoded.bit_depth as u32;
        *dots_per_meter_x = decoded.dots_per_meter_x.unwrap_or(0);
        *dots_per_meter_y = decoded.dots_per_meter_y.unwrap_or(0);
        *srgb = decoded.srgb;
        *icc_profile_len = profile.len();
        *icc_profile = profile.as_mut_ptr();
        *output_len = bytes.len();
        *output = bytes.as_mut_ptr();
    }
    std::mem::forget(bytes);
    std::mem::forget(profile);
    0
}

#[unsafe(no_mangle)]
/// # Safety
/// `bytes` and `len` must be the exact pointer and length returned by
/// `png_probe_decode_png`, and the allocation must not have been freed before.
pub unsafe extern "C" fn png_probe_free(bytes: *mut u8, len: usize) {
    if !bytes.is_null() {
        let slice = std::ptr::slice_from_raw_parts_mut(bytes, len);
        unsafe { drop(Box::from_raw(slice)) };
    }
}
