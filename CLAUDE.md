# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

ImPulse, a qimgv fork: a Qt6 image viewer (binary `impulse`) whose directory
listing and watching live in a Rust engine (`engine/`).

**This file is a router, not a manual.** The repo keeps one source per
subject; a second copy here would drift from it. If a rule in this file and
a rule in one of the documents below disagree, fix the discrepancy instead of
growing this file.

- **[AGENTS.md](AGENTS.md)** — the agent operating manual. Everyday commands
  (build, full and single-suite tests, lint/clazy/format, sanitizer and
  profiling runs) and the operating discipline, each rule mapped to the
  incident that created it. Read it before editing anything.
- **[DEVELOPING.md](DEVELOPING.md)** — the platform contract (Linux and
  Windows/msys2), the architecture (single-writer listing, snapshots pulled
  not replayed, rows as identities, one owner per kind of file-system
  access, drafts and saves), build options, and how the test machinery
  (ctest, ASan/TSan, Miri) works.
- **[README.md](README.md)** — user-facing: what the fork changed from
  upstream.

Most structural rules are executable rather than prose: the layer include
checks and `src/tests/architecture_rules.py` run under ctest,
`actions_table.h` validates itself at compile time, ownership violations are
`qFatal`, and the pre-commit hook is the gate. The judgment calls the gates
cannot absorb are the ones AGENTS.md spells out.
