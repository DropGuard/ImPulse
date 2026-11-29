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

- **State locks never span waits.** Guards live to block end, not to the
  semicolon; sleeping under a read lock starves the engine writer (std
  `RwLock` has no writer preference). Reference pattern: `wait_for` in
  `engine/qimgv-engine/tests/watcher_live_tests.rs`.
- **A break-probe's revert must reach the build.** ninja rebuilds an object
  only when a source is newer than it. Putting a saved copy back with `mv` or
  `cp -p` restores the old mtime, so ninja rebuilds nothing and the probed
  binary is measured again; this once fooled a probe and then its own revert
  in the same run. Revert with `git checkout -- <file>` or `git stash pop`
  (both write the file anew), or `touch` it, and see the `Building CXX object`
  line before believing the result.
