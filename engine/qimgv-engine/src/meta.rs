//! Stateless format, dimensions, animation and raw EXIF header probing.
//! Path and captured-byte entry points share parsing; the path entry opens once.
//! Qt retains MIME/video policy, codec-specific admission and transformations.
//! Parse failures yield Unknown/zero dimensions for the caller's decode fallback.

use std::fs::File;
use std::io::{BufReader, Cursor, Read, Seek, SeekFrom};
use std::path::Path;

use crate::error::EngineError;

/// Mirrors the format family qimgv's DocumentInfo detects. Video formats are
/// out of scope (mpv owns their metadata).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(i32)]
pub enum ImageFormat {
    Unknown = 0,
    Jpeg = 1,
    Png = 2,
    Gif = 3,
    WebP = 4,
    Avif = 5,
    Jxl = 6,
    Bmp = 7,
    Tiff = 8,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct MetaInfo {
    pub format: ImageFormat,
    pub animated: bool,
    /// EXIF orientation 1..=8; 1 means normal/unknown.
    pub orientation: u32,
    /// 0 = unknown (header truncated or format not size-parseable).
    pub width: u32,
    pub height: u32,
}

impl Default for MetaInfo {
    fn default() -> Self {
        Self {
            format: ImageFormat::Unknown,
            animated: false,
            orientation: 1,
            width: 0,
            height: 0,
        }
    }
}

/// How much of the file head to read. Enough for JPEG APP1/EXIF + SOF in
/// practice, PNG IHDR + acTL, WebP/AVIF boxes.
const HEAD_LEN: usize = 64 * 1024;

pub fn probe(path: &Path) -> Result<MetaInfo, EngineError> {
    let mut file = File::open(path).map_err(|source| EngineError::Io {
        path: path.to_owned(),
        source,
    })?;

    let mut head = [0u8; HEAD_LEN];
    let mut filled = 0;
    loop {
        let n = file
            .read(&mut head[filled..])
            .map_err(|source| EngineError::Io {
                path: path.to_owned(),
                source,
            })?;
        if n == 0 || filled + n == HEAD_LEN {
            filled += n;
            break;
        }
        filled += n;
    }
    let head = &head[..filled];

    Ok(finish_probe(probe_head(head), head, BufReader::new(&file)))
}

/// Probe an already captured file without reopening its path. Only the
/// bounded header is inspected for format and animation; size and EXIF
/// orientation may consult the rest of this in-memory capture as needed.
/// Malformed or unsupported input is a successful `Unknown` result, matching
/// [`probe`].
pub fn probe_bytes(bytes: &[u8]) -> MetaInfo {
    let head = &bytes[..bytes.len().min(HEAD_LEN)];
    finish_probe(probe_head(head), head, Cursor::new(bytes))
}

fn finish_probe(
    mut info: MetaInfo,
    head: &[u8],
    mut reader: impl std::io::BufRead + Seek,
) -> MetaInfo {
    if info.format == ImageFormat::Unknown {
        return info;
    }

    let _ = reader.seek(SeekFrom::Start(0));
    info.orientation = detect_orientation(info.format, &mut reader).unwrap_or(1);

    match imagesize::blob_size(head) {
        Ok(size) => {
            info.width = size.width as u32;
            info.height = size.height as u32;
        }
        Err(_) => {
            // The bounded prefix may not contain a size marker; retry against
            // the same input from the beginning (file or captured bytes).
            let _ = reader.seek(SeekFrom::Start(0));
            if let Ok(size) = imagesize::reader_size(&mut reader) {
                info.width = size.width as u32;
                info.height = size.height as u32;
            }
        }
    }
    info
}

fn probe_head(head: &[u8]) -> MetaInfo {
    let format = detect_format(head);
    MetaInfo {
        format,
        animated: detect_animated(format, head),
        ..Default::default()
    }
}

/// How much of the head `sniff` reads: the longest signature `detect_format`
/// compares (JXL's container box, WebP's and AVIF's ftyp) ends at byte 12.
const SNIFF_LEN: usize = 16;

/// Does the content say this is an image, whatever the name says? The listing
/// asks it of the one file the user named (scan.rs, watcher/apply.rs), so a
/// renamed JPEG opens and a `notes.txt` does not. It reads `SNIFF_LEN` bytes
/// and nothing else: membership needs the answer, not the metadata `probe`
/// parses. An unreadable file is not an image.
pub fn sniff(path: &Path) -> bool {
    let Ok(mut file) = File::open(path) else {
        return false;
    };
    let mut head = [0u8; SNIFF_LEN];
    let mut filled = 0;
    while filled < SNIFF_LEN {
        match file.read(&mut head[filled..]) {
            Ok(0) => break,
            Ok(n) => filled += n,
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
            Err(_) => return false,
        }
    }
    detect_format(&head[..filled]) != ImageFormat::Unknown
}

fn starts_with(head: &[u8], magic: &[u8]) -> bool {
    head.len() >= magic.len() && &head[..magic.len()] == magic
}

fn detect_format(head: &[u8]) -> ImageFormat {
    if starts_with(head, b"\xff\xd8\xff") {
        ImageFormat::Jpeg
    } else if starts_with(head, b"\x89PNG\r\n\x1a\n") {
        ImageFormat::Png
    } else if starts_with(head, b"GIF8") {
        ImageFormat::Gif
    } else if head.len() >= 12 && &head[0..4] == b"RIFF" && &head[8..12] == b"WEBP" {
        ImageFormat::WebP
    } else if head.len() >= 12
        && &head[4..8] == b"ftyp"
        && (&head[8..12] == b"avif" || &head[8..12] == b"avis")
    {
        ImageFormat::Avif
    } else if starts_with(head, b"BM") {
        ImageFormat::Bmp
    } else if starts_with(head, b"II*\x00") || starts_with(head, b"MM\x00*") {
        ImageFormat::Tiff
    } else if starts_with(head, b"\xff\x0a")
        || (head.len() >= 12 && &head[0..12] == b"\x00\x00\x00\x0cJXL \r\n\x87\n")
    {
        ImageFormat::Jxl
    } else {
        ImageFormat::Unknown
    }
}

fn detect_animated(format: ImageFormat, head: &[u8]) -> bool {
    match format {
        // qimgv treats every gif as animated (documentinfo.cpp)
        ImageFormat::Gif => true,
        ImageFormat::Png => head.windows(4).any(|w| w == b"acTL"),
        // VP8X payload flags at head[20]; bit 1 = animation (same offsets as
        // documentinfo.cpp detectAnimatedWebP)
        ImageFormat::WebP => head.len() >= 21 && &head[12..16] == b"VP8X" && head[20] & 0x02 != 0,
        // "avis" brand = animated AVIF; Qt owns MIME admission at the caller.
        ImageFormat::Avif => head.len() >= 12 && &head[8..12] == b"avis",
        // TODO: animated JXL (needs ISOBMFF walk; rare — full decode decides)
        _ => false,
    }
}

fn detect_orientation<R: std::io::BufRead + Seek>(
    format: ImageFormat,
    reader: &mut R,
) -> Option<u32> {
    match format {
        ImageFormat::Jpeg | ImageFormat::Tiff => {
            let exif = exif::Reader::new().read_from_container(reader).ok()?;
            let field = exif.get_field(exif::Tag::Orientation, exif::In::PRIMARY)?;
            field.value.get_uint(0)
        }
        // PNG eXIf etc. — left to the full decode path for now
        _ => None,
    }
}
