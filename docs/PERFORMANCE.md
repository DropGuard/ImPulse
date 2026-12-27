# Performance measurements

The benchmark tracks ImPulse Core, its worker pool, the Rust engine and the Qt
window through the return of `ICoreView::showImage`. Compositor presentation,
physical input latency and cold-disk performance remain unmeasured. There is
no measured comparison with upstream qimgv.

## Run a baseline

After [toolchain setup](../DEVELOPING.md), choose a new output directory.

```bash
cmake --preset linux
python3 scripts/benchmark.py --output build/benchmarks/baseline-001
```

The [runner](../scripts/benchmark.py) builds `flipbench` in `build/linux`,
creates fixtures outside the timed processes and runs five fresh processes
per scenario. On Windows, configure `windows-clang64` in MSYS2 CLANG64 and
add `--build-dir build/windows-clang64`. Keep `report.json`, raw samples,
logs and fixtures together. Only `passed` indicates a complete measurement.
There is no performance threshold.

Defaults are 26 synthetic 3000×2000 images, three JPEGs per PNG, and a separate
listing of 100,000 16×16 PNGs. JPEG quality is 90. PNG uses the Qt codec
default (`--png-quality -1`). Check encoded sizes and hashes for differences
between installations. Fixture generation and inventory warm filesystem caches.

Increase dimensions and reduce the command interval for a heavier run.

```bash
python3 scripts/benchmark.py --output build/benchmarks/large-001 \
  --width 6000 --height 4000 --interval 25 --repeats 10
```

Use `--directory-files`, `--flips` and `--jobs` to adjust the workload. Flight
runs forbid wraparound. Match inputs, metric boundaries, plugins, CPU power
policy, storage and background load across revisions. Avoid concurrent builds
or analysis and retain both reports.

Use `--trace` in a separate run. Child logs show scheduling, queue time,
source capture, metadata, static decode and postprocessing. The loader's
`work_ms` already includes the worker stages. Logging adds overhead. To
trace an existing fixture, invoke the instrument directly.

```bash
QT_LOGGING_RULES='*.debug=false;qimgv.sched.*.debug=true;qimgv.perf.*.debug=true' \
QT_MESSAGE_PATTERN='[%{time process} %{threadid} %{category}] %{message}' \
build/linux/src/tests/flipbench --scenario flight --fixture /path/to/images \
  --interval 25 --flips 15 --output build/flight-trace.json > build/flight-trace.log 2>&1
```

## Metric definitions

| Metric | Measurement boundary |
| --- | --- |
| `process_entry_to_first_delivery_ms` | Instrument `main` to first window delivery. Includes QApplication, isolated settings, Core construction and open. Excludes process launch, dynamic loading and production logging/cache migration. |
| `open_to_first_delivery_ms` | From `Core::loadPath` submission to first delivery. The listing may arrive earlier or later. |
| `open_to_listing_ms` | From submission to the first event-loop observation of a settled mirror with the expected file count. Includes sorting, snapshot transfer and polling. Thumbnails may still be loading. |
| `delivery_ms` | Each forward command to first delivery after initial loading and preloading have settled. Superseded frames remain `null` and count as missing. |
| `last_command_to_delivery_ms` | Final command to delivery, including synchronous work. No interval is deducted. Missing final delivery fails the run. |
| `command_duration_ms` / `view_duration_ms` | Time in `Core::nextImage` and the window's `showImage` respectively. A cache hit can deliver synchronously, so these intervals overlap. Missing deliveries have a null view duration. |
| `by_extension` | Command counts, missing deliveries and timings grouped by requested filename suffix, independent of content detection. |
| `peak_process_rss_mib` | Linux GNU time peak resident memory for the entire child, from setup through teardown. Unavailable measurements are `null`. |

Read the median and nearest-rank p95 alongside the missing-frame count.
Navigation p95 pools delivered commands only. With five samples, p95 is the
maximum. Use more repetitions to assess variation before setting a threshold.

## Corrected baseline and PNG latency investigation

The 2026-12-12 baseline predates the Rust direct PNG decoder. Each scenario
used five fresh processes without tracing or concurrent builds. The reports
retain every navigation sample and encoded size with PNG quality −1.

- [Linux default](performance/corrected-linux.json) used 3000×2000 images at 60 ms.
- [Linux heavy](performance/corrected-large-linux.json) used 6000×4000 images at 25 ms.
- [Windows default](performance/corrected-windows.json) used 3000×2000 images at 60 ms.

| Metric | Linux default | Linux heavy | Windows default |
| --- | ---: | ---: | ---: |
| Open to first delivery, median / p95 | 11.19 / 15.71 ms | 19.60 / 19.78 ms | 164.50 / 186.48 ms |
| 100,000-entry listing, median / p95 | 255.93 / 261.13 ms | 251.42 / 268.20 ms | 2512.90 / 2766.48 ms |
| Final command to delivery, median / p95 | 0.127 / 0.153 ms | 154.38 / 158.07 ms | 33.21 / 33.66 ms |
| Commands delivered / issued | 75 / 75 | 60 / 75 | 75 / 75 |
| Flight peak process RSS, median / max | 125.96 / 128.42 MiB | 263.03 / 273.20 MiB | unavailable |

The Linux heavy run delivered all 55 JPEGs and all five final PNGs. The 15
intermediate PNGs were superseded. Keep these workloads separate when comparing
revisions. The hosts, dimensions and command intervals differ.

In one [diagnostic trace](performance/png-latency-trace.json) the final PNG
was already decoding at the last command. The reader took 171.638 ms, the
queue wait 0.078 ms and `showImage` 0.089 ms. Delivery took 152.149 ms from
the command because preloading started earlier. This sample locates the delay
in decoding. Use the untraced distributions above for comparisons.

### Public Qt API optimization trial

Two rounds of nine measurements per variant on the same 6000×4000 RGB PNG
found no consistent benefit from disabling format detection. `loadFromData`
reduced median time by less than 1 ms in each round and can lose partially
decoded pixels on failure.
Both paths use the same Qt decoder. See the [54 measurements](performance/png-api-investigation.json),
[probe](performance/qt-png-api-probe.cpp), Qt 6.10.2
[PNG handler](https://github.com/qt/qtbase/blob/v6.10.2/src/gui/image/qpnghandler.cpp)
and [image loader](https://github.com/qt/qtbase/blob/v6.10.2/src/gui/image/qimage.cpp).

### Alternate decoder probe

The [decoder study](performance/png-decoder-investigation.json) used the same
RGB fixture and nine fresh processes per path. Each process ran one warmup and
one measured decode including `QImage` creation. See the
[Rust probe](performance/png-rust-probe/Cargo.toml) and
[libspng probe](performance/png-spng-probe.c).

| Path | Combined median | Peak process RSS median | Result pixels |
| --- | ---: | ---: | --- |
| Qt `QImageReader` | 169.07 ms | 109.23 MiB | baseline |
| Rust `png` plus separate output and `QImage` construction | 66.08 ms | 177.86 MiB | byte-identical |
| Rust `png` writing converted rows directly into preallocated `QImage` | 54.10 ms | 109.77 MiB | byte-identical |

The direct Rust path matched the pixel hash and took about one third of Qt's
time on this fixture. The probe excluded application navigation and display.

In production, [still decoding](../src/model/sourcecontainers/stilldecode.cpp)
uses Qt for header and animation checks and tries the
[Rust adapter](../src/engine_adapters/utils/pngdecode.cpp) for static PNGs.
It supports RGB32, straight ARGB32, Grayscale8 and Indexed8. Unsupported
layouts, including high bit depths, fall back to Qt. The image pipeline
still applies EXIF orientation.

One application run after the switch measured 95.82 ms from open to first
delivery and 66.97 MiB peak RSS on the heavy fixture. Repeated application
runs are needed to quantify the change. The isolated decode timings above
exclude startup, listing and delivery.

## Historical baseline (legacy PNG encoding)

The original fixtures used quality 90 for both codecs. For PNG this changes
compression. One Linux 6000×4000 image occupied 72,119,569 bytes versus
603,161 with Qt's default for the same pixels. Use `--png-quality 90` to
reproduce those inputs. Changing the encoding changes the workload.

The [default](performance/baseline-linux.json) and
[heavy](performance/large-linux.json) Linux reports retain samples and hashes
from 2026-12-12 on an i7-10700KF with Qt 6.10.2 and Clang 23.1.7, Release,
offscreen. Use the source hash and worktree status alongside the parent
revision to identify the measured code.

## Historical Windows reference (legacy PNG encoding)

The [Windows report](performance/baseline-windows.json) covers the 2026-12-12
Windows 11 Enterprise LTSC run on an i7-6700HQ with Qt 6.12.1, Clang 23.1.6
and Rust 1.99.1, Release, offscreen. The source export has no Git revision.
Use the recorded source and archive hashes. Peak RSS was unavailable.

A fair comparison with upstream requires matching observation points, a
representative photo corpus and the same desktop. The instrument depends on
ImPulse Core. Host and toolchain differences preclude attributing the Linux
and Windows timing gap to application changes.
