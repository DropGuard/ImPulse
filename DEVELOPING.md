# Developing ImPulse

The contributor-facing companion to the README: the platform contract, the
architecture, the build, and the verification machinery. The operating
discipline (each rule mapped to the incident that earned it) lives in
[AGENTS.md](AGENTS.md); the structural rules themselves are executable —
`src/tests/architecture_rules.py` runs as part of ctest.

## Platform: Linux and Windows (msys2)

The listing's watcher is inotify on Linux and ReadDirectoryChangesW on
Windows — the same seam, the same `WatchCmd` vocabulary, twin syscall shells
(`watcher/fd.rs`, `watcher/fd_windows.rs`) over one shared glue (`watcher.rs`)
and one pure layer (`watcher/pair.rs`, `watcher/apply.rs`). Everything else in
the event story is platform-neutral. The old `QFileSystemWatcher` fallback is
gone, and the `inotify` crate rides the linux target gate.

Distro packages named `qimgv` install upstream, not this fork.

### Windows specifics (msys2 / clang64)

The supported Windows toolchain is msys2's **clang64** environment: clang with
the Qt 6.12 stack, ninja, Corrosion driving cargo inside the same build, and
the full feature set. Configure exactly as on Linux
(`cmake -S . -B build -G Ninja` from an msys2 shell, with clang64's bin first
on PATH so the configure finds its own Qt).

**One environment, never a mix.** msys2's `clang64`, `ucrt64` and `mingw64`
each carry their own C/C++ runtime ABI; linking libraries from two of them
produces link errors at best and silent breakage at worst. Every package comes
from clang64.

clang64, not ucrt64: it is the only environment that carries every dependency
(exiv2 and libmpv included) **and** clazy, so the machine that builds the code
can also run the lint gate on it — and clang's warnings match what the Linux
tree measures, where gcc's do not.

If clang64 also puts a `gnullvm` Rust compiler on PATH, select the installed
GNU toolchain explicitly with `-DRust_COMPILER=<toolchain>/bin/rustc.exe`,
`-DRust_CARGO=<toolchain>/bin/cargo.exe`; `ENGINE_RUST` and `RUST_CLIPPY`
run on that same toolchain (its `RUSTC`, its bin dir first on PATH), never on
the clang64 rustc PATH would otherwise find first. Use the
actual toolchain binaries, not rustup's proxies: Corrosion may discard a proxy
and reuse its cached compiler. After moving or changing the toolchain,
configure with `-U 'Rust_*'`
before those options to clear the old discovery results.

The Rust side stays `x86_64-pc-windows-gnu`; its self-contained CRT objects
link cleanly through the pure C ABI. The git
gate is bash-shaped by design — run git from the msys2 shell, where bash, the
coreutils and the hook's environment exist; from a bare cmd the hook's
interpreter is not resolvable. Tools the machine does not have are skipped
loudly by the hook, never silently: cppcheck/clang-tidy (the lint baseline),
clang-format, rustfmt and Miri each name their absence, and
cmake/ctest/pytest-equivalents are read from the configure-time cache rather
than hoped for on PATH.

Feature availability on this toolchain, measured rather than assumed:

| Option | msys2 clang64 | note |
| --- | --- | --- |
| `EXIV2` | ON | package `mingw-w64-clang-x86_64-exiv2`; static decode and save metadata use its memory API. Narrow filename opens in this build cannot open the Chinese fixture path; metadata fixtures are authored at ASCII names before Qt renames them. Actual save inputs and outputs use Qt paths, not Exiv2 filename IO. |
| `VIDEO_SUPPORT` | ON | package `mingw-w64-clang-x86_64-mpv`; the plugin builds as `build/plugins/player_mpv/player_mpv.dll` |
| `OPENCV_SUPPORT` | ON | package `mingw-w64-clang-x86_64-opencv` |

Windows file-system facts the code is written against (each pinned by a test):

* **Sharing is the denial channel.** There are no mode bits; a file another
  handle holds open without sharing cannot be moved, renamed, deleted or
  opened, and Qt's ACL-derived `isReadable()` never answers false for an
  existing file. Where POSIX checks mode bits, the Windows branches probe with
  an actual open (ThumbnailCache's unreadable-original gate) and the tests
  hold exclusive handles as the refusal fixture.
* **`rename()` has no atomic replace** (mingw's MSRT semantics answer EEXIST);
  `MoveFileEx(REPLACE_EXISTING)` is the spelling both `FileOperations::rename`
  and the tests use.
* **Delete sharing belongs to every live handle.** Qt's default path-based
  readers deny `FILE_SHARE_DELETE`, so they can block DeleteFile and MoveFileEx
  even inside the same process. `FileOperations::readShared` opens with
  `FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE`, reads the requested
  bytes (a prefix or the whole file), and closes before returning. Its tests
  rename with the shared reader still alive on both platforms; Windows also
  probes read/write sharing. A separate exclusive-reopen probe first fails
  against a live reader, then succeeds after `readShared` returns: rename alone
  would not prove the handle closed. Empty input is a successful empty byte
  array, not an open/read failure.
* **`IMG2.jpg` and `img2.jpg` are one name.** The case-insensitive file system
  makes case-pair fixtures impossible; where the Linux test stresses
  case-collation the Windows branch uses a non-colliding variant.
* **`SetFileTime` needs `FILE_WRITE_ATTRIBUTES`** — a read-only open does not
  carry it, unlike futimens through an O_RDONLY fd.
* **A delete-pending directory can hold the notify IRP past the cancel** —
  the watcher's retire drains the abort completion with a bound, never a
  plain wait, or `Engine::drop`'s join waits on the thread that is waiting.

Test fixture environment: portable mode reads conf and cache from the exe's
directory; `QIMGV_CONF_DIR` and `QIMGV_CACHE_DIR` redirect both (FreshSettings
sets them per test instance), and the `cacheDir` hand-edit key outranks the
redirect — logs and temp frames must follow the same directory the app picks.

## Architecture: what changed underneath

**One writer for the listing.** Rust owns membership, metadata and order.
The watcher sends the scan result and subsequent observations on one ordered
stream, tagged with the subscription's session. Retired subscriptions cannot
edit a new listing, even when reopening the same directory. The engine loop is
the only place that commits. An open's requested sort is not applied to the
outgoing rows; the incoming directory, sort and rows land together.

**The mirror pulls snapshots; it does not replay changes.** A publication is
`(session, revision, directory, applied_sort, rows)`. The 64-bit session identifies
an open, and the 64-bit revision identifies a commit in this engine. The bridge
coalesces notices and pulls the current publication, whose header and rows are
read under one lock. A notice does not name a base or authorize a row edit.
The mirror installs only a newer snapshot for its current request and publishes
its rows, actual sort and revision before notifying observers. A late notice is
harmless; a failed pull retries the in-memory export. Only the engine reconciles
with the filesystem when the watcher reports loss. `isSettled()` describes the
requested open and sort, not whether the filesystem has stopped changing.

**Rows are not positions.** A row has an engine-assigned ID that follows a known
rename, including a rename over a destination (the destination ID retires).
Observed deletion and recreation creates a new ID. Rescans of the same session
match by path when no finer identity is known; an unpaired move can appear as
remove/add. Separately, a content revision advances when the watcher observes a
size or modification-time change. The presenter maps the old view to the new
snapshot by ID. Both thumbnail views reuse surviving widgets and remap selection
and focus in one pass. Position changes do not invalidate pixels, and content
changes do not replace a row's identity.
For the main image, the model clears stale path-keyed cache entries before
navigation follows the active file's old-to-new path once per publication.
The comparison is not a rename log: reusing an old name in the same commit
does not cause the active file to follow a second file's rename.

Decode execution and scheduling remain on the C++ side. The shared WorkerPool
runs the work, and the Scaler, Thumbnailer and Loader each own their staleness
policy. F5 and external-change redisplay are full-quality asynchronous requests,
not a synchronous exception. The model keeps a reload flight through its UI
delivery, so worker idle alone cannot mean settled; repeated refreshes of that
path coalesce. A path generation rejects older ordinary Loader successes and
failures even after the new frame has landed. Directory changes advance a base
epoch without waiting on a decode, and row displacement retires the old path's
requests. A save's own redisplay takes precedence; neither refresh overwrites a
draft or reassigns an old path's result to the image now on screen.

Clipboard copy and print request full pixels asynchronously through the model,
behind the file's earlier edits and saves. Held draft pixels or a valid full
static cache entry can answer without a decode; a tier-1 frame cannot. Everything
else runs on `FullPixels`, separate from navigation's prunable `Loader` queue.
Only immutable pixels and document type cross back, including an animation's
first frame; no UI callback asks an animation to decode it again. A request stays
busy through UI delivery and is bound to its original directory, row and content,
not to the selection when it finishes. A mirror notice catching up to an already
captured disk stamp is not a later rewrite: intermediate notices may precede the
matching publication while the captured disk remains unchanged, and one notice
may coalesce several engine revisions. Catch-up ends at the engine's original
millisecond timestamp and size exactly, not a sampled file-clock conversion.
An observed disk change, or any content revision after catch-up, permanently
retires the snapshot. Invalid or retired requests do not publish pixels. A newer copy or path copy supersedes an earlier clipboard request; print
keeps its original PDF path and admits one request/dialog at a time. Clipboard
installation and the print dialog remain on the UI thread, and closing retires
both commands. The model has no synchronous decode getter: `cachedImage()` is
only an observation, and `requestFullPixels()` is the explicit asynchronous verb.

The C++ model's per-file FIFO carries a short-lived operation context, not a
persistent document UUID. `EntryRef` identifies a row in a directory epoch;
`InputVersion` identifies the input captured for an operation. Explicit edit,
save, continuation and full-pixels steps consume their predecessors' outputs,
never the selection at completion. A successful replacing-source save supplies
its successors with a `SaveOutput`; Save As, failure and source conflict grant
no source-row handoff. A later edit produces a draft, not another committed
copy of the preceding save. An already-started pixel request retains its own
input and cannot inherit a later save through a mutable shared context. Retiring
that input does not erase the FIFO's row lineage or suppress SaveJob's source
conflict result. A new successful save produces a new binding value; an old
retired request never revives. Running edits retain their captured-row guard;
this layer does not grant an already-running EditJob a replacement row.

An in-place save replaces the filesystem object, and the engine keeps the row's
ID across that replace on both platforms (the Windows REMOVED + rename pair is
answered from the disk, see the watcher). A row ID says only that the file
changed, not who changed it, so `SourceBinding` still needs the save's own
receipt: the saver observes the final encoded bytes and stamp after metadata
writes, and a queued successor accepts the same row catching up to exactly that
stamp. A different row is never the own save and is refused from the mirror,
before any worker runs. The full-pixels worker checks the receipt's SHA-256
before reusing held pixels or decoding that same captured input, which is what
rejects a same-stamp external rewrite (NTFS stamps collide inside ~10 ms). No
content read or hashing moves to the UI thread. Exact catch-up consumes the
receipt; later displacement or content changes are terminal, including after a
restored stamp. A failed receipt capture cannot authorize anything and does not
undo an already successful save. This is an observed post-save snapshot, not an
atomic filesystem transaction or an engine-origin marker: identical bytes and
attributes alone cannot distinguish an otherwise unobserved external
replacement.

**Static decode has one captured input.** `DocumentInfo::capture` reads through
`FileOperations::readShared`, then carries the original path, cached file
metadata and encoded bytes. MIME/animation probes, orientation, EXIF tags,
static pixels and ICO frame selection consume those same bytes, even if the
source is renamed, deleted or replaced before decoding starts. They do not
reopen the path. EXIF is parsed on the decoding worker and its getters only
observe cached tags. The static image retains no compressed input after decode;
JPEG tier-1/full decoding, orientation and palette handling keep their existing
semantics. ICO chooses the first frame with the greatest width, without QIcon
or QPixmap. R18 guards these static-input files and EditJob against path decoders;
EditJob's independent source-digest recheck is allowed only through the shared
reader.

Video classification only captures a 16 KiB shared prefix (also with playback
disabled), never the whole video; mpv still opens its own playback path. Qt's
content MIME name for the synthetic ISO-BMFF fixture is `video/mp4` on Linux
and `video/quicktime` on Windows, so the bounded-input test carries the detected
video MIME in its policy rather than treating one database's label as an ABI.
These bytes are an input snapshot, not an atomic filesystem transaction: the
model's request identity/stamp checks and EditJob's final source-digest recheck
still reject observed changes. EditJob's fresh decode and its initial digest
consume the same captured input; digest-only validation also uses shared reads.

**Saves prepare one complete output before commit.** An edited `SaveJob` uses
one shared capture for both its source-digest comparison and metadata input.
The synchronous `ImageStatic::save` entry also captures before writing, including
an overwrite of its own source. `saveWithBackup` receives bytes, not a metadata
filename: Exiv2 reads that capture and rewrites the encoded output in memory.
EXIF/XMP/IPTC and the existing EXIF/XMP orientation reset are assembled before
`QSaveFile::commit`; no metadata writer reopens the destination afterwards.
A metadata-free request still encodes directly into QSaveFile's temporary.
When metadata input is supplied, saving temporarily retains the source capture,
the encoded output and Exiv2's working/result storage. This is an explicit
memory cost, not a measured speedup claim.

Missing/corrupt metadata and unsupported formats remain best effort: the
untouched pixel encoding is the fallback. Encoding, writing, authorization or
commit failure leaves an existing target intact. The existing `canCommit`
source recheck runs after metadata preparation, immediately before commit;
this does not turn the check and replacement into an atomic compare-and-swap
against external writers. R18 guards the two save functions against path
readers and recapture, with only a function-scoped shared-read exception for
`ImageStatic::save`, never its decoder. Animated file copies and queued-save
lineage, conflict, receipt and draft-consumption rules are unchanged.

**Animation playback retains the captured input.** The factory passes its
existing encoded bytes to `ImageAnimated`; neither playback nor its static
first-frame getter reopens the source path. The movie owns a read-only
`QBuffer` with its own byte-array value, so a view retaining the shared movie
can still step and rewind after the image container or source file is gone.
The first-frame getter uses a separate buffer and reader and leaves playback's
cursor untouched. R18 guards this animation input boundary without permitting
path readers in the static-input files. Existing cache mode, frame stepping,
looping and worker/UI delivery stay in place; this is not background frame
decoding. Unlike static decode, the animation retains compressed input until
the image and any separately retained movie are released. It adds no full
source read beyond the existing capture and makes no measured speedup claim.

**Thumbnail source handles end before decoding.** After a cache miss, the
non-video decoder reads through `readShared`, closes the source, then uses a
`QBuffer`. The scaled-read failure fallback rewinds that same buffer instead of
reopening the path. Existing header/classification probes and the cache lookup
stay in place; this adds no full source read to cache hits. Scaled decoding,
indexed-color conversion, orientation, aspect-preserved buckets and display-only
cropping retain their existing behavior. Each active source decode temporarily
holds its compressed bytes, released on return. R18 guards this source-decoder
function, not the separate mpv temporary-frame reader; videos are not captured
whole.

**An edit is a draft against a row, never a mutation of a file.** `DirectoryModel`
holds the edited pixels keyed by draft id, and the draft names the row it was
made from by that engine-assigned ID, not by position or path — so the edit
follows a rename, and a publication that reorders rows cannot move it to a
neighbour. `cachedImage()` answers with the draft when one exists; the original
object is never mutated in place, which is why a caller that captured the
pointer before the edit keeps the original (by design; re-read by path).
The disk is reached only by an explicit save. On the way there the model
distinguishes "the source is unchanged" (byte digest taken when the draft was
born) from "the source moved under us": a save that would overwrite a changed
original is refused as `SourceChanged`, and a save to a new path falls back to
export-new rather than clobbering.

An edit's pixels are computed on the pool (`EditJob`, owner `Editor`), never
on the UI thread: the model hands over the draft, or a cached full-resolution
original whose stamp matches the listing, or nothing. A first edit captures
encoded bytes through `DocumentInfo::capture`, hashes them, and passes that
same source to the factory when a fresh decode is needed. The final shared
read/hash still cancels a fresh decode if its source changed; it no longer
serves as evidence that separately read pixels and a digest came from one input.
A cached original keeps its existing worker-side mtime gate after capture: a
rewrite with a different stamp forces a fresh decode. This gate is not a content
receipt; the cache has no digest proving equivalence after an otherwise
unobserved same-stamp replacement. Subsequent edits use their draft without
recapturing the source. Edits of one file run one at a time;
keystrokes and the commands behind them (save, discard) queue per file in
arrival order, so a save writes the keystroke before it. An edit or save in
flight unsettles `Core::isSettled()` and denies navigation exactly as a draft
does.

An explicit save runs on the same pool (`SaveJob`, owner `Saver`): immutable
pixels, paths, source digest and JPEG quality travel in the request; encoding,
source rechecks, file copies and metadata writes never run on the UI thread.
A save retains its place in the per-file queue until its result and any
full-quality redisplay have landed on the UI thread, so later edits and saves
cannot race its draft cleanup or observe a reload's cache gap. The reload has
a request-bound continuation on `SaveReload`, not the path-only broadcast or
navigation-prunable `Loader` queue: an older decode cannot settle a newer save,
and a flight-window change cannot drop a required report. Only a successful
save consumes the matching draft; failure and `SourceChanged` keep it. The
watcher's notices during the write are deferred to that asynchronous redisplay,
not decoded synchronously. The persistent Saving overlay projects this state;
turning off the unsaved-edit prompt does not turn off feedback or the gate.

`EditDraftStore` is the crash-recovery half: each draft is written to a PNG in
the app's data directory under its draft UUID, by a single writer job on the
pool's `EditDrafts` owner. The source path rides PNG's `Description` text
chunk behind an `impulse-draft:` marker — a custom PNG text key is accepted by
the writer and silently dropped, measured — and `recoverable()` accepts only
values carrying that marker, so a Description someone else wrote is never
offered back as a source path. Removing a draft is the commit path and deletes
its file.

**Settings never touch worker threads.** The decode environment is captured once
per request on the UI thread and travels with the work (`LoadPolicy`); pool
threads receive values instead of reaching for global configuration.

**Static analysis, as a gate.** A per-family finding count is pinned together
with the instrument that produced it: the scanned `(file, command)` set plus the
tool versions. A re-configured build tree or a compiler upgrade therefore fails
the gate by name instead of moving the counts silently. Counts may only shrink,
and a reduction ships with the fix that earned it.

## Building

Requirements: CMake >= 3.16, a C++17 compiler, ninja, and a Rust toolchain —
[Corrosion](https://github.com/corrosion-rs/corrosion) is fetched by CMake and runs
cargo inside the same build.

### Qt ≥ 6.9 — two roads

How you configure depends on where your Qt comes from. Note that re-running
`cmake -S . -B build` **without** `CMAKE_PREFIX_PATH` re-configures against the
system Qt and will fail the version check if that is older than 6.9 — keep the
flag from whichever road you took.

**Your distro ships Qt ≥ 6.9** (Debian 14, Ubuntu 25.10, Arch, …):

```bash
sudo apt install build-essential cmake ninja-build libgl1-mesa-dev libxkbcommon-dev \
                 qt6-base-dev libopencv-dev libexiv2-dev libmpv-dev libgtest-dev
cmake -S . -B build -G Ninja
```

**Otherwise** (Ubuntu 24.04 LTS ships 6.4, Debian 13 ships 6.8) — the road the CI
itself takes is [aqtinstall](https://github.com/miurahr/aqtinstall), which downloads
official Qt binaries into a prefix of your choosing:

```bash
pip install aqtinstall
aqt install-qt linux desktop 6.10.2 linux_gcc_64 -O /opt/qt
sudo apt install build-essential cmake ninja-build libgl1-mesa-dev libxkbcommon-dev \
                 libopencv-dev libexiv2-dev libmpv-dev libgtest-dev
cmake -S . -B build -G Ninja -DCMAKE_PREFIX_PATH=/opt/qt/6.10.2/gcc_64
```

Either way, then:

```bash
cmake --build build -j$(nproc)
```

The binary is `build/src/impulse`. For desktop integration (menu entry,
icons, portal registration) run `scripts/install-user.sh` after the build — it
installs into `$HOME/.local` and needs no root.

| Option | Default | Effect |
| --- | --- | --- |
| `EXIV2` | ON | Read/write EXIF tags (needs Exiv2) |
| `OPENCV_SUPPORT` | ON | High-quality scaling filters (needs OpenCV core, imgproc) |
| `VIDEO_SUPPORT` | ON | Video playback plugin (needs libmpv) |
| `KDE_SUPPORT` | OFF | Blur behind windows on KDE (needs KF6WindowSystem) |
| `QIMGV_SANITIZERS` | empty | `address,undefined` or `thread`; use a separate build dir |
| `LINT_TESTS` | OFF | Add the static-analysis sweep to ctest (needs Python 3) |
| `MIRI_TESTS` | OFF | Add the Rust pure-layer Miri run to ctest (needs nightly + miri) |

Warnings are contractual: the build runs `-Wall -Wextra -Wpedantic`, and zero is
the normal result.

## Running

```bash
impulse /path/to/image-or-directory
```

## Testing

Verify a build:

```bash
cd build && ctest -j4                 # the suites, including the architecture rules
cd engine/qimgv-engine && cargo test    # the engine's own suites
```

Every suite is a GoogleTest binary (`find_package(GTest CONFIG REQUIRED)` —
`libgtest-dev` and `libgmock-dev` on Debian/Ubuntu; they are separate packages
exporting separate targets, and the suites link both through
`QIMGV_GTEST_TARGETS`. The module-mode `FindGTest` cannot find either, only
their config files exist). `gtest_discover_tests` registers every
`TEST_F` as its own ctest case, so ctest's own process-per-case layout gives
each test function a private process — and with it a private TSan registry.
Run one test function by name with GoogleTest's filter, not a positional arg:

```bash
build/src/tests/crop_tests                            # the whole suite
build/src/tests/crop_tests --gtest_filter='*cropRatioLocks'
build/src/tests/engine_stack_tests --gtest_filter='TestListing.*'
```

The assertion vocabulary is `EXPECT_*`/`ASSERT_*` only. `gtest_qt.h` poisons
`QVERIFY`/`QCOMPARE`/`QFAIL`/`QSKIP`/`QTRY_*` because inside a gtest TU those
report to a QTest result object that never exists and are silently green; the
event-loop waits are `ASSERT_TRY_TRUE_TIMEOUT` / `ASSERT_TRY_EQ_TIMEOUT`
(built on `QTest::qWaitFor`, which returns a bool rather than reporting), and
a skip is `GTEST_SKIP()`

**Platform divergence in the tests answers to a taxonomy.** The suite runs on
two hosts (347 cases on both, and the invariant is that the REGISTRY stays
identical — divergence happens in outcomes, pass or visibly-reasoned skip,
never in which tests exist), and each platform fact a test can lean on is one
of three kinds, each with its own tool:

* **Compile-time facts** — an API, header or type exists on one side only
  (`MoveFileExW`, `CreateFileW`, the `RLIMIT` headers). These stay behind
  `#ifdef Q_OS_WIN`/`_WIN32`, because a probe cannot ask about code the other
  platform cannot compile. They are the only legitimate macro sites.
* **Environment facts** — the premise is granted by the HOST, not the
  compile target: root ignores permission bits, ACL storage has none to set,
  symlinks need privilege, a mount hosts no trash. These are answered by the
  EMPIRICAL probes in `core_test_helpers.h` (`coretest::Capability` —
  `unwritableDirectories`, `readOnlyFiles`, `modeBits`, `trashOnThisMount`,
  each staging the premise on a throwaway and reporting what the host
  actually did), because a Windows box in Developer Mode creates real
  symlinks and root sits under `Q_OS_UNIX` too. A compile-time branch here
  would answer for a machine it never saw. Probes that cannot be
  de-macroed to the end (the share-none open needs `CreateFileW`) keep a
  narrow macro around the residual API only, with the portable channel
  tried first.
* **Data facts** — the fixture itself cannot exist on one side (a
  case-colliding name pair, a name that outruns `MAX_PATH` before it can
  outrun `NAME_MAX`). Create-and-fall-back: attempt the canonical data, and
  where the filesystem refuses it, stage a non-colliding substitute — the
  assertions that survive either way are shared, and the ones that need the
  canonical form are gated on the probe's own answer.

A decision production makes per platform (which conf store, which fallback
directory) is never re-derived in a test with an inverted macro — the test
calls the production seam (`Settings::portableConfDir`) so the polarity has
one owner.

`coretest::MockCoreView` is gmock over `ICoreView`, and
`coretest::RecordingView` beside it is a plain tally. They answer different
questions: the mock is right when the CALLS are the contract ("delivered
exactly once for the path on screen, never for one nobody is looking at"), and
the tally is right when only the side effects matter ("what size arrived, in
what order"). Neither replaces the other, and a test that would have to
declare ten irrelevant expectations wants the tally.

A table of values that each deserve their own verdict is `TEST_P`, not a loop:
a failure then names the case. `folder_boundary_tests` shows the shape —
`INSTANTIATE_TEST_SUITE_P` plus a `PrintTo` so gtest prints the mode's name
rather than its bytes.

Maintainer gate (runs in the pre-commit hook) — the clazy/clang-tidy/cppcheck/gcc counts are baselined against
a pinned toolchain, and on a foreign toolchain the gate fails by design (the
instrument fingerprint names the change):

```bash
python3 scripts/lint.py build --gate    # static analysis against its pinned baseline
python3 scripts/coverage.py             # line coverage, logic and GUI reported separately
```

Sanitizers live in their own trees so the default build stays untouched:

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DQIMGV_SANITIZERS=address,undefined
cmake --build build-asan -j$(nproc) && cd build-asan && ASAN_OPTIONS=detect_leaks=1 ctest
```

The thread-sanitizer tree uses the same option with `thread`. Its enumerated
third-party noise baseline is `src/tests/tsan-noise.supp`, and a report naming an
in-tree frame is still a failure. The engine's pure layer is checked with Miri
(`scripts/miri.sh`). New tests are run by name before their suite is trusted: a
green suite is only evidence if the test you think ran actually ran.

## AppImage

The self-contained bundle is built by the `appimage` job in
`.github/workflows/ci.yml` — the workflow file, not this section, is the truth
about the container, the Qt it rides and the triggers. The glibc floor the
bundle inherits is 2.35 — it covers Debian 12+ and Ubuntu 22.04+ — and
everything rides inside: the engine, OpenCV, exiv2 and libmpv. The release
step needs the real GitHub API and is only proven on a runner.

A tag push lands a **draft** release with `ImPulse-<version>-x86_64.AppImage`
and its sha256; the tag must match the version in `src/base/appversion.cpp`.
Publish the draft only after the bundle has survived a start on a real
desktop — that check is the one thing CI cannot do
(`gh release edit <tag> --draft=false`, or the web UI).
