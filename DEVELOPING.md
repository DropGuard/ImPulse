# Developing ImPulse

This guide covers setup, development contracts, verification and packaging.
[AGENTS.md](AGENTS.md) describes editing discipline;
[CMakePresets.json](CMakePresets.json) defines shared builds and gates.
Structural rules live in [architecture_rules.py](src/tests/architecture_rules.py)
and the CTest layer checks; consult them rather than duplicating their rules.
Distro packages named `qimgv` install upstream, not this fork.

## Requirements and platforms

Requirements: CMake ≥ 4.2, Ninja ≥ 1.11, Clang ≥ 16 with matching
`clang-scan-deps` for C++20 named modules, Qt ≥ 6.9, Python and Rust
with rustfmt and Clippy. [Corrosion](https://github.com/corrosion-rs/corrosion)
is fetched by CMake and runs Cargo inside the build. Native dependencies are
exiv2, libmpv and GoogleTest/GoogleMock. Analysis also uses clang-tidy,
clazy and cppcheck. Feature switches live in [CMakeLists.txt](CMakeLists.txt).

### Linux

On a distro with Qt ≥ 6.9:

```bash
sudo apt install build-essential cmake ninja-build libgl1-mesa-dev libxkbcommon-dev \
                 qt6-base-dev qt6-tools-dev libqt6svg6-dev \
                 libexiv2-dev libmpv-dev libgtest-dev libgmock-dev
```

The `linux`, `dev-linux`, `asan` and `miri` presets use the distro's modular
LLVM 21 packages (Ubuntu 26.04 is the CI baseline). Install only the compiler,
compiler-rt, LLVM tools and analysis tools with their required dependencies:

```bash
sudo apt install --no-install-recommends clang-21 libclang-rt-21-dev llvm-21 \
                 clang-format-21 clang-tidy-21 clazy cppcheck
sudo ln -sf /usr/bin/clang-format-21 /usr/local/bin/clang-format
sudo ln -sf /usr/bin/clang-tidy-21 /usr/local/bin/clang-tidy
bash scripts/record-linux-toolchain.sh
```

The presets select `/usr/lib/llvm-21/bin/clang` and `clang++`; `llvm-21` supplies
`llvm-symbolizer` beside them for sanitizer reports. compiler-rt must come from
the same distro version as Clang. Clazy's plugin and clang-tidy must share their
LLVM ABI; the Ubuntu 26.04 Clazy package uses LLVM 21. Check the unversioned
`clang-format` and `clang-tidy` commands resolve to 21. This preserves the existing
analysis rules without installing the complete upstream LLVM SDK, Flang or MLIR.
The build does not require lld or LLVM development/static libraries.

CI records package versions, compiler/resource paths and the ASan runtime hash
with `record-linux-toolchain.sh`. Linux and MSYS2 Windows each use their native
package ecosystem; they do not need the same Clang patch version. Another local
compiler can be selected in ignored `CMakeUserPresets.json` or on the CMake
command line. The shared Linux presets use Clang 21 with libstdc++ and the
matching `clang-scan-deps` included in Ubuntu's `clang-21` package.
The optional `install-llvm-release.sh` remains available for verified upstream
release experiments; normal builds and CI do not download that full archive.

After replacing a compiler, configure each affected existing tree with
`cmake --preset linux --fresh` (or `dev-linux`, `asan`, `miri`) before building.
This clears compiler and symbolizer detection from previous installations.
Keep compiler-rt paired with the selected compiler; do not substitute a runtime
with `LD_PRELOAD` or `-resource-dir`.

### Windows: MSYS2 CLANG64

Build from an **MSYS2 CLANG64** shell with its `bin` first on `PATH`. All native
packages, including Qt, exiv2, libmpv and analysis tools, must come from
CLANG64: mixing UCRT64, MINGW64 or MSVC libraries breaks the runtime ABI.
The package list is maintained in [windows-ci.yml](.github/workflows/windows-ci.yml).
Keep Clang and compiler-rt at the same upstream version in that repository;
Windows CI records package, compiler and runtime evidence. Check that
`/clang64/bin/clang-scan-deps --version` matches the CLANG64 compiler.

Rust uses `x86_64-pc-windows-gnullvm`, selected by `windows-clang64`.
With rustup, point `-DRust_COMPILER=…/rustc.exe -DRust_CARGO=…/cargo.exe` at the
toolchain's own binaries, not proxies. After relocating a toolchain, clear
cached detection with `-U 'Rust_*'` before setting new paths. The GNU Rust target
requires GCC runtime libraries outside the supported CLANG64 environment.

Windows file operations must respect sharing and delete-pending semantics:
probe access with an actual open, use full-sharing reads that close before
returning, and use a platform replacement operation when replacing a target.
Names may be case-insensitive and timestamps may collide; neither a path's
spelling nor its timestamp alone establishes file identity or unchanged content.
Watcher cancellation must drain pending notifications with a bounded wait.

## Build, run and install

For a daily Linux install or update after toolchain setup, run:

```bash
./install_linux.sh
```

Run it as your normal user. It builds the application, translations and enabled
player plugin in `build/linux`, then uses `sudo` to install under `/usr/local`.
Restart ImPulse after updating.

To run the full checks and try the build without installing:

```bash
cmake --preset linux
cmake --build --preset check-linux --parallel 4
build/linux/src/impulse /path/to/image-or-directory
```

On Windows, substitute `windows-clang64` and `check-windows-clang64`; the binary
is `build/windows-clang64/src/impulse.exe`. `check-linux`, `check-windows-clang64`,
and `check-asan` build the application and tests, then run the registered suites and gates.
Local presets omit whole-tree static analysis. CI explicitly adds the `full`
profile for every PR, branch push, weekly, manual and release-tag run.
Use `python3 scripts/checks.py check linux` (or `windows-clang64`) for a
budgeted build and complete functional check. `QIMGV_JOBS` is the shared positive
integer CPU override; the default is half the available CPUs, at least one,
with a conservative available-memory cap on Linux and Windows. Heavy analyzer
and Cargo CTest checks run exclusively; ordinary tests retain parallelism.
Native compile/analysis edges also use a Ninja pool; nested Cargo builds use one
worker. This bounds one invocation, not unrelated terminals. `LINT_JOBS` may
only lower the AST pass budget. Direct `cmake --parallel` remains an explicit
build override; the budgeted entry is recommended for daily use. Optional tools skipped by the gate are reported by name.

Keep Qt paths, compiler launchers, install prefixes and local environment in
ignored `CMakeUserPresets.json` or command-line options. Start with
[CMakeUserPresets.json.example](CMakeUserPresets.json.example): `local-linux` /
`check-local-linux` and the Windows equivalents use separate local build trees.
Set `CMAKE_PREFIX_PATH` for another Qt installation. When changing compilers
in an existing tree, use `cmake --preset linux --fresh` to preserve preset choices.

For a user-only install, run these commands instead of the system installer:

```bash
cmake --preset linux -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build --preset linux --target impulse-runtime
cmake --install build/linux
```

Use the same preset directory for building and installing. In an older checkout,
`build/` may still contain a working install script from before the preset
migration. `cmake --install build` runs that script without rebuilding or
looking in `build/linux/`, so it can silently reinstall an older executable.

Qt messages keep Qt category filtering and reach a synchronous spdlog rotating
sink under the cache `logs/` directory, retaining severity, category and thread ID.
Each session retains its latest four 5 MiB parts rather than stopping at capacity;
startup prunes older application parts. Sink errors go directly to stderr. Install
once at startup; the process sink remains alive for late destructor messages.
CMake fetches SHA256-pinned spdlog with bundled fmt, header-only and private to the
model; its MIT notices are installed with the application (no extra runtime DLL).

At startup the composition root calls `Observability::installLogging` (`src/app/
observability.cpp`), which installs `FileLog`, registers `FileLog::rustSink()`
with the engine before the first engine starts. The stack-owned `Diagnostics::Session`
in `main` starts next and is destroyed after Core. Rust workers pass borrowed UTF-8 module names and messages to the same
synchronous sink. The callback runs on the reporting thread, so release
engine state locks before logging. Rust records carry their original targets
such as `[qimgv_engine::scan]`. Text logs can contain full paths.

Rust defaults to `warn`. In the viewer `QIMGV_DEBUG=1` selects
`warn,qimgv_engine=debug`. Set `QIMGV_RUST_LOG` to override that filter, for
example `QIMGV_RUST_LOG=warn,qimgv_engine::scan=debug` or `QIMGV_RUST_LOG=off`.
Qt categories use `QT_LOGGING_RULES` independently. Standalone engine users
get `env_logger` on stderr. An existing host logger takes precedence.
`QIMGV_ENGINE_TRACE` controls the separate opt-in event trace.

Successful sink registration also chains the existing Rust panic hook.
`qimgv_engine::panic` records the thread, source location and reason at error
level, including for panics caught at the ABI. Set `RUST_BACKTRACE=1` before
launch to include a stack trace. The same Rust filter applies to panic records.
In guarded directory operations the hook captures the report immediately and
forwards it to the session file after the state lock is released.

On Linux, `FileLog::install` also arms a fatal-signal marker for `SIGSEGV`,
`SIGBUS`, `SIGILL`, `SIGFPE` and `SIGABRT`. The handler is async-signal-safe and
appends one line to the same session log before restoring the default action:

```text
--- impulse fatal signal SIGSEGV(11) code=1 addr=0x0 pc=0x... tid=... ---
```

On Windows, the same hook records unhandled exceptions through
`SetUnhandledExceptionFilter` in a matching line:

```text
--- impulse fatal exception ACCESS_VIOLATION(0xc0000005) pc=0x... tid=... ---
```

Handlers already owned by another runtime (for example an ASan build) are left
untouched. The marker identifies the fatal signal or exception and faulting
instruction; full stacks still come from the system core dump (`coredumpctl
info`) or the sanitizer report. The marker is not a crash reporter and does not
allocate or take locks.

Run `QIMGV_DIR_TRACE=1 QIMGV_STALL_MS=50 build/linux/src/impulse /path/to/folder`
to diagnose a slow first open. The session log path appears on stderr at startup.
`[dir-trace]` lines track target lookup, listing notices, snapshot export and
parsing, model updates, navigation and thumbnail batches. `metadata-ms` measures
file `DirEntry::metadata()` calls within `scan-ms`. `queue-ms` measures the time
from engine publication to Qt reading the notice. `listing-signal-ms` includes
synchronous view updates. Match thumbnail results by batch number, since a new
request can cancel an older batch. `[stall]` reports long GUI event handlers.

For desktop launches on Linux, copy the installed `impulse.desktop` into
`~/.local/share/applications/` and set its `Exec` line to
`Exec=env QIMGV_DEBUG=1 QIMGV_DIR_TRACE=1 QIMGV_STALL_MS=50 impulse %f`.
This enables debug timings for decoding and directory navigation plus GUI
events lasting at least 50 ms. The session header records the executable path
and version. Decoder logs include full image paths. Remove the local override
to use the installed desktop entry again.

### Local latency metrics and Perfetto captures

`QIMGV_DIAGNOSTICS=1` enables recording independently of debug logging.
When unset it follows `QIMGV_DEBUG=1`. Set `QIMGV_DIAGNOSTICS=0` to keep
debug logging alone. The recorder runs in Release builds and writes under
`diagnostics/` in the application cache. Each file type retains ten recent
files. The diagnostic JSON uses fixed event names and numeric context only.

* `*.metrics.json` contains cumulative event counts and fixed-bucket latency
  statistics at capture and normal exit. Percentiles are bucket upper bounds
  capped at the observed maximum. Durations use microseconds. Cache hits and
  misses count target lookups in the navigation preload window.
* `*.trace.json` opens in [Perfetto](https://ui.perfetto.dev/). The recorder
  holds the last 16,384 events. A background thread saves the current ring on
  a trigger and refreshes it five seconds later or at exit. If the entire ring
  turns over during that window, the refresh gets a separate file.

The `Loader result delivery` metric measures from worker result publication to
the Loader's queued Qt callback. It applies to ordinary loads and request-bound
reload continuations. The `Loader job` span includes decode, EXIF tags and
result publication, so this delivery interval is separate from worker time.

The recorder watches the oldest queued command (200 ms), navigation to view
delivery (500 ms), and named open to first delivery or row acceptance (1 s)
even while the GUI is blocked. Completed foreground queue waits (100 ms),
scaler jobs (500 ms) and reported GUI stalls (100 ms) also trigger capture.
`QIMGV_STALL_MS` controls which GUI events StallWatch reports. Delivery ends
when the view accepts pixels or a playback request. Physical presentation
and work before `main` require a system profiler.

In Perfetto, tracks separate overlapping operations. `args.thread` identifies
the reporting thread within the process. For `View delivered`, `args.id` is
the request and `args.job_id` links to `args.id` on the original loader job,
including preloads. Directory samples use the engine session ID. Their
`args.sample_us` comes from Rust durations measured in whole milliseconds at
the notice boundary. Metadata time is included in scan time. To inspect waits
and completed deliveries, open the SQL query tab and run

```sql
SELECT name, ts, dur / 1e6 AS ms, extract_arg(arg_set_id, 'args.id') AS request,
       extract_arg(arg_set_id, 'args.job_id') AS job
FROM slice
WHERE name IN ('Navigation queue', 'Navigation delivery', 'View delivered')
ORDER BY ts
```

## Architecture contracts

**Named modules follow the static library graph.** Consumers import the
contract they use. Implementation units share private declarations within the
module. For example, only the input implementations see the modifier vocabulary
and only the log implementations can install the platform crash marker.

| Library | Module | Contract |
| --- | --- | --- |
| qimgv_base | `impulse.input` | Key and wheel events, binding tokens and sequences |
| qimgv_base | `impulse.runtime` | Version, build options, startup clock, thread contracts, flags and timing |
| qimgv_base | `impulse.theme` | Palette presets and persisted color roles |
| qimgv_base | `impulse.preferences` | Scalar settings, defaults, conversion, shortcut deltas and script JSON |
| qimgv_engine_adapters | `impulse.fileprimitives` | Synchronous Rust file transactions and timestamp restoration |
| qimgv_engine_adapters | `impulse.media` | Captured-byte probes, resampling and PNG text |
| qimgv_image_backend | `impulse.diagnostics` | Recording session, metrics, events and watches |
| qimgv_image_backend | `impulse.pngoutput` (private) | PNG encoding, recovery descriptions and exclusive publication |
| qimgv_model | `impulse.actions` | Registry, defaults, assignment, scope precedence and inspection keys |
| qimgv_model | `impulse.commands` | Command parsing, file substitution and desktop wallpaper dispatch |
| qimgv_model | `impulse.files` | Shared reads, transactions, output and path identity |
| qimgv_model | `impulse.documents` | Capture, classification, EXIF, digest, disk observations and mirror checks |
| qimgv_model | `impulse.images` | Still and animated decode, playback sources and UI decode permit |
| qimgv_model | `impulse.pixels` | Pixel transforms, display conversion, resampling and recoloring |
| qimgv_model | `impulse.playback` (private) | Serial animation job, frame mailbox, output budget and notification |
| qimgv_model | `impulse.listing` | Row indexing, snapshot and view differences, folder boundaries |
| qimgv_model | `impulse.logging` | Session log, rotation and engine log sink |
| qimgv_model | `impulse.thumbnails` | Shared cache, cleanup, extraction and presentation |
| qimgv_controllers | `impulse.selection` | Selected paths and clipboard source filtering |
| qimgv_widgets | `impulse.painting` | Icon loading, placement, thumbnail layout and display allocation estimates |
| qimgv_widgets | `impulse.titles` | Window title and information bar formatting from CurrentInfo |

The image and thumbnail modules keep the concrete playback types, decode
entry points and bucket table private. The signal payloads `Image` and
`ImageStatic` retain global type identity for Qt and the draft store. The
controller selection context borrows Core's state and attached presenter.
Settings owns QSettings and thread checks. The preference codec applies legacy
action removals before token deltas and calls the model's validation callback.
The registry owns binding precedence. The dialog edits a Keymap copy, and
ActionManager publishes it to the live shortcut projection. External commands
are split before path substitution and launched by their original QObject host.

Window and viewer hosts own unparented lazy proxies with `std::unique_ptr`.
The widget tree owns the overlays, which their proxies observe through QPointer.
Thumbnail delegates retain tinted pixmaps per theme and device ratio. The two
source icons use the first device ratio and are released by a QApplication
post routine before the platform integration shuts down.

The image factory imports the document capture contract, which uses the file
module. Include the value headers needed by the caller, e.g. `utils/fileopresult.h`
for a concrete file result and `sourcecontainers/documentsource.h` for a captured source.
QObject headers and by-value model members share those types with the global
module. Keep Qt definitions out of the BMI where a forward declaration suffices.
`BOUNDARY_COMPILE` checks public and private name lookup with a widget's module
map. `LAYER_COMPILE` checks the compiler's dependency records against the same
layer table as the include roots. An interface may only import layers visible
to all its clients, since P1689 does not distinguish re-exports. Implementation
units may use their target's private dependencies.

Place traditional includes before imports in consumers, for example
`#include <QString>` followed by `import impulse.input;` to call `canonicalToken()`.
In module units put Qt and library headers in the global module fragment after
`module;`. Keep MOC-facing types (including the action enums), platform macros,
the engine C ABI and plugin interfaces in headers. Linux uses libstdc++ and
CLANG64 uses libc++. Both builds use C++20.

Register cross-target `*_module.cpp` interfaces as a public `FILE_SET CXX_MODULES`.
Use a separately named `PRIVATE FILE_SET ... TYPE CXX_MODULES` for a contract
used only by its own library. Keep global forward declarations in included
headers. The global module fragment accepts preprocessing directives only. The
`.cpp` extension keeps them in the format, architecture, changed-source and
Cppcheck scans. Add each implementation unit and direct importer to the
`CXX_SCAN_FOR_MODULES` source list in its CMake directory. Ninja builds the
binary module interfaces (BMIs) before their consumers. Standalone analysis
uses the same dependency graph to refresh module maps and BMIs after interface
changes. Use a separate tree per toolchain.

**The Rust engine is the listing's only writer.** It owns directory membership,
metadata, order and file-header sniffing. The C++ mirror pulls versioned snapshots
through `DirectoryManager`; row IDs, rather than paths or positions, bind UI state.
`Engine` keeps the backing lock private. Rust consumers use `read_state()` for
a consistent read-only borrow or `export_listing()` for serialized snapshots;
neither exposes write access. Drop read guards before waits or sleeps. Compile-fail
doctests reject both direct lock access and mutation through the read-only borrow.

**Thread contracts are checked at ownership entrances.** Settings permits
single-threaded access before an application exists; display-policy capture
requires a live GUI application. Model service mutation and result delivery
require the receiving QObject's owner thread, including without an application.
`ThreadContract` in `impulse.runtime` provides always-on fail-fast checks for these programming
errors; expected operation failures remain return values. Workers and the serial
lane execute captured requests, not GUI state. A serial lane is not a GUI thread
contract. `STARTUP_THREAD_CONTRACT` and `boundary_tests` exercise these boundaries.

**WorkerPool owns C++ job execution.** Jobs run on its ordinary or serial lanes;
consumers own result staleness and cancellation policy. Priority is not a
synchronization barrier. QObject jobs transfer affinity at the pool boundary;
parent/child ownership is rejected there. Consumer continuations use explicit
queued connections with the receiving QObject as context. Destructors join
borrowed-resource jobs before QObject teardown cancels late deliveries.
`EngineBridge` destroys its joining handle before other bridge members. Scaler
jobs receive immutable pixels rather than a mutable/lazy Image model object.
See `WorkerPool`, `Core` and `AnimationSession`.

AnimationSession cancels and drains the previous generation before submitting
the new job. Only the playback implementations include the mailbox layout.
Seek invalidates obsolete decoder results by revision. Stop clears the receiver
under the mailbox lock, then releases queued pixels and wakes waiters outside
that lock. A queued notification references the state weakly. The last delivery
guard releases the decoder to prefetch, and display pixels die before their
budget lease. Add new worker implementations and interfaces to the R22 inventory
when moving code out of a job.

**Workers consume captured values.** GUI settings and display state are captured
at dispatch and carried in requests; decode workers do not query GUI state.
`DocumentInput::capture` checks a bounded prefix for MIME/video classification.
`DocumentInput::inspect` and the decoder share the captured bytes. The resulting
`DocumentInfo` carries file identity, format and metadata with the image. The Rust FFI exposes byte-based
format, dimensions, animation and raw EXIF-orientation probes. The classifier
uses Rust's shared animation checks where MIME admission agrees; Qt retains
MIME/format selection, orientation transforms and codec-specific APNG/JXL
decisions. `main` sets Qt's process-global image allocation limit before
workers start. See `LoadPolicy`, `loadpolicycapture.h`, `DocumentInfo` and `main`.

**Rust owns the migrated file and PNG parsing logic.** Per-entry file transfer
transactions and PNG text-chunk parsing cross the C ABI through the adapters in
`src/engine_adapters/utils/`; C++ retains directory plans, conflict UI and
scheduling. Directory convenience calls use the same entry semantics: copy
preserves symlinks, move prefers native rename and falls back only across
filesystems, and overwrite replaces the destination entry without following a
symlink. C++ transaction enums are shared by the Qt adapter and no-EH seam;
sharing those types does not authorize business code to bypass the adapter.
Rust does not depend on Qt. See `file_ops.rs`, `png_text.rs` and
those adapters.

**The scaler submits one frame at a time to the worker pool.** Its runnable
imports only the pixel contract for image operations. `ImageLib`
lends packed RGB32 or premultiplied ARGB32 buffers to Rust once per operation.
`fast_image_resize` uses Lanczos3 for reduction and Catmull-Rom for enlargement.
Qt handles pixel art, fast scaling, high bit depths and interactive previews.
The viewer only requests a full enlarged frame when it fits the viewport.

The default viewer filter sharpens opaque 8-bit reductions with an unsharp mask
using `libblur` for the Gaussian blur. Resampling and blur share Rayon's worker
pool. A saved `scalingFilter` takes precedence over this default. Edit operations
use the plain high-quality filter, keeping display sharpening out of saved images.

**Third-party codec objects stay inside `qimgv_codec_adapter`.** The public
`codec_adapter_api` carries Qt values, with Exiv2 headers and libraries
private to the implementation. Recoverable codec failures preserve their existing
fallback and diagnostic; allocation failure and unexpected exceptions terminate.
Layer include/whole-archive checks and the architecture vocabulary rule prevent
business code from bypassing the adapter.

**`qimgv_engine_seam` is the no-exception file/PNG protocol boundary.** This
production target uses PRIVATE `-fno-exceptions` on Clang (including Windows
CLANG64). It dispatches synchronous Rust operations, validates borrowed callback
spans and exactly-one file-result delivery, and preserves ABI status, native
errors and payloads. Its public API contains trivial borrowed views, typed
operation selectors, nodiscard status and noexcept sinks carried as typed
sink/context pairs. The pair is the opaque object handed to the Rust trampoline,
so adaptation cannot split or forget the context wrapper. It allocates nothing,
owns no Qt objects and retains no callbacks. Qt value construction/conversion,
return-value ownership and cleanup stay in the EH-enabled `engine_adapters`;
its sink barriers contain exceptions before control returns through the seam
or Rust. Expected domain errors remain payloads; allocation failure, unexpected
conversion exceptions and protocol violations fail fast. The compile option
constrains this target's TUs, not arbitrary callees: Rust exports and each sink
must independently uphold their non-unwinding contract. Include/layer rules,
production-command flag checks and throw/catch/throwing-sink compile failures
pin this boundary. Business targets and codec adapters retain EH support.

**C ABI callbacks contain C++ exceptions before returning to Rust.** PNG and
file-result callbacks use `CallbackBoundary::invoke`; the engine notification
callback has its own exception barrier. Payload construction and copying occur
inside the barrier. Normal engine status/payloads remain distinct from fatal
allocation failures or programming errors. Rust's `catch_unwind` handles Rust
unwinding panics; it cannot recover foreign exceptions or aborts. Callback
exception injection is exercised by `boundary_tests`; it does not simulate a
real allocator exhaustion.

**Cache leases protect entries from eviction, not image lifetime.** Lease copies
share a pin token; its destruction does not access the cache. `Scaler` retains
leases in its running and buffered slots while jobs own their image values.
See `Cache` and `Scaler`.

**Image output has an independent backend target.** `qimgv_image_backend` uses
Qt Core/Gui and its own project include root. `LAYER_ROOTS` constrains project
headers and `LAYER_COMPILE` rejects Settings, load-policy capture and Widgets
headers there. Qt Gui remains necessary for `QImage`. See `src/CMakeLists.txt`
and `src/tests/layer_roots.py` / `layer_compile.py`.

PngOutput creates an ImageArtifact before releasing temporary-file cleanup to
the receipt. The final consumer removes a temporary PNG. Permanent exports stage
beside the destination, clear Description and publish by exclusive rename.
EditDraftPersistence encodes recovery metadata outside the publication lock,
then commits with QSaveFile under that lock. Readers close shared snapshots
before decoding them.

**Edits persist as drafts until saved or discarded.** Drafts bind to engine row
IDs; save detects an observed source digest change and commits through
`QSaveFile`. This is not an atomic compare-and-swap against another writer. See
`DocumentOperations`, `EditDraftStore` and `SaveJob`.

Undo runs in the same per-file queue as transforms and saves. Each live draft
shares up to 32 intermediate pixel snapshots (256 MiB total per draft) in
memory. Undo stops at the oldest retained state if history was truncated.
Only the latest draft is persisted. Save, discard and detachment release the
history. Crop applies a selection in memory. Only the active unsaved edits
prompt offers Save, Save As and Discard. Its fixed shortcuts stay local to
that prompt, including when the user has rebound those keys for browsing.

Document operations for a path are ordered, and each request is judged against
the source version it captured. A successful save does not authorize unrelated
or already-running work to adopt a newer source. Save completion waits for its
required image refresh to settle. `DirectoryModel` lets a refresh hold back
ordinary loads and publish only for its path, directory epoch and file row ID.
When that identity changes, the old refresh still settles its save callbacks
and the new row can load immediately. A newer content revision of the same row
keeps those callbacks but requires a fresh decode, even if the timestamp matches.

`DocumentOperations::requestFullPixels` returns `false` on synchronous rejection
and queues one result for an accepted request while both owner and receiver
live. The request stays busy through its callback, including modal UI calls.

## Tests and analysis

The Linux and Windows gates run the full functional suite; ASan runs it with
address and undefined-behavior instrumentation. During development, use
`check-<suite>` to build and run the relevant suite. Use `ctest` directly to
rerun an already-built case.

```bash
cmake --build build/linux --target check-crop_tests --parallel 4
ctest --preset linux --no-tests=error -R '^TestCrop\.cropEntryPreservesFramedView$'
```

Each C++ GoogleTest case is a separate CTest process. Discovery, suite targets and
the full gate use the same test environment, including sanitizer options before
Qt starts. The shared test main propagates sanitizer instrumentation to each test
translation unit. Limits live in [TestTimeouts.cmake](cmake/TestTimeouts.cmake);
the inventory gate verifies suite membership, environment and budgets. Internal
waits must fail and release workers before the process timeout, including when an
assertion returns early.

Use `EXPECT_*` / `ASSERT_*` and the event-loop helpers `ASSERT_TRY_TRUE_TIMEOUT`
/ `ASSERT_TRY_EQ_TIMEOUT`. [gtest_qt.h](src/tests/gtest_qt.h) rejects QTest macros
because they can silently report to a missing result object. Both platforms
register the same tests; unsupported host capabilities produce an explained skip.
Use `coretest::Capability` for permission probes and production seams for platform
decisions. Canonical fixtures may use a substitute if the filesystem cannot
represent them. Use `TEST_P` for case tables and verify a new test by name.

Keep checks that distinguish a required behavior and a plausible regression.
Expected results need an independent fixture or contract, not another call to
the implementation. Retire redundant checks when types, ownership or a stronger
check already guarantee the behavior. Configuration/cache isolation uses
`QIMGV_CONF_DIR` / `QIMGV_CACHE_DIR`; an explicit `cacheDir` setting takes precedence.

### Static analysis and feedback frequency

For incremental Clazy and clang-tidy feedback while editing, run

```bash
python3 scripts/checks.py feedback dev-linux
```

On Windows use `python3 scripts/checks.py feedback dev-windows-clang64`.
Feedback builds the application, enabled player, C++ suites, startup probe and benchmark executable. It
analyzes sources as Ninja recompiles them and runs no test cases.

- After editing a **product or test `.cpp`**, run the affected `check-<suite>`
  target in the same build tree to reuse the work (`build/dev-linux` on Linux).
- For **shared headers**, feedback follows dependencies to consumers. Run the
  suites that exercise the changed contract. Adding or removing a project
  header can invalidate all native analysis commands.
- For **analysis rules or scripts**, run the relevant `ANALYSIS_*` tests and use
  `CHECK_INFRASTRUCTURE` for dependency or reporting changes. Native feedback
  tracks configured rules and tools. Use the full gate below to verify changes
  to whole-tree diagnostics, coverage or baselines.
- For **toolchain or SDK changes**, reconfigure affected trees. Use `--fresh`
  after replacing a compiler and rebuild from scratch if the external include
  layout changes. Run the functional check and use the full gate to verify
  analyzer compatibility.

Before a PR, run `check-linux` or `check-windows-clang64` for the full functional
suite. Local presets omit whole-tree `LINT` by default. Linux and Windows CI add
the uncached `full` analysis gate over every compilation configuration. It runs
Clazy, configured clang-tidy checks and Cppcheck. Baseline mismatches, tool
failures, malformed output and incomplete coverage fail the gate. The build
enforces compiler warnings as errors independently of the analysis baseline.

After configuring the preset, run the full analysis with either command

```bash
cmake --build build/linux --target analysis-full --parallel 4
python3 scripts/analysis_full.py build/linux
```

Both entries use `analysis-inputs`. Ninja refreshes the compilation database,
module scans, maps, BMIs and Qt generated files through their normal producers.
A cold build can compile the application and test objects and link runtime
dependencies. Preparation skips suite links, test discovery and test execution.
An unchanged build reuses the objects. Every full request runs the analyzers
again with caches bypassed. Use the regular preset for standalone analysis,
since the dev presets also run inline checks on every recompiled object.

`review` is a local shortcut. It does not certify the full bugprone profile.
Missing or incompatible Clazy clang-tidy modules use the complete standalone
Clazy and clang-tidy passes. On MSYS2 CLANG64, the installed Clazy module may
load without registering checks; this fallback is the supported Windows path.
The combined mode checks the installed level 0/1 Clazy check set before use.
Set `QIMGV_CLAZY_TIDY_PLUGIN` when a specific module is needed. An explicitly
requested invalid module is an error. For non-ASCII Windows paths, the lint
driver passes Clazy arguments through a UTF-8 response file and runs an isolated
Cppcheck copy with a UTF-8 active-code-page manifest. This requires the MSYS2
`bin/../share/cppcheck` configuration layout; installed tools remain untouched.

For a selected source and all its configurations, use the explicit local mode:

```bash
python3 scripts/lint.py build/linux --profile full --show-sites --files src/model/components/savejob.cpp
python3 scripts/lint.py build/linux --changed
```

The driver refreshes the Ninja manifest before selecting sources and requests
the matching object files with their transitive build dependencies. A build
failure stops analysis and propagates to the caller.

`--files` and `--changed` are local feedback only and cannot be combined with
`--gate` or each other. `--changed` selects compilation-database sources changed
since `origin/rustcore`; header-only changes are rejected. Cppcheck may replay
its native cache for non-gate runs; gate runs always use current locations.

The pinned spdlog/fmt sources are external analysis scope. Cppcheck uses their
active header configuration, with one exact-site workaround for its 2.19 false
positive on fmt's back-inserter container reference. Project diagnostics and
parser errors still fail the gate; update the workaround when changing spdlog.

The shared CTest lint entry is opt-in:

```bash
cmake --preset linux -DLINT_TESTS=ON
ctest --test-dir build/linux -R '^LINT$' -V
```

The `analysis-full` build target and CTest `LINT` use the same fixed
`analysis_full.py` entry. Direct CTest runs prepare inputs automatically.
When invoked through `check` or `analysis-full`, the enclosing build already
provides the inputs. `LINT_TESTS=ON` rejects a review profile.
CI requirements for merging still need GitHub required checks/rulesets; repository
contracts do not configure remote branch protection.

Reports live in `<build-dir>/analysis/full-report.json`, or
`feedback-report.json` for direct local lint. Functional runs record expected/completed
CTest counts and wall time in `<build-dir>/analysis/functional-report.json`, with
JUnit details beside it. Native invocations record commands,
status and wall time in `<build-dir>/analysis/incremental/`. The budgeted feedback
entry groups invocation reports under `build/check-reports/incremental/` and writes
its scope/budget/stage report to `build/check-reports/feedback-<preset>.json`;
functional checks use `check-<preset>.json`. Counts for feedback describe invoked
native edges, including a valid no-op build, and never certify whole-tree coverage.
Before shared producers run, Ninja moves an existing successful full report to
`analysis/previous-full.json` so a failed compile cannot leave a current pass.
This also applies to ordinary builds that visit those producers, even when
all objects are current. A hard kill can leave a `running` report, which is
incomplete. No process-tree peak memory is claimed.
Use the functional check for Rust/FFI contracts. Ninja relies on timestamps, so
touch and rebuild sources restored with old modification times.
If a generated Qt include was manually deleted while its autogen timestamp
survived, remove the affected `<target>_autogen/timestamp` and rerun the same
analysis command to let CMake recreate the missing include.

Keep the process alive until CTest exits and inspect `Testing/Temporary/LastTest.log`
when diagnosing a failure.

### Local contract diagnostics

`BOUNDARY_COMPILE` runs actual production compiler flags against positive and
negative WorkerPool lock examples, including wait and explicit unlock/relock.
The Clang capability pilot covers the pool registry, retirement and observation
counts through `PoolMutex`/`PoolLock`; condition-variable waits release and
reacquire the same underlying mutex. Only the WorkerPool source enables
`-Wthread-safety`, initially without promoting it to a global error. The contract
probes use `-Werror=thread-safety`.
This does not prove QObject affinity, Rust single-writer ownership or deadlock
freedom. The same check compiles the real WorkerPool source with
`-Werror=thread-safety`, in addition to its negative probes.

`BOUNDARY_COMPILE` uses the standard clang-tidy `bugprone-assert-side-effect`
rule as the only judge of assertion side effects. Its thin adapter runs that
single rule on every owned production compilation-database entry with
`QT_FORCE_ASSERTS` (Qt's supported assertion override) and `-UNDEBUG` for standard
assertions. The original `QT_NO_DEBUG` remains intact. This extra AST pass is
necessary because the rule does not diagnose Qt's disabled Release assertions.
Clang resolves
active headers, macro includes and platform branches; no custom include walk
or assertion-site heuristic is used. All configured production entries are
checked, including repeated sources under different flags. Header branches
inactive in this build still require the corresponding platform/configuration.
The cost is one extra rule-only AST pass per production entry, bounded by the
shared lint process budget. Qt macro positive/negative examples use a macro
include and two preprocessor configurations, plus an assertion-free TU.
The rule does not prove arbitrary function-call purity. Keep required operations
outside assertions in every configuration.

### Sanitizers and Miri

C++ uses ASan+UBSan; Rust, its dependencies and standard library use ASan
with the same Clang runtime. `ENGINE_RUST` runs the workspace tests with those
flags in an isolated Cargo directory. UBSan diagnostics fail the gate.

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

Miri checks the pure Rust layer and an armed race self-check. CI runs only `MIRI`
under this preset; local `check-miri` also runs the other registered checks.

Windows CLANG64 supports ASan+UBSan for C++ through the `windows-asan` preset.
Rust's GNU target does not support its address sanitizer, so that preset
instruments the C++ side only and keeps the Rust engine in its normal build.
The preset builds the targeted suites and the scheduled Windows workflow runs
them with:

```bash
cmake --preset windows-asan
cmake --build --preset windows-asan --parallel 4
ctest --test-dir build/windows-asan --output-on-failure --no-tests=error \
  -L '^suite_(engine_contract_tests|boundary_tests|fileops_service_tests|core_fileops_tests)$'
```

### Fuzzing and Rust coverage

Install the pinned fuzz tool and the nightly toolchain with `rust-src`; the C++
targets use the `fuzz` preset (Clang, ASan+UBSan, libFuzzer):

```bash
cargo install cargo-fuzz --locked --version 0.13.2
rustup toolchain install nightly-2026-11-05 --component rust-src
python3 scripts/fuzz.py --seconds 60
```

Seed inputs live under `fuzz/seeds/png` and `fuzz/seeds/listing`.
`scripts/fuzz.py` copies them into each build corpus, and `engine_stack_tests`
replays them through the production decode and listing paths so a crashing
seed fails the ordinary gate without building the fuzz targets.

`scripts/fuzz.py` creates seed corpora under `build/fuzz/corpus`, runs the Rust
PNG direct-decoder target through cargo-fuzz, and builds/runs the C++ listing
wire parser and Rust/Qt PNG differential fuzzers with the `fuzz` preset. Use
`--targets` or `--skip-build` for focused local loops. Long runs are local or
scheduled, not merge gates.

```bash
rustup component add llvm-tools
python3 scripts/coverage.py
```

`scripts/coverage.py` instruments the Rust workspace tests with
`-Cinstrument-coverage`, merges profiles with the Rust toolchain's `llvm-profdata`
and exports the summary with `llvm-cov`. Scheduled and manual CI runs publish
`build/coverage/coverage-summary.json` as `rust-coverage-report` from the
`rust-coverage` job. The report covers Rust only. The separate `fuzz` job
runs short bounded fuzz sessions.

## Performance and desktop validation

Run `python3 scripts/benchmark.py --output build/benchmarks/<new-name>` after
configuring the Release build. The runner builds its instrument, retains fixture
hashes, raw process samples, build identity and memory measurements, and reports
first delivery, directory readiness and continuous navigation. See
[docs/PERFORMANCE.md](docs/PERFORMANCE.md) for metric boundaries, repeatability,
large-image runs and comparison instructions. `BENCHMARK_REPORT` checks the
report contract with small real fixtures; timing thresholds are not CTest gates.
Add `--trace` for per-path scheduling, queue, capture, metadata and static-reader
diagnostics in the child logs. Tracing adds overhead and stays off in normal
baselines. Reports also group navigation by extension and record command/window
call durations. PNG fixtures use the Qt codec default; `--png-quality 90`
reproduces the initial reports' unusually large legacy PNG encoding.

Use [docs/DESKTOP_ACCEPTANCE.md](docs/DESKTOP_ACCEPTANCE.md) for native window,
input, playback, editing and package acceptance. Offscreen suites and Core view
delivery measurements do not replace desktop presentation checks. Record the
platform, source/package identity and each untested capability before release.

## Release packages

The `appimage` job in [ci.yml](.github/workflows/ci.yml) bundles the engine,
exiv2, libmpv and standalone mpv for thumbnails, with translations beside the
executable. It builds inside Ubuntu 22.04 with LLVM's Jammy Clang 21 and
scanner, the distro's GCC 12 libstdc++ headers and runtime, and CMake and Ninja
from the Qt installer virtual environment. The workflow runs
`python3 scripts/check_debug_symbols.py AppDir/usr/bin/impulse` after deployment
so a stripped release binary fails unless a matching separate debug file is
supplied; core-dump stacks stay readable.

Windows builds an x64 Inno Setup installer using CLANG64 dependencies plus
`windeployqt`, `llvm-readobj`, Python and the official Inno Setup compiler.
Put `ISCC.exe` on `PATH` or set `ISCC` to its full Windows path, then run:

```bash
cmake --preset windows-clang64
cmake --build --preset check-windows-clang64 --parallel 4
cmake --build --preset package-windows-clang64 --parallel 4
```

The shared gate runs once. `package-windows-clang64` reuses its binaries and
verifies the package without rerunning CTest or lint. Outputs in
`build/windows-clang64/dist/` are `ImPulse-<version>-windows-x86_64-setup.exe`,
its `.exe.sha256` and `.verification.json`; these form the `windows-installer`
CI artifact. Packages include dependency/license inventories, locked offline
Rust notices and the source revision, without a second dependency lockfile.
Supplemental notices live in [packaging/windows/notices](packaging/windows/notices/).

Verification checks bundled PE imports, then installs into a fresh path with
spaces and runs without the developer toolchain on `PATH`. It covers version,
codecs, translations, player loading, mpv extraction, missing-Qt detection,
upgrade and uninstall. `-DQIMGV_PACKAGE_NATIVE_TEST=ON` adds visible startup
validation and requires a desktop; Windows CI enables it.

The installer defaults to `%LOCALAPPDATA%\Programs\ImPulse`, needs no admin
rights and registers no file associations. Close ImPulse before upgrading into
the same destination. Upgrade/uninstall preserves `bin/conf` and `bin/cache`,
including drafts; uninstall through Windows Settings.

Tags must match [appversion.cpp](src/base/appversion.cpp);
[release_version.py](scripts/release_version.py) supplies both package versions.
After platform gates and packages succeed, CI creates a **draft** release with
both packages, checksums, verification evidence and exact tagged source. Reruns
may update drafts but leave published assets untouched.
Check navigation and video playback on real Linux/Windows desktops before
publishing with `gh release edit <tag> --draft=false`.
