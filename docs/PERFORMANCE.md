# Performance measurements

The baseline measures the actual ImPulse Core, worker pool, Rust engine and
Qt window implementation. It reports delivery to `ICoreView::showImage` after
the real window accepts the image. It does **not** measure compositor/GPU
presentation, input-device latency or a cold physical disk. No relative speedup
over qimgv has been established.

## Run a baseline

Prepare the toolchain in [DEVELOPING.md](../DEVELOPING.md), then:

```bash
cmake --preset linux
python3 scripts/benchmark.py --output build/benchmarks/baseline-001
```

The output directory must be new. By default the runner builds `flipbench` in
`build/linux`, creates fixtures outside timed child processes and runs five
independent processes per scenario. For Windows, use an MSYS2 CLANG64 shell and
add `--build-dir build/windows-clang64` after configuring that preset. Output
includes `report.json`, raw sample JSON, child logs, build logs and the fixtures.
The report starts as `running`; failures replace that status with `failed`.
Only a complete run is `passed`. A successful report is a measurement result,
not a performance acceptance threshold.

The default dataset is 26 images at 3000×2000, three JPEGs for each PNG, with
fixed integer tiles, a gradient and a caption. JPEG quality is 90; PNG uses the
Qt codec default (`--png-quality -1`). Encoded-file hashes and byte counts
record differences due to codec or font installations. The separate
listing dataset contains 100,000 valid 16×16 PNG files. These synthetic images
exercise real decoders but do not represent RAW files, complex photographs,
animations or video. The directory fixture is written immediately before the
runs and the instrument inventories it before submitting the open, so its
filesystem metadata/page cache is likely warm.

For a heavier run:

```bash
python3 scripts/benchmark.py --output build/benchmarks/large-001 \
  --width 6000 --height 4000 --interval 25 --repeats 10
```

Use `--directory-files`, `--flips`, `--interval`, `--repeats` and `--jobs` to
select explicit workloads. Flight runs forbid wraparound. Keep all parameters,
Qt plugins, CPU/power policy, background load and storage consistent when
comparing revisions. Do not run builds or analysis alongside measurements.
Keep the raw reports from both revisions. Never compare runs with different
metric boundaries as though they were the same benchmark.

For stage diagnostics, add `--trace`. Each child log then includes timestamped
scheduling decisions, job construction-to-worker start (`queue_ms`), source
capture (`capture_ms`), classification/metadata (`metadata_ms`), static-image
reader work (`reader_ms`) and orientation/display conversion (`postprocess_ms`).
The loader's `work_ms` contains the worker stages; it is not an additional
stage to sum. Category logging is disabled normally. Traced runs add logging
and timing overhead, so use separate untraced measurements for the baseline.
To diagnose an existing fixture without rebuilding or regenerating it:

```bash
QT_LOGGING_RULES='*.debug=false;qimgv.sched.*.debug=true;qimgv.perf.*.debug=true' \
QT_MESSAGE_PATTERN='[%{time process} %{threadid} %{category}] %{message}' \
build/linux/src/tests/flipbench --scenario flight --fixture /path/to/images \
  --interval 25 --flips 15 --output build/flight-trace.json > build/flight-trace.log 2>&1
```

## Metric definitions

- `process_entry_to_first_delivery_ms`: monotonic clock at instrument `main`
  entry to completion of the first window `showImage` call. Includes QApplication,
  isolated settings, Core construction and open. Excludes OS process launch and
  dynamic loading before `main`. This instrument does not execute the production
  `main` logging/cache migration path, so it is not executable startup latency.
- `open_to_first_delivery_ms`: immediately before `Core::loadPath` to that first
  image delivery. A directory listing can complete before or after it.
- `open_to_listing_ms`: submission to the first event-loop observation of a
  settled mirror with the expected file count. Includes Rust enumeration/sorting,
  snapshot transfer, Qt mirror construction and polling granularity. It does not
  mean all thumbnails are ready.
- `delivery_ms`: each forward navigation command to its first window delivery,
  observed at the Core view boundary. The flight starts after initial loading
  and preloading settle, so cached deliveries can be well below one millisecond.
  A frame superseded before delivery remains `null` and is counted separately;
  missing frames are never converted to zero or silently treated as fast samples.
- `last_command_to_delivery_ms`: final navigation command to its delivery,
  including any synchronous work inside the command. Failure to deliver it
  causes the child and runner to fail. There is no extra final interval deducted.
- `command_duration_ms`: synchronous duration of each `Core::nextImage` call.
- `view_duration_ms`: time inside the actual window's `showImage` call for a
  delivered request; null when no image was delivered. A cache hit can deliver
  synchronously inside the navigation call, so command and view durations may
  overlap and must not be added. Neither measures compositor presentation.
- `by_extension`: command counts, missing deliveries and delivery distributions
  grouped by the requested filename suffix, preserving codec-related outliers.
  This is a fixture grouping, not content-based format detection.
- `peak_process_rss_mib`: Linux GNU time maximum resident set of each complete
  child, including Qt initialization, instrument fixture inventory, background work and teardown. It is not
  total machine memory or a sampled instantaneous value. Other hosts currently
  report `null` rather than substitute a different memory metric.

The summary uses the median and nearest-rank p95. Five runs give only a coarse
spread: p95 is then the maximum. Navigation p95 pools delivered commands and
must be read alongside the missing-frame count. The raw samples preserve run
boundaries. Repeat more times for a release decision; investigate variation
before selecting a threshold.

## Corrected baseline and PNG latency investigation

The corrected default was measured on 2026-12-12 with five fresh processes per
scenario, tracing disabled and no concurrent build or analysis workload on each
host. The Linux and Windows machines/toolchains are the same as the references
below. The following reports use PNG quality -1, retain every navigation sample
and include per-file encoded sizes:

- [Linux default](performance/corrected-linux.json): 3000×2000, 60 ms interval.
- [Linux heavy](performance/corrected-large-linux.json): 6000×4000, 25 ms interval.
- [Windows default](performance/corrected-windows.json): 3000×2000, 60 ms interval.

| Metric | Linux default | Linux heavy | Windows default |
| --- | ---: | ---: | ---: |
| Open to first delivery, median / p95 | 11.19 / 15.71 ms | 19.60 / 19.78 ms | 164.50 / 186.48 ms |
| 100,000-entry listing, median / p95 | 255.93 / 261.13 ms | 251.42 / 268.20 ms | 2512.90 / 2766.48 ms |
| Final command to delivery, median / p95 | 0.127 / 0.153 ms | 154.38 / 158.07 ms | 33.21 / 33.66 ms |
| Commands delivered / issued | 75 / 75 | 60 / 75 | 75 / 75 |
| Flight peak process RSS, median / max | 125.96 / 128.42 MiB | 263.03 / 273.20 MiB | unavailable |

These columns describe separate workloads and hosts; they are not speedup or
regression comparisons. In particular, replacing the legacy encoding changes
the dataset. A smaller PNG file can require more decompression/filter work,
and does not imply faster image delivery.

The corrected heavy run still superseded 15 of 20 PNG requests before delivery;
all 55 JPEG requests and all five final PNG requests were delivered. Its final
PNG delay is therefore a real remaining characteristic of this workload, not
explained away by the original oversized fixture. The default profiles delivered
every request, including PNGs. Use the per-extension groups to retain this
distinction when tracking future changes.

Separate timestamped traces of the final instrument are retained in the
[diagnostic record](performance/png-latency-trace.json). This record includes
source/binary identities, fixture hashes and sizes, raw navigation samples and
the final PNG's log lines. In the corrected Linux heavy trace:

- The final PNG was already loading when navigation requested it. Job
  construction to worker start was 0.078 ms.
- Source capture took 0.374 ms and metadata 0.195 ms; static-reader work took
  171.638 ms and postprocessing 0.007 ms. Total worker work was 172.255 ms.
- The final command returned in 0.272 ms. Window `showImage` took 0.089 ms,
  and command-to-delivery was 152.149 ms because preloading had started earlier.

An exact legacy-fixture trace likewise showed an already-running decode:
29.355 ms capture, 132.584 ms reader work and 141.422 ms final delivery. These
single traced samples establish stage attribution; they are not baseline
distributions. Queue age and phase durations have the boundaries described
above and must not be added indiscriminately.

The evidence points to full-size PNG reader/decode work, rather than a long
worker-queue wait, window delivery or the 400 ms full-quality dwell policy.
JPEG uses native scaled decoding; PNG goes through the existing full-size
path. This investigation adds opt-in timing and corrects fixture generation;
it does not change production decoding or preload scheduling. Any future
performance change should first demonstrate shorter final-PNG delivery with
the same encoded bytes and command interval while preserving final delivery
and bounding memory use. Merely changing priorities is not supported by the
observed queue timing.

### Public Qt API optimization trial

A follow-up path-level trial kept the exact corrected heavy PNG bytes
(`img000015.png`, SHA-256 recorded in the baseline) and compared the current
`QImageReader` setup with disabling automatic format detection and with
`QImage::loadFromData`. Two separate rounds interleaved nine repetitions per
variant. Tracing was disabled and no build or analysis ran alongside the probe.
The [raw experiment record](performance/png-api-investigation.json) retains all
54 timings, fixture/probe identities, method and limitations; the standalone
[probe source](performance/qt-png-api-probe.cpp) makes the trial reproducible.

| Median reader time | Round 1 | Round 2 |
| --- | ---: | ---: |
| Current reader setup | 172.46 ms | 170.71 ms |
| Explicit format, automatic detection disabled | 171.79 ms | 170.90 ms |
| `QImage::loadFromData` | 171.57 ms | 169.81 ms |

No candidate was promoted to production. Disabling detection gave a small
change whose direction reversed across rounds. `loadFromData` saved less than
1 ms in each round and uses the same decoder. It also returns a null image
on a failed read, whereas the current reader can retain partially decoded
pixels. That semantic change is not justified by these timings. The probe
checked pixel, colorspace, text, offset and resolution equality for this one
valid RGB fixture; it does not establish general PNG compatibility.

Review of Qt 6.10.2's
[PNG handler](https://github.com/qt/qtbase/blob/v6.10.2/src/gui/image/qpnghandler.cpp)
confirms that this RGB input already decodes directly to RGB32. Its public
options provide neither native scaled PNG decoding nor a selectable output
format. The [data-loading implementation](https://github.com/qt/qtbase/blob/v6.10.2/src/gui/image/qimage.cpp)
also delegates to `QImageReader`. Changing PNG quality affects writing, and
post-decode scaling cannot remove the existing reader work. The initial Qt API
investigation did not compare an alternate decoder. That follow-up is now
recorded below.

The outcome is an evidenced decision to retain the production path. There is
no application speedup to report, and the navigation baseline's command
interval, final-frame delivery boundary and missing-frame statistics are
unchanged. No end-to-end candidate comparison or Windows rerun was warranted
after the public-API probes failed to demonstrate a material improvement. The
full-size PNG bottleneck remains open for a future proposal with broader
image coverage and a credible way to reduce the decode work.

Validation for the instrument and diagnostics passed both complete functional
gates: 718 tests completed on Linux (3 skipped) and Windows (18 skipped), with
no failures. Targeted combined Clazy/clang-tidy and cppcheck feedback for the
four changed C++ translation units was clean; this was not a whole-tree static
analysis gate. Traces and baselines use offscreen delivery and make no claim
about compositor presentation latency.

### Alternate decoder probe

A standalone probe compared Qt `QImageReader`, Rust `png` 0.18.1 and libspng
0.7.3. The primary comparison used the exact corrected 6000×4000 RGB fixture
above, nine fresh processes per path, and one measured decode per process after
a warmup. Process order alternated between paths. Timings include decoder work
and creation of the display `QImage`.

| Path | Combined median | Peak process RSS median | Result pixels |
| --- | ---: | ---: | --- |
| Qt `QImageReader` | 169.07 ms | 109.23 MiB | baseline |
| Rust `png` plus separate output and `QImage` construction | 66.08 ms | 177.86 MiB | byte-identical |
| Rust `png` writing converted rows directly into preallocated `QImage` | 54.10 ms | 109.77 MiB | byte-identical |

The direct-output Rust path was about 3.13× faster than Qt on this RGB fixture.
Its peak RSS was within 0.55 MiB of Qt. The separate-output Rust path remained
about 2.56× faster and used about 68.6 MiB more peak RSS. These are fresh
process medians from nine interleaved runs per path, with one warmup sample and
one measured inner sample per process. QImage allocation is included in the
direct-output timing. All measured paths produced the same final pixel hash.

The buffered end-to-end `QImage` probe matched pixel hashes for generated RGB,
RGBA, grayscale, indexed-palette, 16-bit grayscale and Adam7-interlaced RGB
files. The direct-output path matched pixel hashes, DPI and color-space validity
for RGB, RGBA, grayscale, indexed palette and a valid sRGB ICC profile sample.
It currently handles non-interlaced 8-bit input. The 16-bit mismatch from the
previous probe was caused by requesting alpha expansion, which changed the
Rust decoder output to grayscale-alpha, then misinterpreting it as one-channel
16-bit data. Removing that unnecessary transformation restored Qt pixel
equality on both generated 16-bit fixtures.

Both Qt and Rust `png` rejected the tested truncated IDAT and corrupted IDAT
CRC. Rust `png` skips ancillary chunks with bad CRC by default. Qt behavior for
corrupt ancillary chunks was not tested. EXIF orientation, APNG behavior, the
range of ICC profiles and representative photo corpora remain untested. The
probe does not measure GUI navigation or presentation.

The retained standalone decoder-only experiment also compared `zune-png` and
found the combined decode and explicit byte-layout conversion slower than the
`png` crate. libspng 0.7.3 decoding to RGBA8 was about 115 ms on the same input.
Details, source identity and limitations are in
[png-decoder-investigation.json](performance/png-decoder-investigation.json).
The reproducible probes are under
[png-rust-probe](performance/png-rust-probe/Cargo.toml) and
[png-spng-probe.c](performance/png-spng-probe.c).

The production static PNG path uses Rust `png` direct decoding when Qt reports
the output layout as RGB32, ARGB32, Grayscale8 or Indexed8. Rows are written
directly into the destination `QImage` with straight alpha (matching Qt's
QImage formats), using Qt's default 3937 dots-per-meter when the file has no
metric `pHYs` chunk. Non-interlaced images decode row-by-row; Adam7 images use
the crate's complete-frame output before conversion. Qt still reads the PNG
header for layout and animation classification. Text and supported sRGB/ICC
metadata are carried into the result, and EXIF orientation remains applied by
the existing image pipeline.

PNG layouts outside that contract (16-bit Grayscale16/RGBX64/RGBA64, monochrome,
grayscale with tRNS, and any header/layout mismatch) fall back to the Qt
`QImageReader` pixel path at the `ImageStatic::loadGeneric` boundary, preserving
source precision and format. Production regressions pin RGB32, straight ARGB32,
Grayscale8, odd-width Indexed8 and the 16-bit Qt fallback.

The application benchmark ran once on the same corrected 6000×4000 fixture
and reported 95.82 ms open-to-first-delivery with 66.97 MiB peak process RSS.
That single end-to-end sample includes startup, listing and delivery, so it is
not directly comparable to the isolated decoder timing above. The full Linux
gate passed after the replacement; a repeated application benchmark remains
pending.

## Historical baseline (legacy PNG encoding)

The initial reports below passed quality 90 to both JPEG and PNG. This was a
fixture-generation mistake: Qt interprets the PNG quality setting as compression
policy, not image fidelity. On this Linux host the 6000×4000 PNG encoded to
72,119,569 bytes, versus 603,161 bytes when the same pixels were re-encoded with
the codec default. PNG remains lossless in both cases. These reports are retained
as measurements of that specific, unusually large encoded-file workload.
Use `--png-quality 90` to reproduce them. The corrected default must not be
presented as an application speedup or silently compared as the same dataset.

Linux reference: Intel Core i7-10700KF, 16 logical CPUs, approximately 16 GiB
RAM, Qt 6.10.2, Clang 23.1.7, Release, offscreen QPA. Five fresh processes per
scenario were measured on 2026-12-12.

| Metric | 3000×2000, 60 ms command interval | 6000×4000, 25 ms command interval |
| --- | ---: | ---: |
| Open to first delivery, median / p95 | 11.06 / 13.76 ms | 21.26 / 55.81 ms |
| 100,000-entry listing, median / p95 | 256.84 / 277.89 ms | 254.33 / 322.82 ms |
| Final command to delivery, median / p95 | 0.143 / 0.159 ms | 150.08 / 156.73 ms |
| Commands delivered / issued | 75 / 75 | 60 / 75 |
| Flight peak process RSS, median / max | 142.67 / 143.27 MiB | 336.65 / 356.71 MiB |

Both image dimensions and command interval change between these profiles;
the difference cannot be attributed to image size alone. The listing fixture
is the same in both. At the heavier profile, 15 intermediate requests were
superseded before delivery and all five final requests landed. That result
identifies a workload worth tracking; the very small cached median for ordinary
navigation must not hide the heavy flight's roughly 150 ms final-frame delay.


The checked-in [baseline report](performance/baseline-linux.json) and
[large-image report](performance/large-linux.json) retain raw
samples, fixture hashes, host/compiler/Qt information, source and executable
hashes, and a summary. Its revision identifies the parent commit; its recorded
worktree status and source hash identify the uncommitted implementation measured.
Documentation and copied result artifacts may be added afterward. Local build
logs and generated fixtures remain under `build/benchmarks/`.

## Historical Windows reference (legacy PNG encoding)

The isolated Windows 11 Enterprise LTSC source build was measured on 2026-12-12:
Intel Core i7-6700HQ, 8 logical CPUs, Qt 6.12.1, Clang 23.1.6, Rust 1.99.1,
Release and offscreen QPA. Five processes per scenario used the default
3000×2000 images, 60 ms interval and 100,000-entry listing fixture.

| Metric | Median / p95 |
| --- | ---: |
| Open to first delivery | 205.46 / 421.55 ms |
| 100,000-entry listing | 2590.57 / 3533.89 ms |
| Final command to delivery | 2.43 / 17.41 ms |
| Commands delivered / issued | 75 / 75 |

Windows process RSS was not collected. The
[Windows report](performance/baseline-windows.json) retains all samples and
build identity. It was measured from an exported source tree, so its Git
revision is null; the source hash and initial archive checksum record provenance.
The configured Rust compiler is used for identity, rather than an unrelated
`rustc` found first on PATH. An earlier run retained on the development machine
showed a 17.15 ms median final-command delivery, illustrating the variation in
five-run samples; these numbers are observations, not release thresholds.
Hardware, Qt versions, filesystem and host load differ from the Linux reference.
Do not attribute the cross-platform timing difference to application changes.

A representative user photo corpus, physical cold-cache measurements and an
upstream qimgv comparison remain unmeasured. The Core-specific instrument cannot be attached to qimgv
unchanged: a fair comparison needs matching first-presentation observation
points in both applications, the same corpus and the same native desktop.
Do not infer a speedup from language or architecture changes alone.
