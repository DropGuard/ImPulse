# Developing ImPulse

[CMakePresets.json](CMakePresets.json) defines shared builds and gates.
See [AGENTS.md](AGENTS.md) for editing discipline and
[architecture_rules.py](src/tests/architecture_rules.py) and the CTest layer
checks for structural rules.

## Requirements and platforms

Use CMake ≥ 4.2, Ninja ≥ 1.11, Clang ≥ 16 with matching `clang-scan-deps`,
Qt ≥ 6.9, Python 3 and Rust with rustfmt and Clippy. CMake fetches
[Corrosion](https://github.com/corrosion-rs/corrosion) to run Cargo. Install
GoogleTest and, for the [default features](CMakeLists.txt), exiv2
and libmpv. The functional gate needs `clang-tidy` on `PATH` for
[assertion checks](src/tests/assert_contract.py), even with `LINT_TESTS=OFF`.
Full analysis also needs Clazy and Cppcheck.

### Linux

On Ubuntu 26.04, install the native dependencies and LLVM 21 tools used by CI.

```bash
sudo apt install build-essential cmake ninja-build libgl1-mesa-dev libxkbcommon-dev \
                 qt6-base-dev qt6-tools-dev libqt6svg6-dev \
                 libexiv2-dev libmpv-dev libgtest-dev
sudo apt install --no-install-recommends clang-21 libclang-rt-21-dev llvm-21 \
                 clang-format-21 clang-tidy-21 clazy cppcheck
sudo ln -sf /usr/bin/clang-format-21 /usr/local/bin/clang-format
sudo ln -sf /usr/bin/clang-tidy-21 /usr/local/bin/clang-tidy
bash scripts/record-linux-toolchain.sh
```

Linux presets select `/usr/lib/llvm-21/bin/clang++`. Match Clang, compiler-rt
and `clang-scan-deps`. Check that `llvm-symbolizer` is beside the compiler,
`clang-format` and `clang-tidy` resolve to version 21 and Clazy shares their LLVM
ABI. [record-linux-toolchain.sh](scripts/record-linux-toolchain.sh) checks the
compiler and runtime and records their versions and paths. For upstream release
experiments see [install-llvm-release.sh](scripts/install-llvm-release.sh).

After switching compilers, reconfigure each affected tree with `--fresh`, for
example `cmake --preset linux --fresh`. Avoid substituting sanitizer runtimes
through `LD_PRELOAD` or `-resource-dir`.

### Windows: MSYS2 CLANG64

Use an **MSYS2 CLANG64** shell with `/clang64/bin` first on `PATH`. Install the
[CI packages](.github/workflows/windows-ci.yml) from CLANG64 to keep the ABI
consistent. Match Clang, compiler-rt and `clang-scan-deps` within that repository.

The `windows-clang64` preset selects Rust's `x86_64-pc-windows-gnullvm` target.
The GNU target needs additional GCC runtime libraries. With rustup, set
`-DRust_COMPILER=…/rustc.exe -DRust_CARGO=…/cargo.exe` to the toolchain binaries
directly. Clear cached paths with `-U 'Rust_*'` after relocating a toolchain.

On Windows, probe file access by opening the file. Allow full sharing, close
reads before returning and use platform replacement operations. Case and
timestamps can collide. Drain watcher notifications with a bounded wait on
cancellation.

## Build, run and install

For a [system install or update](README.md#linux), run `./install_linux.sh` as
your normal user. To check and run from a build tree, use the shared preset.

```bash
cmake --preset linux
cmake --build --preset check-linux --parallel 4
build/linux/src/impulse /path/to/image-or-directory
```

On Windows use `windows-clang64` and `check-windows-clang64`. The executable
is `build/windows-clang64/src/impulse.exe`.

Once configured, `python3 scripts/checks.py check linux` (or `windows-clang64`)
builds and runs the same functional checks with a CPU and memory budget.
[Resource limits](scripts/check_resources.py) default to half the available
CPUs, at least one. A positive `QIMGV_JOBS` overrides that CPU count. Available
memory caps both choices. `LINT_JOBS` can only reduce analysis parallelism.
Use `cmake --build … --parallel` for an explicit build limit. Independent
invocations have separate budgets.

Keep local paths, launchers and install prefixes in ignored `CMakeUserPresets.json`
or command-line options. [The example](CMakeUserPresets.json.example) gives
local presets with separate trees. Set `CMAKE_PREFIX_PATH` for another Qt.

For a per-user Linux install, build and install from the same preset directory.

```bash
cmake --preset linux -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build --preset linux --target impulse-runtime
cmake --install build/linux
```

Avoid `cmake --install build`. It can silently run an old install script left
in the parent directory and reinstall a stale binary.

### Logs and crash diagnostics

[Observability](src/app/observability.cpp) installs the synchronous Qt and Rust
log sink before the first engine starts. The sink outlives late destructors.
Release engine state locks before logging. Guarded directory operations defer
panic reports until the lock is free. Session logs rotate in the cache's
`logs/` directory and can contain full paths. Startup prints the log path to
stderr.

- `QT_LOGGING_RULES` controls Qt categories. Rust defaults to `warn` and
  `QIMGV_DEBUG=1` enables engine debug messages. Override with `QIMGV_RUST_LOG`,
  for example `warn,qimgv_engine::scan=debug` or `off`. An existing host logger
  takes precedence. `QIMGV_ENGINE_TRACE` controls a separate event trace.
- `RUST_BACKTRACE=1` adds stacks to panic records subject to the Rust log filter.
  Linux fatal signals and Windows unhandled exceptions can leave a one-line
  marker without allocation or locking. Preserve existing runtime handlers.
  Get full stacks from the sanitizer report or `coredumpctl info` on Linux.
- For a slow first open, run
  `QIMGV_DIR_TRACE=1 QIMGV_STALL_MS=50 build/linux/src/impulse /path/to/folder`.
  Metadata time is part of scan time. Queue time ends at Qt notice receipt.
  Listing signals include synchronous view updates. Match thumbnail batches by ID.
  `[stall]` flags long GUI event handlers.

For desktop launches, copy `impulse.desktop` to `~/.local/share/applications/`
and set `Exec=env QIMGV_DEBUG=1 QIMGV_DIR_TRACE=1 QIMGV_STALL_MS=50 impulse %f`.
Remove the local copy after diagnosis.

### Local latency metrics and Perfetto captures

Set `QIMGV_DIAGNOSTICS=1` to record in Release builds or `0` to disable it.
By default it follows `QIMGV_DEBUG=1`. The [recorder](src/image_backend/utils/diagnostics.cpp)
keeps recent files under `diagnostics/` in the application cache, using fixed
event names and numeric context.

- `*.metrics.json` contains cumulative counts, trigger thresholds and latencies
  in microseconds. Percentiles use bucket upper bounds capped at the observed
  maximum. Cache hits and misses count navigation target lookups.
- `*.trace.json` opens in [Perfetto](https://ui.perfetto.dev/). Slow commands,
  deliveries, jobs and GUI stalls trigger a background snapshot of recent
  events, refreshed after five seconds or at exit. `QIMGV_STALL_MS` sets the GUI
  event reporting threshold. Delivery ends when the view accepts the frame or
  playback request. Use a system profiler for physical presentation.

`Loader result delivery` measures worker publication to the queued Qt callback.
`Loader job` includes decoding, EXIF and publication. Directory samples use the
engine session ID and whole-millisecond durations converted to microseconds.
In Perfetto, `args.thread` identifies the reporting thread and `args.job_id` on
`View delivered` links to the loader job, including preloads. Inspect delivery
and queue times in the SQL tab.

```sql
SELECT name, ts, dur / 1e6 AS ms, extract_arg(arg_set_id, 'args.id') AS request,
       extract_arg(arg_set_id, 'args.job_id') AS job
FROM slice
WHERE name IN ('Navigation queue', 'Navigation delivery', 'View delivered')
ORDER BY ts
```

## Architecture contracts

**Named modules follow the static library graph.** See the `FILE_SET` entries
in [src/CMakeLists.txt](src/CMakeLists.txt) for ownership and the corresponding
`*_module.cpp` files for exports. Use a separate tree per toolchain.

- Register cross-target interfaces in a public `FILE_SET CXX_MODULES` and
  internal interfaces in a named `PRIVATE FILE_SET … TYPE CXX_MODULES`.
  Keep the `.cpp` extension for formatting, architecture and analysis tools.
- Add implementation units and importers to their targets as usual.
  `CMAKE_CXX_SCAN_FOR_MODULES` enables automatic scanning for targets defined
  under `src/`, including [tests](src/tests/CMakeLists.txt). Scanning is off
  by default elsewhere.
- Put includes before imports. In a module unit, put Qt and library includes
  after `module;` in the global module fragment. Only preprocessing directives
  belong there. Put forward declarations in headers and avoid unnecessary Qt
  definitions in binary module interfaces (BMIs).
- Keep MOC-facing types, platform macros, plugin interfaces and the engine C ABI
  in headers. Qt signal payloads such as `Image` and `ImageStatic` retain global
  type identity. Include concrete value headers when needed by the caller.
- An interface can import only layers visible to all clients. P1689 does not
  distinguish re-exports. Implementation units can use private dependencies.
  `BOUNDARY_COMPILE` checks name visibility and `LAYER_COMPILE` checks compiler
  dependencies against the same layer table as the include roots.

**Settings and UI ownership.** Settings owns QSettings and its thread checks.
The preference codec applies legacy action removals before shortcut deltas and
validates through the model. The registry owns binding precedence. The dialog
edits a Keymap copy and ActionManager publishes it. Split external commands
before substituting paths and launch them through the original QObject host.

The selection context borrows Core state and its attached presenter. Hosts own
unparented lazy proxies with `std::unique_ptr`. Proxies observe widget-owned
overlays through `QPointer`. Thumbnail delegates cache tints per theme and
device ratio. Release shared source icons before platform shutdown.

**The Rust engine is the listing's only writer.** It owns membership, metadata,
order and file-header sniffing. `DirectoryManager` mirrors versioned snapshots.
Bind UI state to row IDs. Rust clients use `read_state()` for a consistent
read-only borrow or `export_listing()` for a serialized snapshot. Keep the lock
private and drop read guards before waits or sleeps.

**Check thread ownership at entry.** Settings permits single-threaded access
before an application exists. Display-policy capture requires a live GUI
application. Model mutations and result delivery require the receiving QObject's
owner thread, even without an application. `ThreadContract` in `impulse.runtime`
fails fast on violations. Return expected operation failures to the caller.

**WorkerPool owns C++ execution.** Consumers decide cancellation and staleness.
Priority cannot synchronize jobs. Transfer unparented QObject jobs at the pool
boundary and queue continuations with the receiver as context. Join jobs that
borrow resources before QObject teardown. Destroy EngineBridge's joining handle
before other bridge members. Pass immutable pixels to scaler jobs.

AnimationSession drains the cancelled generation before submitting another job.
Only playback implementations see the mailbox layout. Seek invalidates prior
revisions. Stop clears the receiver under lock, then releases pixels and wakes
waiters outside it. Queued notifications hold weak references. The last delivery
guard releases prefetch. Destroy display pixels before their budget lease.
Update the [R22 inventory](src/tests/architecture_rules.py) when moving work out
of a job.

**Workers consume captured values.** Capture GUI settings and display policy
at dispatch. Set Qt's global image allocation limit in `main` before workers
start. `DocumentInput::capture` probes a bounded prefix for video classification.
Inspection and decoding share captured bytes. `DocumentInfo` carries identity,
format and metadata. Rust supplies byte-based probes. Qt owns MIME selection,
orientation and codec-specific APNG/JXL decisions.

**Rust owns per-entry file transactions and PNG text parsing.** Use the
[Qt adapters](src/engine_adapters/utils/) for the C ABI. C++ owns directory
plans, conflict UI and scheduling. Copy preserves symlinks. Move prefers native
rename and falls back only across filesystems. Overwrite replaces a destination
symlink without following it. Shared transaction enums do not grant direct
access to the lower-level seam.

**Scaling and caching.** The scaler submits one frame at a time. Rust resamples
packed RGB32 or premultiplied ARGB32 buffers. Qt handles pixel art, fast scaling,
high bit depths and interactive previews. Request full enlarged frames only
when they fit the viewport. The default viewer sharpens opaque 8-bit reductions.
Respect a saved `scalingFilter` and keep display sharpening out of saved edits.

Cache leases pin entries against eviction. Jobs own image values independently.
The scaler keeps leases in its running and buffered slots. Shared pin tokens
must be safe to destroy after the cache is gone.

**Codec and ABI boundaries.** Keep Exiv2 private to `qimgv_codec_adapter`.
Expose Qt values through `codec_adapter_api` and preserve recoverable codec
fallbacks. The independent `qimgv_image_backend` uses Qt Core and Gui for image
output. Keep Widgets, Settings and load-policy capture outside it. See
[layer roots](src/tests/layer_roots.py) and [compiler checks](src/tests/layer_compile.py).

`qimgv_engine_seam` uses `-fno-exceptions` for synchronous file and PNG calls.
Use trivial borrowed views and typed `noexcept` sink/context pairs. Validate
spans and exactly one file result. Preserve domain status, native errors and
payloads. The seam must never allocate, own Qt objects or retain callbacks.

The compile flag applies only to this target. Keep Qt conversions and cleanup
in `engine_adapters`. Wrap file and PNG callbacks with `CallbackBoundary::invoke`.
Engine notifications have a separate exception barrier. Never unwind through
a C callback. Fail fast on allocation failures, unexpected exceptions or
protocol violations. Rust's `catch_unwind` only catches unwinding Rust panics.

**Bind edits to the displayed still image and engine row.** Serialize transforms,
undo and saves per file. A JPEG preview retains the encoded input for full-size
editing. Keep unsaved pixels in memory. If the row disappears, retain them for
explicit export to a new PNG or discard. Temporary PNGs live as long as their
consumers. A directory addition alone must not open a document.

**Guard source replacement.** Carry the SHA-256 digest of the encoded input,
including metadata, with the decoded still and its edits. For an in-place save,
[SaveJob](src/model/components/savejob.cpp) checks the captured source before
encoding and rechecks the path immediately before commit. A writer can still
intervene after the final check. When saving edits to a different path,
**Save As** checks the source once to decide whether to reuse its metadata.
This check does not guard an unrelated destination against concurrent writes.
On source mismatch, preserve the edit and allow only a new PNG without copying
metadata from the changed file.

Wait for requested refreshes before save completion. A replacement row must
never inherit an old refresh. After an in-place save, queued work may use only
a full-resolution image whose digest matches the committed output bytes.

`DocumentOperations::requestFullPixels` returns `false` for synchronous rejection.
An accepted request queues one result while both owner and receiver live and
stays busy through its callback, including modal UI calls.

## Tests and analysis

Before a PR, run the [shared functional check](#build-run-and-install). During
iteration, `check-<suite>` builds and runs a suite. Use CTest directly to rerun
an already-built case.

```bash
cmake --build build/linux --target check-crop_tests --parallel 4
ctest --preset linux --no-tests=error -R '^TestCrop\.cropEntryPreservesFramedView$'
```

Each GoogleTest case runs in its own CTest process. Discovery, suite targets
and the full check share the test environment and [timeouts](cmake/TestTimeouts.cmake).
Release workers before the process timeout, even after early assertion failure.
Use `EXPECT_*`, `ASSERT_*` and `ASSERT_TRY_TRUE_TIMEOUT` or `ASSERT_TRY_EQ_TIMEOUT`
for event loops. [gtest_qt.h](src/tests/gtest_qt.h) rejects QTest macros because
they can report to a missing result object.

- A new check should catch a plausible regression beyond existing safeguards.
  Use an independent fixture or contract for expected results. Retire redundant
  checks. Use `TEST_P` for case tables and verify each new test by name.
- Register the same tests on both platforms. Explain capability skips, use
  `coretest::Capability` for permission probes and substitute fixtures only when
  the filesystem cannot represent the canonical ones.
- Isolate runs with `QIMGV_CONF_DIR` and `QIMGV_CACHE_DIR`. An explicit `cacheDir`
  setting takes precedence.

### Static analysis and feedback frequency

**While editing**, use a development preset for incremental Clazy and clang-tidy.

```bash
python3 scripts/checks.py feedback dev-linux
```

On Windows use `dev-windows-clang64`. This configures the tree and analyzes
sources as Ninja recompiles them for the application, enabled player, tests,
startup probe and benchmark. Run affected `check-<suite>` targets in the same
tree to reuse the work. Header changes follow dependencies. Adding or removing
a header can invalidate every native analysis command.

For analysis rules or reporting changes, run the relevant `ANALYSIS_*` and
`CHECK_INFRASTRUCTURE` tests. Reconfigure after toolchain changes, rebuild from
scratch after external include layout changes and check analyzer compatibility
with the full gate.

**Full analysis** runs in Linux and Windows CI. Shared local presets omit the
whole-tree `LINT` test by default. The full gate runs Clazy, configured clang-tidy
checks and Cppcheck for each compilation configuration. Tool failures, malformed
output, incomplete coverage and baseline mismatches fail it. Compiler diagnostics
are enforced separately.

Configure a regular preset first, then use either entry point.

```bash
cmake --build build/linux --target analysis-full --parallel 4
python3 scripts/analysis_full.py build/linux
```

Both refresh `analysis-inputs` through Ninja, including module maps, BMIs and Qt
generated files. A cold run can compile objects and link runtime dependencies.
It skips test links, discovery and execution. Each full run bypasses analyzer
caches. Development presets would also run inline checks on recompiled objects.

Both modes check that the Clazy module exposes level 0/1 checks. A module can
load without registering them on MSYS2 CLANG64.

- [Native feedback](cmake/StaticAnalysis.cmake) uses a compatible clang-tidy
  module or a probed Clazy compiler plugin alongside clang-tidy. Configuration
  fails if neither works. `QIMGV_CLAZY_TIDY_PLUGIN` selects the CMake module path.
- [Standalone lint](scripts/lint.py) runs Clazy and clang-tidy separately when
  the configured module is missing or incompatible. An invalid explicit
  `--clazy-plugin` fails. Use `--separate-clang-tools` to force separate passes.
  For non-ASCII Windows paths the driver uses a Clazy response file and an
  isolated Cppcheck copy with the MSYS2 `bin/../share/cppcheck` layout.

**Focused lint** checks selected sources in all their configurations.

```bash
python3 scripts/lint.py build/linux --profile full --show-sites --files src/model/components/savejob.cpp
python3 scripts/lint.py build/linux --changed
```

The driver refreshes the Ninja manifest and builds selected objects with their
dependencies. `--changed` compares against `origin/rustcore` and rejects
header-only changes. `--files` and `--changed` are mutually exclusive and cannot
use `--gate`. The `review` profile omits the full bugprone checks. Revisit the
Cppcheck 2.19 fmt workaround when updating the pinned spdlog dependency.

To include the full gate in CTest, opt in at configure time.

```bash
cmake --preset linux -DLINT_TESTS=ON
ctest --test-dir build/linux -R '^LINT$' -V
```

The `LINT` test and `analysis-full` use [analysis_full.py](scripts/analysis_full.py).
Direct CTest runs prepare inputs automatically. `LINT_TESTS=ON` requires the
full profile. GitHub branch protection is managed separately.

| Report | Location |
| --- | --- |
| Full or focused analysis | `<build-dir>/analysis/full-report.json` or `feedback-report.json` |
| CTest counts, time and JUnit details | `<build-dir>/analysis/functional-report.json` and adjacent files |
| Native analysis invocations | `<build-dir>/analysis/incremental/` |
| Budgeted checks | `build/check-reports/{check,feedback}-<preset>.json` and `incremental/` |

Native counts cover invoked commands only, including valid no-op builds. Ninja
moves an earlier pass to `analysis/previous-full.json` before shared producers
run. A `running` report is incomplete. Wait for CTest to exit and inspect
`Testing/Temporary/LastTest.log` on failure. Use functional checks for Rust/FFI.

Ninja tracks timestamps. Touch and rebuild restored sources with old timestamps.
If a Qt generated include was deleted but the autogen timestamp survived, remove
the affected `<target>_autogen/timestamp` and retry.

### Local contract diagnostics

[BOUNDARY_COMPILE](src/tests/boundary_compile.py) compiles WorkerPool and lock
probes with `-Werror=thread-safety`. The annotations check guarded state across
waits and unlocks. They cannot establish deadlock freedom or QObject affinity.

Keep required operations outside assertions. The [assertion check](src/tests/assert_contract.py)
runs clang-tidy's `bugprone-assert-side-effect` with `QT_FORCE_ASSERTS` and
`-UNDEBUG` for each owned production compile command. It covers only active
branches and cannot prove arbitrary function calls pure.

### Sanitizers and Miri

Linux instruments C++ with ASan and UBSan. Rust, its dependencies and standard
library use ASan with the same Clang runtime. `ENGINE_RUST` runs those workspace
tests in an isolated Cargo directory. UBSan diagnostics fail the gate.

```bash
rustup toolchain install nightly-2026-11-05 --component rust-src,clippy,rustfmt
cmake --preset asan
cmake --build --preset check-asan --parallel 4
```

```bash
rustup component add miri --toolchain nightly
cmake --preset miri
cmake --build --preset check-miri --parallel 4
```

Miri checks the pure Rust layer and a race self-check. CI runs only `MIRI` under
this preset. Local `check-miri` also runs the other registered checks.

The scheduled Windows CLANG64 check instruments targeted C++ suites with ASan
and UBSan. Rust's GNU target lacks ASan support, so the engine builds normally.

```bash
cmake --preset windows-asan
cmake --build --preset windows-asan --parallel 4
ctest --test-dir build/windows-asan --output-on-failure --no-tests=error \
  -L '^suite_(engine_contract_tests|boundary_tests|fileops_service_tests|core_fileops_tests)$'
```

<a name="fuzzing-coverage-and-scheduled-reports"></a>

### Fuzzing and Rust coverage

Install cargo-fuzz and the pinned nightly with `rust-src` for the `fuzz` preset.

```bash
cargo install cargo-fuzz --locked --version 0.13.2
rustup toolchain install nightly-2026-11-05 --component rust-src
python3 scripts/fuzz.py --seconds 60
```

[fuzz.py](scripts/fuzz.py) copies [seeds](fuzz/seeds/README.md) into
`build/fuzz/corpus` and runs Rust PNG decoding, C++ listing parsing and Rust/Qt
PNG differential tests. Use `--targets` or `--skip-build` for local iteration.
The functional gate replays seeds through `engine_stack_tests` without building
fuzz targets. Longer runs are local or scheduled.

For Rust workspace coverage, use the toolchain's LLVM tools.

```bash
rustup component add llvm-tools
python3 scripts/coverage.py
```

[coverage.py](scripts/coverage.py) merges instrumented profiles and exports
`build/coverage/coverage-summary.json`. Scheduled and manual CI publish the
Rust-only `rust-coverage-report` artifact and run separate bounded fuzz jobs.

## Performance and desktop validation

Follow the [benchmark instructions](docs/PERFORMANCE.md) for workloads, tracing
and metric boundaries. `BENCHMARK_REPORT` checks report structure with real
fixtures. CTest enforces no timing threshold.

Complete the [desktop checklist](docs/DESKTOP_ACCEPTANCE.md) for each package.
Offscreen suites and view delivery timings cannot verify desktop presentation.

## Release packages

The [AppImage job](.github/workflows/ci.yml) builds on Ubuntu 22.04 and bundles
Qt, translations, the engine, exiv2, libmpv and standalone mpv for thumbnails.
[Symbol verification](scripts/check_debug_symbols.py) requires readable debug
symbols in the executable or a matching separate file.

For a Windows x64 installer, install `windeployqt`, `llvm-readobj` and Inno Setup
alongside the CLANG64 dependencies. Put `ISCC.exe` on `PATH` or set `ISCC` to its
full Windows path.

```bash
cmake --preset windows-clang64
cmake --build --preset check-windows-clang64 --parallel 4
cmake --build --preset package-windows-clang64 --parallel 4
```

[Windows packaging](scripts/package_windows.py) reuses checked binaries. It
writes the installer, checksum and verification JSON to `build/windows-clang64/dist/`
for the `windows-installer` artifact. Include the source revision, dependency and
license inventories, offline Rust notices and [supplemental notices](packaging/windows/notices/).

Verification checks PE imports and exercises installation in a fresh path with
spaces, without the developer toolchain on `PATH`. It covers codecs, translations,
player loading, mpv extraction, missing Qt, upgrades and uninstall. Windows CI
enables `-DQIMGV_PACKAGE_NATIVE_TEST=ON` for visible startup on a desktop.
See [Windows installation](README.md#windows) for user data and upgrade behavior.

Tags must match [appversion.cpp](src/base/appversion.cpp).
[release_version.py](scripts/release_version.py) supplies both package versions.
After platform gates and packages succeed, CI creates a **draft** release with
both packages, checksums, verification evidence and exact tagged source. Reruns
may update drafts but leave published assets untouched.
Check navigation and video playback on real Linux/Windows desktops before
publishing with `gh release edit <tag> --draft=false`.
