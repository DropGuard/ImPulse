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

Prepare the toolchain described in `DEVELOPING.md`, then use the shared gate:

```bash
cmake --preset linux
cmake --build --preset check-linux --parallel 4
```

On Windows, use `windows-clang64` and `check-windows-clang64` from an MSYS2
CLANG64 shell. Targeted tests and the ASan, TSan and Miri configurations are
documented in `DEVELOPING.md`. Machine-specific paths and preferences belong
in ignored `CMakeUserPresets.json` or command-line options.

## Editing discipline

- **State locks never span waits.** Scope guards so they are released before
  sleeping or waiting; holding a read lock can starve the writer. See the
  `wait_for` pattern in `engine/qimgv-engine/tests/watcher_live_tests.rs`.
- **Restore probes without losing existing edits, and rebuild the restore.**
  Restore the exact pre-probe content, not necessarily Git HEAD. Restoring an
  old mtime can leave the probed object newer than its source, so touch the
  restored source if needed and confirm the affected object is rebuilt before
  trusting the result.
