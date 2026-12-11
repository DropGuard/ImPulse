//! Bounded PNG text-chunk reader; no pixel decoding or Qt dependencies.

use std::fs::File;
use std::io::{Read, Seek, SeekFrom};

const PNG_TEXT_LIMIT: usize = 64 * 1024;

fn inflate_png_text(input: &[u8]) -> Option<Vec<u8>> {
    if input.is_empty() {
        return None;
    }
    let mut decoder = flate2::Decompress::new(true);
    let mut output = vec![0; PNG_TEXT_LIMIT];
    let status = decoder
        .decompress(input, &mut output, flate2::FlushDecompress::Finish)
        .ok()?;
    if status != flate2::Status::StreamEnd {
        return None;
    }
    output.truncate(decoder.total_out() as usize);
    Some(output)
}

fn bytes_before_nul(bytes: &[u8]) -> Option<(&[u8], &[u8])> {
    let end = bytes.iter().position(|byte| *byte == 0)?;
    Some((&bytes[..end], &bytes[end + 1..]))
}

fn itxt_value(fields: &[u8]) -> Option<Vec<u8>> {
    let compressed = *fields.first()? != 0;
    // The first two fields are the compression flag and method. Preserve the
    // existing reader's behavior: it uses the flag and skips the method byte
    // without validating it.
    let fields = fields.get(2..)?;
    let (_, fields) = bytes_before_nul(fields)?; // language tag
    let (_, text) = bytes_before_nul(fields)?; // translated keyword
    if compressed {
        inflate_png_text(text)
    } else {
        Some(text.to_vec())
    }
}

fn png_text_value<'a>(kind: &[u8], body: &'a [u8]) -> Option<(&'a [u8], Vec<u8>)> {
    let (keyword, fields) = bytes_before_nul(body)?;
    if keyword.is_empty() {
        return None;
    }
    let value = match kind {
        b"tEXt" => fields.to_vec(),
        b"zTXt" => inflate_png_text(fields.get(1..)?)?,
        b"iTXt" => itxt_value(fields)?,
        _ => return None,
    };
    Some((keyword, value))
}

pub fn read_text(
    path: &std::path::Path,
    mut callback: impl FnMut(&[u8], &[u8]),
) -> std::io::Result<()> {
    let mut reader = File::open(path)?;
    let mut signature = [0_u8; 8];
    if reader.read_exact(&mut signature).is_err() || signature != *b"\x89PNG\r\n\x1a\n" {
        return Ok(());
    }
    loop {
        let mut header = [0_u8; 8];
        if reader.read_exact(&mut header).is_err() {
            break;
        }
        let length = u32::from_be_bytes([header[0], header[1], header[2], header[3]]) as usize;
        let kind = &header[4..8];
        if kind == b"IDAT" || kind == b"IEND" {
            break;
        }
        if length > PNG_TEXT_LIMIT {
            break;
        }
        let mut body = vec![0_u8; length];
        if reader.read_exact(&mut body).is_err() {
            break;
        }
        // Metadata extraction does not validate CRCs; a missing trailing CRC
        // ends the scan at the next unreadable chunk.
        reader.seek(SeekFrom::Current(4))?;
        let Some((keyword, value)) = png_text_value(kind, &body) else {
            continue;
        };
        callback(keyword, &value);
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::{PNG_TEXT_LIMIT, read_text};
    use flate2::{Compression, write::ZlibEncoder};
    use std::io::Write;

    fn chunk(kind: &[u8; 4], body: &[u8]) -> Vec<u8> {
        let mut out = Vec::new();
        out.extend_from_slice(&(body.len() as u32).to_be_bytes());
        out.extend_from_slice(kind);
        out.extend_from_slice(body);
        out.extend_from_slice(&[0; 4]);
        out
    }

    fn png(chunks: &[Vec<u8>]) -> Vec<u8> {
        let mut out = b"\x89PNG\r\n\x1a\n".to_vec();
        for value in chunks {
            out.extend_from_slice(value);
        }
        out.extend_from_slice(&chunk(b"IEND", &[]));
        out
    }

    fn collect(bytes: &[u8]) -> Vec<(Vec<u8>, Vec<u8>)> {
        let file = tempfile::NamedTempFile::new().unwrap();
        std::fs::write(file.path(), bytes).unwrap();
        let mut values = Vec::new();
        read_text(file.path(), |key, value| {
            values.push((key.to_vec(), value.to_vec()))
        })
        .unwrap();
        values
    }

    #[test]
    fn reads_all_text_chunk_variants_and_stops_at_idat() {
        let mut zlib = ZlibEncoder::new(Vec::new(), Compression::default());
        zlib.write_all(b"compressed").unwrap();
        let zlib = zlib.finish().unwrap();
        let mut itxt = b"X-iTXt\0".to_vec();
        itxt.extend_from_slice(&[1, 0]);
        itxt.extend_from_slice(b"en\0translated\0");
        itxt.extend_from_slice(&zlib);
        let ztxt = [b"Z\0\0".as_slice(), zlib.as_slice()].concat();
        let values = collect(&png(&[
            chunk(b"tEXt", b"Software\0ImPulse"),
            chunk(b"zTXt", &ztxt),
            chunk(b"iTXt", &itxt),
            chunk(b"IDAT", b"ignored"),
            chunk(b"tEXt", b"after\0ignored"),
        ]));
        assert_eq!(values[0], (b"Software".to_vec(), b"ImPulse".to_vec()));
        assert_eq!(values[1], (b"Z".to_vec(), b"compressed".to_vec()));
        assert_eq!(values[2], (b"X-iTXt".to_vec(), b"compressed".to_vec()));
        assert_eq!(values.len(), 3);
    }

    #[test]
    fn reads_uncompressed_itxt_and_ignores_empty_keywords() {
        let itxt = b"Description\0\0\0en-US\0Translated\0plain text";
        let values = collect(&png(&[chunk(b"iTXt", itxt), chunk(b"tEXt", b"\0ignored")]));
        assert_eq!(
            values,
            vec![(b"Description".to_vec(), b"plain text".to_vec())]
        );
    }

    #[test]
    fn malformed_and_oversized_values_are_absent() {
        let huge = vec![b'k'; PNG_TEXT_LIMIT + 1];
        let values = collect(&png(&[
            chunk(b"tEXt", &huge),
            chunk(b"zTXt", b"bad\0\0not-zlib"),
            chunk(b"iTXt", b"bad\0\0\0no-language-separator"),
        ]));
        assert!(values.is_empty());
    }
}
