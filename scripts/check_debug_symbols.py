#!/usr/bin/env python3
"""Check that a release ELF keeps symbols or has matching separate debug data."""
import argparse
import re
from pathlib import Path
import shutil
import subprocess
import sys


def readelf_tool():
    for name in ('llvm-readelf', 'readelf'):
        executable = shutil.which(name)
        if executable:
            return executable
    raise SystemExit('readelf or llvm-readelf is required to check debug symbols')


def run(tool, *args):
    result = subprocess.run([tool, *args], capture_output=True, text=True,
                            encoding='utf-8', errors='replace')
    if result.returncode:
        raise SystemExit(f'{Path(tool).name} failed: {result.stderr.strip()}')
    return result.stdout


def has_symbols(tool, path):
    sections = run(tool, '-S', '--wide', str(path))
    return '.symtab' in sections or '.debug_info' in sections


def has_debug_info(tool, path):
    sections = run(tool, '-S', '--wide', str(path))
    return '.debug_info' in sections or '.debug_line' in sections


def build_id(tool, path):
    notes = run(tool, '-n', str(path))
    match = re.search(r'Build ID:\s*([0-9a-fA-F]+)', notes)
    return match.group(1).lower() if match else None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=Path)
    parser.add_argument('--debug-file', type=Path,
                        help='separate debug file associated with a stripped binary')
    args = parser.parse_args()
    if not args.binary.is_file():
        raise SystemExit(f'missing binary: {args.binary}')
    tool = readelf_tool()
    if has_symbols(tool, args.binary):
        print(f'{args.binary}: symbols present')
        return 0
    if args.debug_file is None:
        raise SystemExit(f'{args.binary} is stripped; keep its symbols or pass '
                         '--debug-file with matching separate debug data')
    if not args.debug_file.is_file() or args.debug_file.stat().st_size == 0:
        raise SystemExit(f'missing separate debug file: {args.debug_file}')
    if not has_debug_info(tool, args.debug_file):
        raise SystemExit(f'{args.debug_file} has no debug_info/debug_line sections')
    binary_id = build_id(tool, args.binary)
    debug_id = build_id(tool, args.debug_file)
    if not binary_id or not debug_id or binary_id != debug_id:
        raise SystemExit(f'build id mismatch: {args.binary} has {binary_id}, '
                         f'{args.debug_file} has {debug_id}')
    print(f'{args.binary}: stripped, matched debug file {args.debug_file}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
