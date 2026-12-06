# Developing ImPulse

The contributor-facing companion to the README: the platform contract, the
architecture, the build and the verification machinery. The operating
discipline lives in [AGENTS.md](AGENTS.md); the structural rules are executable
(`src/tests/architecture_rules.py` and the layer checks run under ctest).

This file states what holds and where to look. Why a particular line of code
is the way it is belongs in a comment beside it, and how a change came about
belongs in its commit message.

## Platform: Linux and Windows (msys2)

The listing's watcher is inotify on Linux and ReadDirectoryChangesW on Windows:
two syscall shells (`watcher/fd.rs`, `watcher/fd_windows.rs`) over one shared
glue (`watcher.rs`) and one pure layer (`watcher/pair.rs`, `watcher/apply.rs`).
Everything else in the event story is platform-neutral.

Distro packages named `qimgv` install upstream, not this fork.

### Windows (msys2 / clang64)

The supported toolchain is msys2's **clang64** environment, and every package
comes from it: `clang64`, `ucrt64` and `mingw64` each carry their own C/C++
runtime ABI, and mixing them breaks the link at best and the program at worst.
clang64 is the one environment that carries every dependency (exiv2, libmpv,
opencv) and clazy, so the machine that builds the code can also run the lint
gate. Configure exactly as on Linux, from an msys2 shell with clang64's bin
first on PATH.

The Rust side uses `x86_64-pc-windows-gnullvm`, matching clang64's LLVM runtime
and the Windows CI configuration. Set
`-DRust_CARGO_TARGET=x86_64-pc-windows-gnullvm`; when using rustup, point
`-DRust_COMPILER=…/rustc.exe -DRust_CARGO=…/cargo.exe` at that toolchain's own
binaries rather than proxies. Clear cached detection with `-U 'Rust_*'` before
setting the new paths after the toolchain moves. The GNU target requires GCC
runtime libraries that the supported clang64 environment does not supply.

Run `windows-clang64` and `check-windows-clang64` from an MSYS2 clang64 shell.
The shared check target reports optional tools it skips by name.

Keep Clang and compiler-rt at the same upstream version in that repository.
Windows CI checks their package versions, compiler paths and runtime ownership,
and records them in `windows-build-environment.txt`. As checked on 2026-12-06,
the [official CLANG64 repository](https://packages.msys2.org/package/mingw-w64-clang-x86_64-clang?repo=clang64)
still ships LLVM 23.x, not the Linux LLVM 24 snapshot below. Do not replace it
with the MSVC-targeting official Windows LLVM installer or Linux sanitizer
libraries. A Windows LLVM 24 upgrade remains unavailable through this supported
package route; the Linux `pthread_clockjoin_np` fix makes no Windows claim.

Windows file-system facts the code is written against, each pinned by a test:

* **Sharing is the denial channel.** There are no mode bits: a handle opened
  without sharing blocks move, rename, delete and open, and Qt's
  `isReadable()` never answers false for an existing file. Windows branches
  probe with an actual open, and tests hold exclusive handles as the refusal
  fixture.
* **Every live handle can block a delete.** Qt's path-based readers deny
  `FILE_SHARE_DELETE`. `FileOperations::readShared` opens with full sharing
  and closes before returning; it is how the code reads a source.
* **`rename()` has no atomic replace.** `MoveFileEx(REPLACE_EXISTING)` is the
  spelling.
* **`IMG2.jpg` and `img2.jpg` are one name.** Case-pair fixtures cannot exist.
* **`SetFileTime` needs `FILE_WRITE_ATTRIBUTES`**, which a read-only open does
  not carry.
* **NTFS mtimes collide inside ~10 ms**, so a stamp alone never proves a file
  unchanged.
* **A delete-pending directory can hold the notify IRP past the cancel**, so
  the watcher drains it with a bound, never a plain wait.
* **A delete-pending file fails its stat.** `fs::metadata` on a name whose
  deletion is pending behind a handle answers `NotFound` — the handle must
  have been opened with `FILE_SHARE_DELETE`, which only full-sharing readers
  create; without it the delete is refused outright and no pending state
  exists. The watcher's removal path therefore removes the row rather than
  reading the deletion as an overwrite (`watcher_tests::
  a_delete_pending_file_fails_its_stat_so_the_removal_removes`).

Tests redirect configuration and cache with `QIMGV_CONF_DIR` and
`QIMGV_CACHE_DIR`; the hand-edit `cacheDir` key outranks the redirect.

## Architecture

**One writer for the listing.** The Rust engine owns membership, metadata and
order. The watcher sends the scan and every later observation on one ordered
stream tagged with its subscription's session, so a retired subscription cannot
edit a new listing. The engine loop is the only place that commits.
Membership is the extension whitelist, plus the one file the user named on the
open (`OpenDir.named`): that file passes the hidden rule, and passes the
whitelist when its head is an image (`meta::sniff`). The scan and the watcher
ask the same question, and the engine reads that head; the UI never does.

**The mirror pulls snapshots; it does not replay changes.** A publication is
`(session, revision, directory, applied_sort, neighbours, rows)`. The
neighbours are the folders before and after this one in its parent, read once
per open after the rows and ordered like them; the parent is not watched, so a
folder created beside this one is seen at the next open. A notice only says "pull";
the C++ mirror installs a snapshot only if it is newer and belongs to its
current request (`DirectoryManager::applySnapshot`). A late or coalesced notice
is therefore harmless. `Core::isSettled()` describes the requested open and
sort, not whether the filesystem has stopped changing.
`DirectoryManager::setDirectory()` accepts a queued request; metadata validation
runs on the engine thread, and `loadingFailed` restores the previous mirror and
directory path. Adjacent-folder navigation keeps the current frame until the
new listing lands; a stale cached neighbour triggers one refresh and retry,
with the remaining navigation commands kept in order.

**Rows are identities, not positions.** A row's engine-assigned ID follows a
known rename and survives an in-place save; an observed delete and recreate is
a new ID. A content revision advances separately when size or mtime changes.
The views remap selection and focus by ID, and anything bound to a file (a
draft, a request) names the row, not its index or path.

**Only the owners touch the file system.** Each kind of access has one owner,
and no other code opens, reads, writes, stats or enumerates a path:

* **The engine**: directories, membership, metadata and content checks
  (`meta::sniff`).
* **`WorkerPool` jobs**: file contents and file operations (decoding, encoding,
  hashing, saving, copying, moving, renaming, deleting). Each consumer (Loader,
  Scaler, Thumbnailer, FullPixels, Editor, Saver) owns its own staleness
  policy.
* **The app's own directories, one owner each**: `Settings` (configuration),
  `ThumbnailCache` and `EditDraftStore` (cache), `SessionLog` (logs), and the
  video plugin lookup (install directory).

Two reasons, and either is enough. A user's file can sit on a network share, a
cloud placeholder or a sleeping disk, where one stat freezes the thread that
asked. And a layer that reaches past the one below it to the disk is a layer
the architecture no longer describes. Path arithmetic (joining, splitting,
comparing strings) is not access; Qt components that do their own I/O (file
dialogs, `QFileSystemModel`) are Qt's.
`DirectoryModel::cachedImage()` only observes; `requestFullPixels()` is the
asynchronous way to get pixels (clipboard, print).

**One owner for C++ pipeline execution.** `WorkerPool` submits each job to Qt's
runnable queue: one `QThreadPool` has the configured ordinary-worker budget,
and an independent one-worker `QThreadPool` provides the serial lane. Qt owns
thread creation, scheduling and joining; consumers do not start private
threads or use the global Qt pool. Runnable adapters use `setAutoDelete(false)`;
an adapter that Qt invokes retires itself on that Qt worker. `WorkerPool`
retains sole ownership of jobs until destruction or an explicit transfer back
through `drain(owner)`. Draining transfers jobs that have not crossed the pool's
start checkpoint, even if Qt has already dequeued their adapter; an adapter
still held by Qt must then do no job work. Queued cancellation is checked at
that same boundary, before the job can appear as running. Owner/all waits
cover job destruction, not delivery of queued GUI callbacks; outstanding-work
observation separately includes results still in flight to the GUI. Shutdown
waits for both Qt pools before destroying the bookkeeping or completion observer.
Priority orders Qt's queued work; it neither preempts an assigned runnable nor
establishes a happens-before barrier between submissions. In Qt 6.10.2, waking
an idle worker can enqueue the first runnable on the default-priority path, so
a later submission can run first. Code needing a worker to have entered a phase
must observe that phase explicitly.

**Operations on one file run in order.** Edits, saves and full-pixel requests
for a file queue in arrival order, and each consumes its predecessor's output,
never whatever is selected when it finishes. An edit or save in flight
unsettles `Core::isSettled()` and holds navigation, as an unsaved draft does.

**Decoding consumes captured bytes.** `DocumentInfo::capture` reads the source
once through `readShared`; classification, EXIF, static pixels, animation
playback and thumbnails decode from those bytes and never reopen the path, so
a rename, delete or replacement mid-decode cannot mix two inputs, and no handle
is held while decoding. Videos are the exception: only a 16 KiB prefix is
captured for classification, and mpv opens its own path.

**Animation readers stay below the GUI.** The private `qimgv_animation_decode`
static library owns each reader and buffer on the thread that constructs,
uses and destroys them. An `ImageAnimated` caches its immutable source and first
frame; playback has an independent cursor, so seeking cannot change a later
first-frame export. Widgets receive image values through `AnimationSession`
and create pixmaps only on the UI thread. The layer checks compile permitted
and forbidden includes using the production compiler flags, including both
bare names and paths with a layer prefix.

`WorkerPool` owns a dedicated serial lane for the active animation session;
waiting for demand never occupies a loader or thumbnail worker. Stop, seek and
demand wake that lane explicitly. The session keeps at most one queued frame,
and reserves its byte budget while decoding instead of counting frames alone.
The default output-pixel budget is 64 MiB and follows the lifetime of queued,
displayed and consumer-held frames, including shallow image copies, plus the
producer's reservation for the next frame. Replacing a displayed frame does not
release its credit while a caller still holds its `currentPixmap()` handle.
Captured input and the cached first-frame source are separate from this budget;
codec-private allocations and arbitrary deep copies made by callers are not
included. Output dimensions and format are checked before reading and actual
image bytes before publication. Unknown formats use a conservative 128-bit
per-pixel preflight (a 2×2 GIF may be estimated at 64 bytes although its image
uses 16); this can reject large frames such as 4K images under the default
limit. Published frame values are immutable, including their shallow copies.
GUI notifications carry no pixels and coalesce while the event loop is busy.
Generation and seek revision checks reject stale results. Closing a session
clears its mailbox and wakes cancellation without waiting for a codec call.

Playback uses cumulative monotonic deadlines, preserves the remaining delay
across a pause, and limits catch-up work per callback. The final frame receives
its full active display time before a single completion signal. Unknown frame
counts remain playable with seeking controls disabled; changing the loop
setting preserves pause state.

**Action requirements apply at execution.** The action table marks resize,
rotate, crop and flip as document edits. `ActionManager` checks the current
navigation interaction state before delivering their business connections,
including named invocation, menus and user-rebound Qt shortcuts. Only document
interaction permits these edits; folder view refuses them silently and a
slideshow asks the user to stop it first. Shortcut scope only controls key
resolution. Save, save-as, discard, print and draft recovery retain their own
selection and recovery semantics. The edit guard belongs to Core's QObject
lifetime; once its owner is gone, document edits are refused.

**An edit is a draft against a row, never a mutation of a file.**
`DirectoryModel` holds the edited pixels keyed by draft, and the draft names
its row by ID. The disk is reached only by an explicit save, which is refused
as `SourceChanged` if the source no longer matches the digest taken when the
draft was born. `EditDraftStore` keeps drafts on disk for crash recovery.

**A save prepares its whole output before commit.** Pixels and metadata
(EXIF/XMP/IPTC, from the captured source bytes) are assembled in memory and
committed through `QSaveFile`; any failure leaves the existing target intact.
The app recognises its own save by the receipt the saver records
(`SourceBinding`), not by the row ID, which only says that the file changed.

These checks reject changes they observe. None of them is an atomic
compare-and-swap against another program writing the same file.

**Settings are read on the UI thread only.** Each request carries the values
it needs (`LoadPolicy`); pool threads never reach for global configuration.

**Static analysis is a gate.** Per-family finding counts are pinned together
with the instrument that produced them (scanned files, commands, tool
versions), so a toolchain change fails by name instead of moving the counts.
Counts may only shrink, and a reduction ships with the fix that earned it.

## Building

Requirements: CMake ≥ 3.24, a C++20 compiler, Ninja, Qt ≥ 6.9 and a Rust
toolchain. [Corrosion](https://github.com/corrosion-rs/corrosion) is fetched
by CMake and runs Cargo inside the same build.

`CMakePresets.json` declares the supported build configurations. Install the
dependencies and select the Linux toolchain described below before the first
configure. Use `linux` on Linux or `windows-clang64` in an MSYS2 clang64 shell
on Windows:

```bash
cmake --preset linux
cmake --build --preset check-linux --parallel 4
```

The `check-*` build presets build the application and test binaries, then run
all registered suites and gates, including Rust and static analysis. The
binary is `build/linux/src/impulse` (or `build/windows-clang64/src/impulse.exe`).
`QIMGV_TEST_JOBS` controls parallel test processes; build parallelism is a
command-line choice for the machine running it.

Install the platform dependencies first. On a distro with Qt ≥ 6.9:

```bash
sudo apt install build-essential cmake ninja-build libgl1-mesa-dev libxkbcommon-dev \
                 qt6-base-dev libopencv-dev libexiv2-dev libmpv-dev libgtest-dev libgmock-dev
```

The Linux `linux`, `asan`, `tsan` and `miri` presets select `clang-24` /
`clang++-24`. On Ubuntu 26.04 x86_64, install the pinned matched compiler and
compiler-rt in a user directory:

```bash
sudo apt install curl ca-certificates libxml2-16 libffi8 libedit2 libz3-4 \
                 libzstd1 liblzma5 libtinfo6
bash scripts/install-llvm.sh
source "${XDG_DATA_HOME:-$HOME/.local/share}/toolchains/llvm-24-acd5a4509fc9/env.sh"
clang++-24 --version
```

The install root defaults to `${XDG_DATA_HOME:-$HOME/.local/share}/toolchains/llvm-24-acd5a4509fc9`
and may be passed as the script's first argument; source that root's `env.sh`
when using another location. The shared presets contain compiler names only,
not a machine's temporary directory. The wrappers set the extracted LLVM
library search path only for compiler/symbolizer processes. They do not put
those libraries into the environment of the application or tests.

The script pins all six official `apt.llvm.org` packages to
`1:24~++20261205085308+acd5a4509fc9-1~exp1~20261205205534.387` and checks their
SHA-256 and package versions before extraction. The hashes were verified on
2026-12-06 against the [official repository](https://apt.llvm.org/)'s signed
Resolute index using key `6084F3CF814B57C1CF12EFD515CF4D18AF4F7421`. This is a
development snapshot, not a stable LLVM 24 release. Its
[compiler-rt source](https://github.com/llvm/llvm-project/blob/acd5a4509fc9/compiler-rt/lib/tsan/rtl/tsan_interceptors_posix.cpp)
contains the `pthread_clockjoin_np` interceptor from
[LLVM fix 60cd43d](https://github.com/llvm/llvm-project/commit/60cd43d2cecff2b9ca9bf6c45bccadb878f545d7).
That fix handles thread-registry cleanup when glibc/Qt joins via that API;
it does not certify all races in an uninstrumented distro Qt as resolved.
Never pair an older compiler with this snapshot's sanitizer runtime or inject
the latter with `LD_PRELOAD` / `-resource-dir` as an upgrade substitute.

Each installation writes `toolchain-evidence.txt` with the compiler version,
resource directory, TSan runtime path and runtime SHA-256. Linux CI installs
the same pinned set and uploads this evidence in both build and deep-check
jobs. The formatter/tidy baseline remains version 21. Coverage stays on GCC;
the Ubuntu 22.04 AppImage job also keeps its explicit GCC 12 compiler because
the Resolute snapshot requires the newer host libraries. Other Linux hosts
need a locally supplied, matched toolchain containing the same upstream fix;
the pinned installer rejects unsupported hosts.

For another Qt installation, supply its prefix on the initial configure, for
example `cmake --preset linux -DCMAKE_PREFIX_PATH=/opt/qt/<version>/gcc_64`.
Keep machine paths, compiler launchers, install prefixes and local environment
in an ignored `CMakeUserPresets.json` inheriting a shared preset, or pass them
on the command line. They do not belong in the shared presets or shell
wrappers. `CMakePresets.json` is tracked and is the shared reference. To start
local overrides, copy `CMakeUserPresets.json.example` to `CMakeUserPresets.json`
and edit the matching platform's preset. For example, `cmake --preset local-linux`
followed by `cmake --build --preset check-local-linux --parallel 4` uses a separate
`build/local-linux` tree; Windows has the corresponding `local-windows-clang64`
presets. The example only changes the install prefix; add toolchain or Qt paths
there if needed. CMake preserves these cache choices on subsequent builds. When
switching an existing build tree to another compiler, use
`cmake --preset linux --fresh`; an internal compiler-change reconfigure can
discard preset cache values such as the build type and lint setting.

Standard installation also installs the desktop integration. Set the prefix
at configure time so the application and installed translations agree on
where the data files live:

```bash
cmake --preset linux -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build --preset linux --parallel 4
cmake --install build/linux
```

Feature defaults and supported cache options are declared in the root
`CMakeLists.txt`. The release presets enable `LINT_TESTS`; sanitizer presets
use separate trees and disable that duplicate static-analysis run. `miri`
adds the pure Rust checks and their race self-check, requiring nightly Miri.
Warnings are contractual: the build runs `-Wall -Wextra -Wpedantic`, and zero
is the normal result.

## Running

```bash
impulse /path/to/image-or-directory
```

## Testing

```bash
cmake --build --preset check-linux --parallel 4  # build, then every suite and gate
ctest --preset linux -R CoreNav                  # rerun selected already-built cases
```

Every C++ suite is a GoogleTest binary, and every `TEST_F` is its own CTest
case in its own process. Suite checks also run through CTest, with the same
case environment, timeout and selected build configuration as the full check:

```bash
cmake --build build/linux --target check-crop_tests --parallel 4
ctest --preset linux --no-tests=error -R '^TestCrop\.cropEntryPreservesFramedView$'
```

Wall-clock limits live in `cmake/TestTimeouts.cmake`. Ordinary C++ cases have
30 seconds, discovery 15 seconds; sanitizer builds multiply only these two
limits by three. Internal assertion waits should fail and release workers
before that outer backstop. The watcher reload uses one shared 20-second wait
for cache publication and repaint, rather than two independent 30-second waits.
A blocked job's release must also survive an assertion returning early.

Batches have separate limits: rules and formatting 30 seconds, CLI and lint
cache checks 60, compiler probes 120, Cargo checks 180, the complete lint pass
1200, and Miri 900. These are per CTest process, not per command inside the
batch. Cargo's cold-build margin is provisional; Miri's limit allows for its
two interpreter runs and has not yet been calibrated with a recorded run.
The CTest inventory gate verifies the actual suite membership, environment and
case budgets. CTest enforces those time limits for both the shared check and
single-suite entry points.

Assertions are `EXPECT_*`/`ASSERT_*`; `gtest_qt.h` poisons the QTest macros,
which would report to a result object that does not exist and stay silently
green. Event-loop waits are `ASSERT_TRY_TRUE_TIMEOUT` / `ASSERT_TRY_EQ_TIMEOUT`.

**Both platforms register the same tests.** They may differ in outcome (pass,
or a skip that says why), never in which tests exist. A platform fact a test
leans on is one of three kinds:

* **Compile-time** — an API exists on one side only (`MoveFileExW`). This is
  the only legitimate place for `#ifdef Q_OS_WIN`.
* **Environment** — the host, not the target, grants the premise (root ignores
  mode bits, symlinks need privilege, a mount has no trash). Ask the empirical
  probes in `coretest::Capability`, which stage the premise and report what
  the host did.
* **Data** — the fixture cannot exist on one side (a case-colliding pair).
  Try the canonical data and fall back to a substitute where the filesystem
  refuses it.

A decision production makes per platform is never re-derived in a test: the
test calls the production seam.

`coretest::MockCoreView` (gmock) is for tests where the calls are the
contract; `coretest::RecordingView` (a tally) is for tests where only the
effects matter. A table of cases is `TEST_P`, so a failure names its case.

A new test is run by name before its suite is trusted: a green suite is only
evidence if the test you think ran actually ran.

Tests are organized around current behavior contracts. Before keeping or
adding a check, identify the behavior it guarantees, a plausible change that
could break it, and why a stronger independent check does not already cover
that failure. Keep the smallest set that distinguishes the required behavior.
A past bug is evidence for understanding a contract, not a permanent reason
to retain its test. Retire checks whose guarantees now follow from types,
ownership or another stronger check. Expected results must come from the
contract or an independent fixture, not from another call to the same code.

The shared `check-*` presets are the project gate. Git hooks, SSH hosts,
remote checkout handling, sleep prevention and per-user scheduling are local
developer choices; configuring this project does not install or change them.
For separate analysis or coverage work:

```bash
python3 scripts/lint.py build/linux --gate
python3 scripts/coverage.py
```

Sanitizers have declared configurations:

```bash
cmake --preset asan
cmake --build --preset check-asan --parallel 4
```

The `tsan` preset uses the third-party suppression baseline in
`src/tests/tsan-noise.supp`; a report naming one of our frames is still a
failure. `cmake --preset miri` followed by the `check-miri` build preset runs
the Rust pure-layer checks through the same CTest graph.

## Release packages

The `appimage` job in `.github/workflows/ci.yml` builds the Linux bundle,
including the engine, OpenCV, exiv2, libmpv and the standalone mpv used for
thumbnail extraction. Translations live beside the bundled executable. The
workflow declares the container, Qt version and triggers.

Windows releases are x64 Inno Setup installers. Run
`ImPulse-<version>-windows-x86_64-setup.exe` to install for the current user;
the default location is `%LOCALAPPDATA%\Programs\ImPulse` and no administrator
rights are required. To upgrade, close ImPulse and run the newer installer
using the same destination. Uninstall through Windows Settings' installed apps
list. Upgrades and uninstalls preserve settings, cache and drafts beside the
installed executable (`bin/conf` and `bin/cache`); the installer does not
register file associations.

Building the installer uses the ordinary clang64 dependencies, plus Qt Tools
(`windeployqt`), LLVM Tools (`llvm-readobj`), Python and the official Inno Setup
compiler. Make `ISCC.exe` available on `PATH`, or set `ISCC` to its full Windows
path. CI resolves a preinstalled compiler, installs `innosetup` with Chocolatey
if necessary, and passes `ISCC` to the MSYS2 packaging step. In an MSYS2 clang64
shell:

```bash
cmake --preset windows-clang64
cmake --build --preset check-windows-clang64 --parallel 4
cmake --build --preset package-windows-clang64 --parallel 4
```

The normal `check-windows-clang64` entry runs the full project gate once.
`package-windows-clang64` keeps the `windows-package` target and reuses the
binaries from that build; it does not run `check`, CTest or the lint gate again.
Packaging creates
`build/windows-clang64/dist/ImPulse-<version>-windows-x86_64-setup.exe`, its
`.exe.sha256` checksum and a `.verification.json` report. The `windows-installer`
CI artifact contains only those release files.

The installed application includes Qt plugins, translations, mpv, dependency
and license inventories, Rust dependency notices and the source revision.
Package-provided license files are copied from the installed MSYS2 prefix in
one batch. Supplemental texts for packages that omit them live in
`packaging/windows/notices`, with a small package-to-file index. Rust notices
come from Cargo's locked offline dependency graph and the selected toolchain.
Packaging does not download source archives, interpret SPDX expressions or
maintain a second dependency lockfile.

Packaging checks every bundled PE import against the clang64 prefix and an
explicit list of Windows system libraries. It installs into a fresh path
containing spaces and runs without the developer toolchain on `PATH`: version,
image codecs, translations, player DLL loading and actual mpv frame extraction.
A missing-Qt negative check confirms the runtime test detects an incomplete
installation. The package verification also exercises upgrade and uninstall.
`-DQIMGV_PACKAGE_NATIVE_TEST=ON` checks visible Windows startup; this requires a
desktop and is enabled on the Windows CI runner. Headless builds still run
all other package checks.

The main CI calls the Windows workflow for pull requests and tags. A tag must
match `src/base/appversion.cpp`; `scripts/release_version.py` supplies the
version to both packages. Only after the Linux and Windows gates and packages
succeed does CI create a **draft** release containing the AppImage and Windows
installer from `windows-installer`, their checksums and verification evidence,
and an archive of the exact tagged source. A rerun may update draft assets;
published release assets are left alone. Publish the draft after checking the
AppImage and the installed Windows application on real desktops, including
image navigation and video playback (`gh release edit <tag> --draft=false`).
