//! Whole-frame resampling on the caller's worker. Both buffers contain packed
//! four-channel pixels, either opaque or already premultiplied.

use fast_image_resize::{
    FilterType, PixelType, ResizeAlg, ResizeOptions, Resizer,
    images::{Image, ImageRef},
};

pub fn resize(
    input: &[u8],
    (width, height): (u32, u32),
    output: &mut [u8],
    (dst_width, dst_height): (u32, u32),
) -> bool {
    let Ok(src) = ImageRef::new(width, height, input, PixelType::U8x4) else {
        return false;
    };
    let Ok(mut dst) = Image::from_slice_u8(dst_width, dst_height, output, PixelType::U8x4) else {
        return false;
    };
    let algorithm = if dst_width < width || dst_height < height {
        ResizeAlg::Convolution(FilterType::Lanczos3)
    } else {
        ResizeAlg::Interpolation(FilterType::CatmullRom)
    };
    // All four channels use the same kernel. Multiplying by alpha again would
    // darken translucent edges and assume a particular channel order.
    let options = ResizeOptions::new().resize_alg(algorithm).use_alpha(false);
    Resizer::new().resize(&src, &mut dst, &options).is_ok()
}
