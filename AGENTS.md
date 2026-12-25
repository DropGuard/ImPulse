# ImPulse — agent guide

ImPulse is a qimgv fork: a Qt image viewer for Linux and Windows. The binary
is `impulse`; directory listing and watching live in the Rust `engine/`.

## Sources of truth

- [CMakePresets.json](CMakePresets.json): shared build configurations and gates.
- [DEVELOPING.md](DEVELOPING.md): platform and toolchain setup, architecture,
  ownership contracts, testing, analysis, sanitizers and packaging.
- [README.md](README.md): user-facing changes and usage.

Structural rules belong in the build and test suites. Consult those rules
and the development contract rather than maintaining a second rule list here.

## Validation

Prepare the toolchain described in `DEVELOPING.md`. During iteration, use related
checks; before a PR, use the shared build and functional gate:

```bash
cmake --preset linux
cmake --build --preset check-linux --parallel 4
```

On Windows, use `windows-clang64` and `check-windows-clang64` from an MSYS2
CLANG64 shell. Local presets omit whole-tree static analysis. Linux and Windows
merge/release gates run the full profile; scheduled/manual ASan and Miri checks
are separate. Use
`python3 scripts/analysis_full.py build/linux` for an
explicit local analysis gate. The `dev-*` presets enable native incremental
full Clazy/tidy feedback. Targeted tests, combined Clazy/tidy analysis, ASan
and Miri are documented in `DEVELOPING.md`.
Machine-specific paths and preferences belong
in ignored `CMakeUserPresets.json` or command-line options.

## Editing discipline

- **Before adding a test**, you must be able to explain what plausible failure
  it would catch and why existing safeguards would miss it. See
  [Tests and analysis](DEVELOPING.md#tests-and-analysis).
- **State locks never span waits.** Scope guards so they are released before
  sleeping or waiting; holding a read lock can starve the writer. See the
  `wait_for` pattern in `engine/qimgv-engine/tests/watcher_live_tests.rs`.
- **Restore probes without losing existing edits, and rebuild the restore.**
  Restore the exact pre-probe content, not necessarily Git HEAD. Restoring an
  old mtime can leave the probed object newer than its source, so touch the
  restored source if needed and confirm the affected object is rebuilt before
  trusting the result.
