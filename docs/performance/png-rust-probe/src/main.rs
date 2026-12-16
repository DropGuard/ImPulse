use png_rust_probe::{decode_png, decode_zune, digest, to_qimage_layout};
use serde_json::json;
use std::{env, fs::read, time::Instant};

fn main() {
    let path = env::args()
        .nth(1)
        .expect("usage: png-rust-probe IMAGE [REPEATS]");
    let repeats: usize = env::args()
        .nth(2)
        .unwrap_or_else(|| "20".to_owned())
        .parse()
        .expect("repeats must be an integer");
    let input = read(path).expect("cannot read PNG");
    let mut samples = Vec::with_capacity(repeats * 2);

    for repeat in 0..repeats {
        let methods = if repeat % 2 == 0 {
            ["zune_png", "png"]
        } else {
            ["png", "zune_png"]
        };
        for method in methods {
            let started = Instant::now();
            let decoded = if method == "zune_png" {
                decode_zune(&input)
            } else {
                decode_png(&input)
            }
            .expect("PNG decode failed");
            let decode_ms = started.elapsed().as_secs_f64() * 1000.0;
            let conversion_started = Instant::now();
            let display = to_qimage_layout(decoded);
            let conversion_ms = conversion_started.elapsed().as_secs_f64() * 1000.0;
            samples.push(json!({
                "method": method,
                "repeat": repeat,
                "decode_ms": decode_ms,
                "qimage_conversion_ms": conversion_ms,
                "width": display.width,
                "height": display.height,
                "channels": display.channels,
                "output_bytes": display.bytes.len(),
                "output_sha256": digest(&display.bytes),
            }));
        }
    }

    println!(
        "{}",
        serde_json::to_string_pretty(&json!({
            "input_bytes": input.len(),
            "input_sha256": digest(&input),
            "samples": samples,
        }))
        .expect("JSON serialization failed")
    );
}
