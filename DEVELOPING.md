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

The `linux`, `asan` and `miri` presets select `clang-24` / `clang++-24`.
On Ubuntu 26.04 x86_64, install the matched compiler and compiler-rt snapshot:

```bash
sudo apt install curl ca-certificates gnupg gpgv libxml2-16 libffi8 libedit2 libz3-4 \
                 libzstd1 liblzma5 libtinfo6
bash scripts/install-llvm.sh
source "${XDG_DATA_HOME:-$HOME/.local/share}/toolchains/llvm-24/env.sh"
clang++-24 --version
```

The installer verifies apt.llvm.org's signed `InRelease` with the pinned
repository-key fingerprint, checks the package-index digest from that release,
then selects all six LLVM 24 packages from one amd64 index entry set and checks
their versions, sizes and SHA-256 hashes before extraction. This follows the
repository's current LLVM 24 snapshot because apt.llvm.org rotates old package
files out of its pool; the recorded `toolchain-evidence.txt` captures the exact
release, package hashes and compiler/runtime used for a build. It accepts an
alternate install root as its first argument; source that root's `env.sh`. Its
LLVM libraries are scoped to compiler/symbolizer processes. The selected build
contains the
[`pthread_clockjoin_np` interceptor fix](https://github.com/llvm/llvm-project/commit/60cd43d2cecff2b9ca9bf6c45bccadb878f545d7).
Other hosts need a matched toolchain with that fix; the installer rejects
unsupported hosts. Do not substitute a newer sanitizer runtime using
`LD_PRELOAD` or `-resource-dir`. Coverage and the AppImage compatibility build
use their explicit GCC toolchains; the formatter/tidy baseline remains version 21.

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
Shared presets set `LINT_JOBS=4`; the existing memory limit may reduce this.
`QIMGV_TEST_JOBS` controls test-process parallelism; choose build parallelism on
the command line. Optional tools skipped by the gate are reported by name.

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

## Architecture contracts

**The Rust engine is the listing's only writer.** It owns directory membership,
metadata, order and file-header sniffing. The C++ mirror pulls versioned snapshots
through `DirectoryManager`; row IDs, rather than paths or positions, bind UI state.

**WorkerPool owns C++ job execution.** Jobs run on its ordinary or serial lanes;
consumers own result staleness and cancellation policy. Priority is not a
synchronization barrier. See `WorkerPool`, `Core` and `AnimationSession`.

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
scheduling. Rust does not depend on Qt. See `file_ops.rs`, `png_text.rs` and
those adapters.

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
python3 scripts/lint.py build/linux --profile full --gate --show-sites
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
cmake --preset dev-linux
cmake --build --preset dev-linux --parallel 4
```

Use `dev-windows-clang64` on Windows. CMake reruns analysis for rebuilt sources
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

The shared CTest lint entry is opt-in:

```bash
cmake --preset linux -DLINT_TESTS=ON -DLINT_PROFILE=full
ctest --test-dir build/linux -R '^LINT$' -V
```

Keep the process alive until CTest exits and inspect `Testing/Temporary/LastTest.log`
when diagnosing a failure. A local `--files` run is feedback only; the full gate
scans every compilation entry.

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
