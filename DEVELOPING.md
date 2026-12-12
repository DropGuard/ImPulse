# Developing ImPulse

This guide covers setup, development contracts, verification and packaging.
[AGENTS.md](AGENTS.md) describes editing discipline;
[CMakePresets.json](CMakePresets.json) defines shared builds and gates.
Structural rules live in [architecture_rules.py](src/tests/architecture_rules.py)
and the CTest layer checks; consult them rather than duplicating their rules.
Distro packages named `qimgv` install upstream, not this fork.

## Requirements and platforms

Requirements: CMake ≥ 4.2, Ninja, a C++20 compiler, Qt ≥ 6.9, Python and Rust
with rustfmt and Clippy. [Corrosion](https://github.com/corrosion-rs/corrosion)
is fetched by CMake and runs Cargo inside the build. Native dependencies are
OpenCV, exiv2, libmpv and GoogleTest/GoogleMock; analysis also uses clang-tidy,
clazy and cppcheck. Feature switches live in [CMakeLists.txt](CMakeLists.txt).

### Linux

On a distro with Qt ≥ 6.9:

```bash
sudo apt install build-essential cmake ninja-build libgl1-mesa-dev libxkbcommon-dev \
                 qt6-base-dev qt6-tools-dev libqt6svg6-dev \
                 libopencv-dev libexiv2-dev libmpv-dev libgtest-dev libgmock-dev
```

The `linux`, `dev-linux`, `asan` and `miri` presets use the official
[LLVM 23.1.7 Linux X64 release](https://github.com/llvm/llvm-project/releases/tag/llvmorg-23.1.7)
at `$HOME/.local/share/toolchains/llvm-23.1.7`. Install the complete release on
Linux x86-64 with glibc ≥ 2.34 and the system libstdc++/zlib runtime
(Ubuntu 26.04 is the CI baseline):

```bash
sudo apt install curl ca-certificates xz-utils gh clang-format-21 clang-tidy-21 clazy cppcheck
sudo ln -sf /usr/bin/clang-format-21 /usr/local/bin/clang-format
sudo ln -sf /usr/bin/clang-tidy-21 /usr/local/bin/clang-tidy
# gh must support `attestation verify`, including --source-ref and --signer-workflow.
# If the distro CLI is too old, use the official CLI release shown below first.
gh attestation verify --help
bash scripts/install-llvm-release.sh
```

For an older distro CLI, install a verified official CLI in a separate user path
and use it only for the installer (no shell configuration change is required):

```bash
mkdir -p "$HOME/.local/share/toolchains"
cli_download=$(mktemp -d)
cli_root=$(mktemp -d "$HOME/.local/share/toolchains/gh-2.107.0.XXXXXX")
curl -fL --retry 3 https://github.com/cli/cli/releases/download/v2.107.0/gh_2.107.0_linux_amd64.tar.gz -o "$cli_download/gh.tar.gz"
echo "3ff57ee1d323cf8ccb836f8fa4e59b9490aec0ebf596478e90f2ddd796bbb270  $cli_download/gh.tar.gz" | sha256sum --check &&
tar -xzf "$cli_download/gh.tar.gz" -C "$cli_root" --strip-components=1 &&
PATH="$cli_root/bin:$PATH" bash scripts/install-llvm-release.sh
rm -rf "$cli_download"
```

The installer downloads the official archive and its attestation into a separate
temporary directory, checks the pinned SHA256, and verifies the LLVM repository,
release tag and signing workflow with GitHub CLI before extraction. It installs
into a new directory without sudo and saves verification and compiler/runtime
evidence there. An existing destination is rejected. Update the explicit release,
checksum and preset paths together when adopting a newer official release.
apt.llvm.org branch snapshots are not this toolchain.

Presets select the absolute `bin/clang` and `bin/clang++` paths. Do not prepend
this release's `bin` to PATH: clang-format and clang-tidy must remain at 21 with
the existing Clazy analysis baseline. Check `clang-format --version` and
`clang-tidy --version`; both unversioned commands must resolve to 21. Local paths
can be overridden in `CMakeUserPresets.json` or on the CMake command line.
Coverage and AppImage retain their explicit GCC toolchains.

After replacing a compiler, configure each affected existing tree with
`cmake --preset linux --fresh` (or `dev-linux`, `asan`, `miri`) before building.
This clears compiler and symbolizer detection from previous installations.
Sanitizers require `llvm-symbolizer` beside the selected compiler and rediscover
it on configure. Keep compiler-rt from the same verified release; do not replace
it with `LD_PRELOAD`, `-resource-dir` or a distro runtime. CI retains archive
provenance, compiler version, resource directory and ASan runtime hash.

### Windows: MSYS2 CLANG64

Build from an **MSYS2 CLANG64** shell with its `bin` first on `PATH`. All native
packages, including Qt, OpenCV, exiv2, libmpv and analysis tools, must come from
CLANG64: mixing UCRT64, MINGW64 or MSVC libraries breaks the runtime ABI.
The package list is maintained in [windows-ci.yml](.github/workflows/windows-ci.yml).
Keep Clang and compiler-rt at the same upstream version in that repository;
Windows CI records package, compiler and runtime evidence.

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

After preparing the toolchain:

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

Set the install prefix at configure time so the executable, translations and
desktop integration agree on the data location:

```bash
cmake --preset linux -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build --preset linux --parallel 4
cmake --install build/linux
```

Qt messages keep Qt category filtering and reach a synchronous spdlog rotating
sink under the cache `logs/` directory, retaining severity, category and thread ID.
Each session retains its latest four 5 MiB parts rather than stopping at capacity;
startup prunes older application parts. Sink errors go directly to stderr. Install
once at startup; the process sink remains alive for late destructor messages.
CMake fetches SHA256-pinned spdlog with bundled fmt, header-only and private to the
model; its MIT notices are installed with the application (no extra runtime DLL).
Rust uses `log` with an `env_logger` stderr backend, defaulting to warnings;
`QIMGV_RUST_LOG` overrides its filter. An embedding Rust logger takes precedence.
Rust warnings are not copied into the Qt session file. `QIMGV_ENGINE_TRACE`
remains the separate opt-in event trace.

## Architecture contracts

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
`threadcontracts.h` provides always-on fail-fast checks for these programming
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

**Workers consume captured values.** GUI settings and display state are captured
at dispatch and carried in requests; decode workers do not query GUI state.
`DocumentInfo` probes and decodes the same full image capture; it first reads a
bounded prefix for MIME/video classification. The Rust FFI exposes byte-based
format, dimensions, animation and raw EXIF-orientation probes. `DocumentInfo`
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

**Third-party codec objects stay inside `qimgv_codec_adapter`.** The public
`codec_adapter_api` carries Qt values, with OpenCV/Exiv2 headers and libraries
private to the implementation. Recoverable codec failures preserve their existing
fallback and diagnostic; allocation failure and unexpected exceptions terminate.
Layer include/whole-archive checks and the architecture vocabulary rule prevent
business code from bypassing the adapter.

**`qimgv_engine_seam` is the no-exception file/PNG protocol boundary.** This
production target uses PRIVATE `-fno-exceptions` on GCC/Clang (including Windows
CLANG64). It dispatches synchronous Rust operations, validates borrowed callback
spans and exactly-one file-result delivery, and preserves ABI status, native
errors and payloads. Its public API contains trivial borrowed views, typed
operation selectors, nodiscard status and noexcept sinks. It allocates nothing,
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

**Edits persist as drafts until explicitly saved.** Drafts bind to engine row
IDs; save detects an observed source digest change and commits through
`QSaveFile`. This is not an atomic compare-and-swap against another writer. See
`EditDraftStore`, `DirectoryModel` and `SaveJob`.

## Tests and analysis

The Linux and Windows gates run the full functional suite; ASan runs it with
address and undefined-behavior instrumentation. During development, build and
run the relevant suite or rerun an already-built case:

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

Use related tests and incremental compilation while editing; run `check-linux`
(or `check-windows-clang64`) for the full functional suite before a PR. CI runs
the `full` lint profile on the complete compilation database. The profile checks
compiler warnings, Clazy, configured clang-tidy rules and Cppcheck; findings,
tool failures, malformed output and incomplete coverage fail the gate. Compiler
warnings cannot be baselined.

For a local analysis gate:

```bash
python3 scripts/analysis_full.py build/linux
```

`review` is a local shortcut. It does not certify the full bugprone profile.
Missing or incompatible Clazy clang-tidy modules use the complete standalone
Clazy and clang-tidy passes. On MSYS2 CLANG64, the installed Clazy module may
load without registering checks; this fallback is the supported Windows path.
The combined mode checks the installed level 0/1 Clazy check set before use.
An explicitly requested invalid module is an error. Gate mode scans the
complete source database in either mode. For non-ASCII Windows paths, the lint
driver passes Clazy arguments through a UTF-8 response file and runs an isolated
Cppcheck copy with a UTF-8 active-code-page manifest. This requires the MSYS2
`bin/../share/cppcheck` configuration layout; installed tools remain untouched.

The development presets provide native incremental feedback:

```bash
python3 scripts/checks.py feedback dev-linux
```

Use `python3 scripts/checks.py feedback dev-windows-clang64` on Windows. CMake reruns analysis for rebuilt sources
and for consumers of changed headers. Set `QIMGV_CLAZY_TIDY_PLUGIN` when a
specific module is needed. Local feedback does not replace the full gate.

For a selected source and all its configurations, use the explicit local mode:

```bash
python3 scripts/lint.py build/linux --profile full --show-sites --files src/model/components/savejob.cpp
```

`--files` cannot be combined with `--gate`; it checks only the selected source
(and its compile configurations). Cppcheck may replay its native cache for
non-gate runs; gate runs always use current locations. `CPPCHECK_CACHE`,
`LINT_DRIVER`, `CLANG_BUNDLE` and `ANALYSIS_POLICY` test these contracts.

The pinned spdlog/fmt sources are external analysis scope. Cppcheck uses their
active header configuration, with one exact-site workaround for its 2.19 false
positive on fmt's back-inserter container reference. Project diagnostics and
parser errors still fail the gate; update the workaround when changing spdlog.

The shared CTest lint entry is opt-in:

```bash
cmake --preset linux -DLINT_TESTS=ON
ctest --test-dir build/linux -R '^LINT$' -V
```

`analysis-full` is the equivalent build target (it first builds application and
test prerequisites). CTest `LINT` and both CI platforms use the same fixed
`analysis_full.py` entry: full rules, every compilation configuration, no source
selection and no analysis result cache. `LINT_TESTS=ON` rejects a review profile.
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
Running/failed/interrupted reports replace old success; a hard kill can leave
`running`, which is incomplete. No process-tree peak memory is claimed.
Native dependency feedback covers C++ consumers and configured policy/tool changes;
it does not certify Rust/FFI contracts. Changes to the owned header inventory
conservatively invalidate all native analysis commands. External SDK/include
search changes require reconfiguration (and a clean rebuild if the external
dependency layout changed); timestamps alone cannot detect restored old mtimes. Run the functional check for those changes.

Keep the process alive until CTest exits and inspect `Testing/Temporary/LastTest.log`
when diagnosing a failure. A local `--files` run is feedback only; the full gate
scans every compilation entry.

### Local contract diagnostics

`BOUNDARY_COMPILE` runs actual production compiler flags against positive and
negative WorkerPool lock examples, including wait and explicit unlock/relock.
The Clang capability pilot covers the pool registry, retirement and observation
counts through `PoolMutex`/`PoolLock`; condition-variable waits release and
reacquire the same underlying mutex. Only the WorkerPool source enables
`-Wthread-safety`, initially without promoting it to a global error. The contract
probes use `-Werror=thread-safety`; GCC builds still exercise runtime behavior.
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

The `appimage` job in [ci.yml](.github/workflows/ci.yml) bundles the engine, OpenCV,
exiv2, libmpv and standalone mpv for thumbnails, with translations beside the
executable. The workflow owns its container, Qt version and triggers.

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
