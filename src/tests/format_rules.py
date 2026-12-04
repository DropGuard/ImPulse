#!/usr/bin/env python3
"""The tree's style is .clang-format, and this is the gate that says so.

CTest records a missing formatter as a named skip (77). When the tool is
present, the gate checks the whole owned C++ tree, including plugins, through
tree_scope.ROOTS shared with the architecture rules. A local staged-file
check cannot establish that contract.

Skips (77) when clang-format is absent, and names how to arm it.
"""
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tree_scope  # noqa: E402  (needs the path above first)


def sources():
    for _path, rel in tree_scope.sources():
        yield rel


def main():
    tool = shutil.which('clang-format')
    if not tool:
        print('clang-format not found — install it to arm this gate')
        return 77

    files = sorted(sources())
    if not files:
        print('scanned zero files — the rule is blind, fix the walk before '
              'trusting it')
        return 1

    # Relative paths and bounded batches stay below Windows' command-line
    # limit while avoiding the startup cost of one invocation per file.
    failed = False
    out = []
    for start in range(0, len(files), 64):
        result = subprocess.run([tool, '--dry-run', '--Werror', *files[start:start + 64]],
                                cwd=ROOT, capture_output=True, text=True, encoding='utf-8', errors='replace')
        if result.returncode != 0:
            failed = True
            out.extend((result.stderr or result.stdout).strip().splitlines())
    if failed:
        print('unformatted files — run: clang-format -i <the files above>')
        # clang-format names every offending file; the summary is the head of
        # the noise, which is what a reviewer needs first
        for line in out[:20]:
            print('  ', line)
        if len(out) > 20:
            print(f'   … {len(out) - 20} more lines')
        return 1
    print(f'format clean — {len(files)} files agree with .clang-format '
          f'({os.path.basename(tool)})')
    return 0


if __name__ == '__main__':
    sys.exit(main())
