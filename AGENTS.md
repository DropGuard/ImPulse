# qimgv fork — agent operating manual

Read this before editing. Build configurations live in `CMakePresets.json`;
behavior contracts and their checks live in the code and test suites.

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
cmake --preset linux
cmake --build --preset check-linux --parallel 4   # build, then every suite and gate
cmake --build build/linux --target check-crop_tests

python3 scripts/lint.py build/linux --gate        # static analysis; counts may only shrink
python3 src/tests/format_rules.py                  # .clang-format over the whole tree
clang-format -i <files>
python3 scripts/coverage.py                       # ranks test work; not a gate

QT_FATAL_WARNINGS=1 build/linux/src/impulse <path> # any qWarning aborts with a stack
QIMGV_STALL_MS=30 build/linux/src/impulse <path>   # names UI-thread events over 30 ms

cmake --preset asan
cmake --build --preset check-asan --parallel 4
```

Use `windows-clang64` and `check-windows-clang64` in an MSYS2 clang64 shell.
The shared `check-*` build presets are the project gate. Build configurations,
including sanitizers and Miri, are declared in `CMakePresets.json`; machine
paths and preferences belong in ignored `CMakeUserPresets.json` or command-line
options. Configuring this project does not install Git hooks or modify Git
settings. SSH, sleep prevention and scheduling are personal workflows.

Under ASan a suite can go red on exit leaks with every assertion passing; the
evidence is in `Testing/Temporary/LastTest.log`, not the ctest summary. The
TSan noise baseline is `src/tests/tsan-noise.supp`.

## Discipline (each maps to an incident)

Build rules and test gates enforce mechanical constraints. The following
choices still need judgment.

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
