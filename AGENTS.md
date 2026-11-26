# qimgv fork — agent operating manual

Why this file exists: every rule here maps to a real incident, and memory is
the worst place to store rules. Read it before editing it.

## What this repo is

ImPulse — a qimgv-fork lineage (KDE/Qt6-first, GPL, Linux + Windows). The binary is `impulse`. the Rust trunk is `engine/`. The architecture law is stated once in [DEVELOPING.md](DEVELOPING.md) and enforced mechanically by
the build (seven layers, each a directory under `src/` and a STATIC library
linking only those below it, checked by the `layer_link_*` programs; each
directory is an include root, and a layer compiles against only the roots
`src/tests/layer_roots.py` allows it, so an upward include, R1 the widget tree
seeing the engine bridge, or R17 a controller reaching `core.h` or
`gui/mainwindow.h` through any chain is a compile error; the engine's C ABI
header visible to `qimgv_engine_access` alone) and
`src/tests/architecture_rules.py` (R2 FFI vocabulary whitelist, R4 settings deref, R5 ABI pin, R7 mirror-writer
monopoly, R8 settings-table keys, R9
single-Thumbnailer owner, R10 fd-shell purity (both shells: `fd.rs`,
`fd_windows.rs`), R11 key-door whitelist, R11b
ShortcutOverride-claim whitelist, R12 action-connect completeness (addAction ↔
connectAction), R12b default-keymap completeness, R12c global-table/scope
claim disjointness — two live claims of one key are ambiguous and fire
nothing, so the global table owns no token a scope table claims, R13 no-suite-
spawns-itself — per-test process isolation is the test framework's job now,
and the one thing that can re-enter a test is banned by name, R14 no QTest
assertion macro in a gtest TU in ANY preprocessor branch — the compile-time
poison cannot see a branch this platform does not preprocess, R15 single
thumbnail-window owner — `delete`/`addItem`/`removeItem` in a file that
handles ThumbnailWidgets belong to `thumbnailwindow.cpp` alone, because a
QGraphicsWidget lives in the scene's ownership, not the QObject tree, R17 controllers name neither `MW` nor `Core` in code: a controller sees the
coordinator only through the seams it is handed, R20 no include goes around the
include roots — no `../`, no absolute path, no macro include)
— **structural rules live in the
test suites, not in prose**. Two ownership rules are absolute and are
enforced by construction rather than by discipline: the QObject parent tree
owns every widget and every other pointer only observes (the generalized
`mainpanel.cpp` rule), and the WorkerPool owns every job (submit transfers,
drain returns, the pool destroys completed jobs on its worker thread;
workers are created once and joined once — nothing else may create or join a
pipeline thread).

## Everyday commands

```bash
# build (warnings are contractual: -Wall -Wextra -Wpedantic, zero is normal)
cmake --build build -j$(nproc)

# all tests — the check targets are build-system targets whose DEPENDS fuse
# the build in front of the run (the LLVM idiom): a green suite on a stale
# binary is not evidence, and the build graph itself now guarantees freshness
cmake --build build --target check
# one suite (incremental: builds just that binary, then runs it)
cmake --build build --target check-crop_tests
# the same `check` on the Windows box, against HEAD; why and how: the script header
scripts/verify-windows.sh

# static-analysis gate (counts may only shrink; a new family fails; a reduction
# ships with its fix). Per-TU cache in build/.lint-cache: ~6s warm, ~3m cold;
# --no-cache forces the full scan.
python3 scripts/lint.py build --gate
# clippy, warnings are errors; also the RUST_CLIPPY ctest, so the hook's full
# ctest run covers it. Rules and exemptions: [workspace.lints.clippy] in the
# root Cargo.toml and the header of scripts/clippy.sh.
scripts/clippy.sh
# style gate over the whole tree. A ctest, not only a hook stage: a hook that
# skips for a missing tool leaves no trace, which is how the Windows port's
# fifteen hand-formatted files arrived. Skips (77) and names the missing tool
# rather than pretending to have checked.
#
# "The whole tree" means src/tests/tree_scope.py's ROOTS (src/ and
# plugins/), and this file, the architecture rules and the pre-commit hook all
# ask that module instead of naming a root. They each used to name the main
# root themselves, and each therefore missed plugins/ — six owned plugin files were
# never formatted while this gate reported the tree clean. A root is added in
# ONE place now.
python3 src/tests/format_rules.py

# clazy, separate configured tree (clazy 1.17, level0 + level1). The detaching
# checks live IN level1, so there is no `detaching` group to name: passing it
# made clazy print "Invalid check: detaching" on every TU and run level0,level1
# regardless — harmless, which is why the wrong spelling survived.
# CLAZY_CHECKS is read here because clazy is the compiler in this tree;
# clazy-standalone (which scripts/lint.py runs) does NOT read it, so the gate
# passes --checks= explicitly rather than trusting a default that happens to
# match today.
CLAZY_CHECKS="level0,level1" cmake --build build-clazy -j$(nproc)

# style: .clang-format is the tree's own (derived from it, 2026-11-10); the
# hook checks staged files. Blame should skip the reformat commit:
# git config blame.ignoreRevsFile .git-blame-ignore-revs (one line per clone)
clang-format -i <files>

# naming: .clang-tidy asserts one thing — data members carry m_, public members
# do not. A public field is interface, and a type with public fields is a value
# (CachedThumbnail, the wire structs), so the prefix would leak a private
# marker into an API and make the two cases look alike. Case is deliberately
# unasserted: the mpv plugin is snake_case. scripts/lint.py runs the check with
# --header-filter=.* (without it every header diagnostic is suppressed, which
# is where a member declaration lives) and excludes generated code by the same
# SKIP the other passes use. -Wshadow is an error in the build now, not a
# baseline: with members prefixed, a shadow is a mistake rather than a style.

# line coverage (logic/GUI layers reported separately; ranks test work only, not a gate)
python3 scripts/coverage.py

# dev tripwire: any qWarning aborts with a stack. Silent-rot bugs (the Qt6-dead
# @Variant serialization was a live one) surface on first contact. Startup
# warnings now reach the session log (handler installs before any config read).
QT_FATAL_WARNINGS=1 build/src/impulse <path>

# dev stall watchdog: every UI-thread event that holds the thread past the
# threshold logs "[stall] <ms> ms  <EventType> -> <ReceiverClass> (depth N)".
# QIMGV_STALL_MS=<ms> arms it; QIMGV_DEBUG=1 arms it at 30 ms. qInfo, not
# qWarning, so it never trips QT_FATAL_WARNINGS. A freeze gets a name.
QIMGV_STALL_MS=30 build/src/impulse <path>

# sanitizer tree (separate dir; default build untouched). Note: suites can go red
# on LSan exit leaks even with all asserts passing — evidence is in
# Testing/Temporary/LastTest.log, not ctest output.
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DQIMGV_SANITIZERS=address,undefined
cmake --build build-asan -j$(nproc) && cd build-asan && ASAN_OPTIONS=detect_leaks=1 ctest

# the thread-sanitizer tree is the same option with `thread`. Its state is
# documented at the option itself (QIMGV_SANITIZERS block of CMakeLists.txt)
# and its noise baseline lives in src/tests/tsan-noise.supp: out of the gate
# on enumerated third-party internals (QtGui's own pooled threads racing the
# QArrayData region around image save/read), with any report naming one of our
# frames still a failure. The harness spawns one process per class / per test
# function so every QTest watchdog gets a private TSan registry. The Rust pure
# layer is
# Miri-checked — reach, command and the fd-machinery named gap are in the
# same block.
```

The pre-commit hook checks staged C++ against `.clang-format`, then runs
incremental build + the full ctest set + `lint --gate`
(~14 s measured end to end warm), plus Miri
(~2 min) whenever the engine's pure layer is staged — the trigger is a
mechanical staged-path check, with watcher/fd.rs, watcher/fd_windows.rs and
engine.rs excluded because their tests are the ones Miri refuses. The hook is **CMake
self-installing**: every configure points `core.hooksPath` at
`scripts/hooks` — clone → configure → build is itself the install step. It arms
wherever the tree configures, on both dev platforms: the Windows box runs this
same gate end to end from its Git Bash — and it works from
any shell because the tests carry their toolchain PATH from configure time
(TEST_ENV) rather than trusting the invoking shell's. On a machine that must
stay responsive while commits run, `LINT_JOBS` is the one knob: it caps the
hook's build fan-out, every lint pass's workers and the ctest fan-out together
(unset means full cores for the build and lint, 4 for the tests). The hook also
runs itself under `nice -n 19` (`ionice -c3` where the I/O scheduler honours
it), so a busy desktop wins the CPU without capping an idle one, and
`scripts/lint_jobs.py` bounds the AST analyzers by free memory, which priority
cannot reclaim. `QIMGV_HOOK_NICE=0` opts out of the priority drop.
The lint gate used to be a manual ritual, and the stretch it stayed a
memory (2026-11-09/10) is what let #636's and #612's findings ride into
history on green suites alone; it then sat at push time because a full
scan cost ~2m20s, until the per-TU cache (2026-11-10) made it cheap enough
to gate every commit. The `--no-verify`
escape hatch exists, but a red gate entering history is how the signature sweep's six
silent regressions went unseen.

## Discipline (each maps to an incident)

Whatever a machine can absorb, a machine absorbed (hooks, arch rules, gates,
baselines). What remains here is the part needing judgment.

1. **Start every bash command by cd-ing to the repo root via its absolute
   path.** cwd persists across calls; one command left in build/ shatters the
   next. Failed a dozen times in a single day.
2. **A fix and the test pinning it ship in the same commit; behavior-adjacent
   refactors must prove their innocence.** Detection delay is the tuition.
   Signature-only sweeps are not automatically behavior-preserving — the
   signature sweep renamed signatures, claimed "no behavior change", shipped six
   regressions.
   Read the full `git show` diff line by line in the function body; anything
   that could change behavior gets pinned.
3. **No implicit context**: cwd dependencies, singleton ordering, uninitialized
   members, protocols that only work in a call order — each already cost one
   fix.
4. **Fix only paths that compile; the platform facts are the two the tree
   builds on.** Linux (inotify through `watcher/fd.rs`) and Windows
   (ReadDirectoryChangesW through `watcher/fd_windows.rs`) each have a real
   toolchain and a real suite run; every other target compiles to `never()`
   and is not a fact you may assert. An agent once "fixed a missing import"
   in a `cfg(windows)` branch that was unreachable at crate level and called
   it done — and the Windows port later found five real divergences the
   Linux-green suites could not see (case-collation, `rename` without atomic
   replace, sharing-as-denial, `SetFileTime` needing write attributes, an
   NTFS mtime that collides inside its ~10 ms tick). So: touch a platform
   only with evidence from that platform — `rustup target add
   x86_64-pc-windows-gnu` + `cargo check --target ...` for the Rust half
   (it compiles here, so run it, and the port's CI job for the C++ half) —
   and when a fixture leans on a platform fact, make the fact explicit in
   DEVELOPING.md and pin it on both sides.
5. **State locks never span waits.** Guards live to block end, not semicolon;
   sleeping under a read lock starves the engine writer (std RwLock has no
   writer preference). Reference pattern: `wait_for` in the same file.
6. **Statistical measurement is a diagnostic bridge, never the deliverable.**
   N-run batches answer "how often", not "why"; close them into a proptest
   seed, an injected repro, or a structural rule. Failures must leave a name —
   an unattributed 1/200 is unmeasured.
7. **A green suite is only evidence if the test you think ran actually ran.**
   QTest cannot see test functions declared below `private:`; a filter typo
   runs nothing. The ownership probe passed five suites while
   itself never executing — caught by running the new test by name and seeing
   "Function not found". Before trusting a suite, run the new test by name
   and watch it PASS. The mirror also holds: a red suite can be a binary that
   is not the code you think. Restoring a file with `cp`/`mv` carries its old
   mtime, ninja sees a fresh-enough object and prints nothing, and the
   pre-restore behavior gets measured again — this bit a break-probe and then
   its own revert in the same run. Force it with `touch` and confirm the
   `Building CXX object …` line before believing any result, green or red.
8. **One clean instrument run is a sample, not a property.** "Zero CHECKs"
   was declared off a single run and the fourth clockjoin source — QtGui's
   own pooled threads, joined inside QtGui where no in-tree code can
   intercept — surfaced on the next. When a fix claims an invariant, re-run
   the instrument that would catch its violation, several times for
   timing-dependent triggers, or make the violation structurally impossible
   (the fork-per-test harness exists for exactly that).
9. **Identifier searches are case-insensitive.** `SSidebar` vs `SSideBar`
   cost two grep audits in one session: a case-sensitive sweep missed the
   SettingsDialog .ui reference and declared a live class dead (caught before
   the deletion landed), and the same trap bit the census constructions. The
   class was renamed SettingsSidebar to bury the trap itself.
10. **A suspicious failure gets the determinism test first.** Known flake
    families (cargo lock, -j4 watcher latency) prime pattern-matching — the
    nav_-null incident presented as 512-871 s suite hangs and was misread as
    one for the better part of an hour. One standalone single-slot run with a
    timeout settles it in a minute: reproducible means not a flake.
11. **When a check goes red, read the full failure output before any
    filter.** The grep pipe that shows only `Failed|tests passed` discarded
    the slot-level evidence the harness had already written; the incident was
    diagnosable from the first full log and unreadable from the filtered one.
12. **Anchor edits to a constructor need a branch recon first.** The census
    in Core's ctor (qFatal, Release-surviving) now mechanically checks every
    seam in both branches — but it exists because an anchor anchored in the
    headless branch alone shipped a null seam to every windowed suite, and
    the crash site was the silent triple: Release NDEBUG, fork-lost output,
    constructor-before-QTest.
13. **A signal census that reads only .cpp/.h is not a census.** Designer
    `<connections>` blocks compile into `ui_*.h` under `*_autogen`, never into
    hand-written code, so a sweep for `&Class::signal` cannot see them: of the
    six orphan signals one such sweep produced, two
    (`SettingsSidebar::entrySelected`, `KeySequenceEdit::edited`) are wired
    from a .ui — and the first drives the settings page stack. Read `*.ui`
    too and resolve the sender's promoted class before calling anything dead;
    the same instrument must also count string `SIGNAL()` uses and
    `invokeMethod`-by-name, or it reports a silence it cannot hear.
