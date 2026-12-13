//! In-place unsharp masking for packed four-channel, opaque image buffers.

use libblur::{
    BlurImage, BlurImageMut, ConvolutionMode, EdgeMode, EdgeMode2D, FastBlurChannels,
    GaussianBlurParams, ThreadingPolicy, gaussian_blur,
};

const CHANNELS: usize = 4;
const BLUR_KERNEL: u32 = 13;
const BLUR_SIGMA: f64 = 2.0;

/// Returns the packed byte length if the dimensions are safe for libblur.
///
/// libblur stores the four-channel row stride in a `u32` and its adaptive
/// thread policy multiplies the dimensions in a `u32`, so both products must
/// be representable before constructing its borrowed image views.
pub fn required_len(width: u32, height: u32) -> Option<usize> {
    if width == 0 || height == 0 || width > u32::MAX / CHANNELS as u32 {
        return None;
    }

    let pixels = width.checked_mul(height)?;
    let len = usize::try_from(pixels).ok()?.checked_mul(CHANNELS)?;
    (len <= isize::MAX as usize).then_some(len)
}

/// Sharpens a tightly packed four-channel image in place.
///
/// The image must be opaque. The fourth byte is kept unchanged, which allows
/// callers to pass either RGB32 or premultiplied ARGB32 storage.
pub fn sharpen(pixels: &mut [u8], width: u32, height: u32) -> bool {
    let Some(required_len) = required_len(width, height) else {
        return false;
    };
    if pixels.len() != required_len {
        return false;
    }

    let mut blurred = Vec::new();
    if blurred.try_reserve_exact(required_len).is_err() {
        return false;
    }
    blurred.resize(required_len, 0);

    let blur_succeeded = {
        let source = BlurImage::borrow(pixels, width, height, FastBlurChannels::Channels4);
        let mut destination =
            BlurImageMut::borrow(&mut blurred, width, height, FastBlurChannels::Channels4);
        gaussian_blur(
            &source,
            &mut destination,
            GaussianBlurParams::new(BLUR_KERNEL, BLUR_SIGMA),
            EdgeMode2D::new(EdgeMode::Reflect101),
            ThreadingPolicy::Adaptive,
            ConvolutionMode::Exact,
        )
        .is_ok()
    };
    if !blur_succeeded {
        return false;
    }

    let (colors, _) = pixels.as_chunks_mut::<CHANNELS>();
    let (low_pass, _) = blurred.as_chunks::<CHANNELS>();
    for (pixel, blurred_pixel) in colors.iter_mut().zip(low_pass) {
        for (channel, blurred_channel) in pixel[..3].iter_mut().zip(&blurred_pixel[..3]) {
            // Add 25% of the detail signal and round ties to even before clipping.
            let sum = 5 * i16::from(*channel) - i16::from(*blurred_channel);
            let rounded = sum + 1 + ((sum >> 2) & 1);
            *channel = (rounded >> 2).clamp(0, 255) as u8;
        }
    }

    true
}

#[cfg(test)]
mod tests {
    use super::{required_len, sharpen};

    #[test]
    fn flat_colors_and_alpha_survive_tiny_reflect101_images() {
        for (width, height) in [(1, 1), (1, 7), (5, 1), (2, 3)] {
            let pixel_count = (width * height) as usize;
            let mut pixels = Vec::with_capacity(pixel_count * 4);
            for _ in 0..pixel_count {
                pixels.extend_from_slice(&[31, 127, 244, 255]);
            }
            let original = pixels.clone();

            assert!(sharpen(&mut pixels, width, height));
            assert_eq!(pixels, original, "dimensions {width}x{height}");
        }
    }

    #[test]
    fn sharpens_color_edges_without_changing_the_fourth_channel() {
        let (width, height) = (32, 24);
        let mut pixels = Vec::with_capacity(width as usize * height as usize * 4);
        for y in 0..height {
            for x in 0..width {
                let value: u8 = if x < 16 { 32 } else { 192 };
                pixels.extend_from_slice(&[value, value.saturating_sub(y as u8), value / 2, 255]);
            }
        }
        let original = pixels.clone();

        assert!(sharpen(&mut pixels, width, height));
        let (after, _) = pixels.as_chunks::<4>();
        let (before, _) = original.as_chunks::<4>();
        assert_ne!(after, before);
        assert!(after.iter().zip(before).all(|(a, b)| a[3] == b[3]));
    }

    #[test]
    fn invalid_dimensions_and_lengths_are_rejected_without_mutation() {
        let mut pixels = [8, 16, 24, 255, 32, 40, 48, 255];
        let original = pixels;

        assert!(!sharpen(&mut pixels, 1, 1));
        assert_eq!(pixels, original);
        assert!(!sharpen(&mut pixels, 0, 2));
        assert_eq!(pixels, original);
        assert!(!sharpen(&mut pixels, u32::MAX, 1));
        assert_eq!(pixels, original);
        assert_eq!(required_len(1, 2), Some(8));
        assert_eq!(required_len(u32::MAX, 1), None);
        assert_eq!(required_len(u32::MAX / 4, 8), None);
    }
}
