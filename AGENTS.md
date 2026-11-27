# qimgv fork — agent operating manual

Every rule here maps to a real incident, and memory is the worst place to
store rules. Read it before editing it.

This file says what to do and why. How a tool is configured lives in the
header of that tool's script or config; what the code guarantees lives in
[DEVELOPING.md](DEVELOPING.md).

## What this repo is

ImPulse, a qimgv fork (Qt6, GPL, Linux + Windows). The binary is `impulse`;
the Rust engine is `engine/`.

Structural rules live in the build and the test suites, not in prose:

- **Layers.** Each directory under `src/` is a static library linking only
  the layers below it, and compiles against only the include roots
  `src/tests/layer_roots.py` allows it. An upward include is a compile error.
- **Text rules.** `src/tests/architecture_rules.py` runs under ctest; each
  rule's header comment says what it guards.
- **Runtime and compile-time checks.** The action table validates itself at
  compile time (`actions_table.h`), and Core's constructor census, a second
  Thumbnailer, and a settings read off the UI thread are each a `qFatal`.

Two ownership rules hold by construction: the QObject parent tree owns every
widget and every other pointer only observes, and the WorkerPool owns every
job and every pipeline thread (submit transfers, the pool destroys completed
jobs on its worker thread; nothing else creates or joins one).

## Everyday commands

```bash
cmake --build build -j$(nproc)                    # warnings are contractual: zero is normal
cmake --build build --target check                # build, then every suite (never a stale binary)
cmake --build build --target check-crop_tests     # one suite
scripts/verify-windows.sh                         # the same check on the Windows box, against HEAD

python3 scripts/lint.py build --gate              # static analysis; counts may only shrink
scripts/clippy.sh                                 # Rust lints, warnings are errors
python3 src/tests/format_rules.py                 # .clang-format over the whole tree
clang-format -i <files>
CLAZY_CHECKS="level0,level1" cmake --build build-clazy -j$(nproc)
python3 scripts/coverage.py                       # ranks test work; not a gate

QT_FATAL_WARNINGS=1 build/src/impulse <path>      # any qWarning aborts with a stack
QIMGV_STALL_MS=30 build/src/impulse <path>        # names every UI-thread event over 30 ms

cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=RelWithDebInfo -DQIMGV_SANITIZERS=address,undefined
cmake --build build-asan -j$(nproc) && cd build-asan && ASAN_OPTIONS=detect_leaks=1 ctest
```

Under ASan a suite can go red on exit leaks with every assertion passing; the
evidence is in `Testing/Temporary/LastTest.log`, not the ctest summary. The
TSan tree and its noise baseline are documented at `QIMGV_SANITIZERS` in
`CMakeLists.txt`.

**The pre-commit hook is the gate.** Every configure installs it
(`core.hooksPath` → `scripts/hooks`), on both platforms. It runs the format
check, `lint --gate`, the incremental build and the full ctest set, plus Miri
when the engine's pure layer is staged. It runs at `nice -n 19`
(`QIMGV_HOOK_NICE=0` opts out), and `LINT_JOBS` caps its fan-out on a machine
that must stay responsive. `--no-verify` exists, but a red gate entering
history is how one signature sweep shipped six regressions unseen.

## Discipline (each maps to an incident)

Whatever a machine can absorb, a machine absorbed (hooks, rules, gates,
baselines). What remains here needs judgment.

1. **Start every bash command by cd-ing to the repo root via its absolute
   path.** cwd persists across calls; one command left in `build/` breaks the
   next. This failed a dozen times in one day.
2. **A fix and the test pinning it ship in the same commit; refactors next to
   behavior must prove their innocence.** A signature-only sweep claimed "no
   behavior change" and shipped six regressions. Read the full `git show`
   diff line by line; anything that could change behavior gets pinned.
3. **No implicit context.** cwd dependencies, singleton ordering,
   uninitialized members, protocols that only work in one call order: each
   has already cost a fix.
4. **Touch a platform only with evidence from that platform.** Linux and
   Windows are the two the tree builds and tests on; every other target
   compiles to `never()` and is not a fact you may assert. An agent once
   "fixed" an unreachable `cfg(windows)` branch and called it done, and the
   real Windows port then found five divergences the Linux suites could not
   see. For the Rust half, `cargo check --target x86_64-pc-windows-gnu` runs
   here; for C++, run `scripts/verify-windows.sh`. When a fixture leans on a
   platform fact, state the fact in DEVELOPING.md and pin it on both sides.
5. **State locks never span waits.** Guards live to block end, not to the
   semicolon; sleeping under a read lock starves the engine writer (std
   `RwLock` has no writer preference). Reference pattern: `wait_for` in
   `engine/qimgv-engine/tests/watcher_tests.rs`.
6. **Statistical measurement is a diagnostic bridge, never the deliverable.**
   N-run batches answer "how often", not "why"; close them into a proptest
   seed, an injected repro or a structural rule. A failure must leave a name:
   an unattributed 1/200 is unmeasured.
7. **A green suite is only evidence if the test you think ran actually ran.**
   A filter typo runs nothing; an ownership probe once passed five suites
   without ever executing. Run a new test by name and watch it pass. The
   mirror holds too: restoring a file with `cp`/`mv` keeps its old mtime, ninja
   rebuilds nothing, and the old behavior is measured again. `touch` it and
   confirm the `Building CXX object …` line before believing any result.
8. **One clean instrument run is a sample, not a property.** "Zero CHECKs" was
   declared off one TSan run, and a fourth source surfaced on the next. When a
   fix claims an invariant, re-run the instrument that would catch a
   violation, several times if timing matters, or make the violation
   structurally impossible.
9. **Identifier searches are case-insensitive.** A case-sensitive sweep missed
   a `.ui` reference (`SSidebar` vs `SSideBar`) and declared a live class dead.
10. **A suspicious failure gets the determinism test first.** Known flake
    families prime pattern-matching: a real hang was misread as a flake for
    most of an hour. One standalone run with a timeout settles it in a minute.
11. **When a check goes red, read the full failure output before any
    filter.** A grep for `Failed|tests passed` once discarded the evidence the
    harness had already written.
12. **Edits to a constructor need a recon of every branch first.** An anchor
    placed in Core's headless branch alone shipped a null seam to every
    windowed suite. The constructor census now catches that one case.
13. **A signal census that reads only `.cpp`/`.h` is not a census.** Designer
    `<connections>` compile into `ui_*.h` under `*_autogen`: of six "orphan"
    signals one sweep found, two were wired from a `.ui`, one of them driving
    the settings page stack. Read `*.ui` too, resolve promoted classes, and
    count string `SIGNAL()` uses and `invokeMethod`-by-name before calling
    anything dead.
