#!/usr/bin/env python3
"""Report Rust workspace coverage using the Rust toolchain's llvm-tools.

Write line, function and region counts to build/coverage/coverage-summary.json.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / 'build' / 'coverage'


def run(command, cwd=ROOT, env=None, capture=True):
    result = subprocess.run(command, cwd=cwd, env=env, capture_output=capture,
                            text=True, encoding='utf-8', errors='replace')
    return result


def require(result, what):
    if result.returncode:
        if result.stdout:
            print(result.stdout[-3000:], end='' if result.stdout.endswith('\n') else '\n')
        if result.stderr:
            print(result.stderr[-3000:], file=sys.stderr,
                  end='' if result.stderr.endswith('\n') else '\n')
        raise SystemExit(f'{what} failed with exit code {result.returncode}')


def percent(covered, total):
    return round(100.0 * covered / total, 1) if total else 0.0


def rust_llvm_tool(name):
    result = run(['rustc', '--print', 'sysroot'])
    if result.returncode == 0:
        sysroot = Path(result.stdout.strip())
        version = run(['rustc', '-vV'])
        host = ''
        if version.returncode == 0:
            for line in version.stdout.splitlines():
                if line.startswith('host:'):
                    host = line.split(':', 1)[1].strip()
                    break
        if host:
            candidate = sysroot / 'lib' / 'rustlib' / host / 'bin' / name
            if candidate.exists():
                return str(candidate)
    for candidate in (shutil.which(name), shutil.which(name + '-21'), shutil.which(name + '-23')):
        if candidate:
            return candidate
    raise SystemExit(f'{name} not found — install the Rust llvm-tools component: '
                     'rustup component add llvm-tools')


def rust_coverage():
    target = BUILD / 'rust-target'
    profile_dir = BUILD / 'rust-profraw'
    if profile_dir.exists():
        shutil.rmtree(profile_dir)
    profile_dir.mkdir(parents=True)
    env = dict(os.environ,
               CARGO_TARGET_DIR=str(target),
               CARGO_INCREMENTAL='0',
               RUSTFLAGS='-Cinstrument-coverage')
    build_env = dict(env, LLVM_PROFILE_FILE=str(profile_dir / 'build-%p-%m.profraw'))
    result = run(['cargo', 'test', '--workspace', '--no-run', '--message-format=json'],
                 env=build_env)
    require(result, 'rust coverage build')
    shutil.rmtree(profile_dir)
    profile_dir.mkdir(parents=True)
    executables = []
    for line in result.stdout.splitlines():
        try:
            message = json.loads(line)
        except json.JSONDecodeError:
            continue
        if (message.get('reason') == 'compiler-artifact'
                and message.get('profile', {}).get('test')
                and message.get('executable')):
            executable = Path(message['executable'])
            if executable.exists():
                executables.append(str(executable))
    if not executables:
        raise SystemExit('cargo produced no test executables for Rust coverage')
    test_env = dict(env)
    test_env['LLVM_PROFILE_FILE'] = str(profile_dir / '%p-%m.profraw')
    result = run(['cargo', 'test', '--workspace'], env=test_env)
    require(result, 'rust coverage tests')
    profraw = sorted(profile_dir.glob('*.profraw'))
    if not profraw:
        raise SystemExit('no Rust .profraw files — instrumented tests produced no profile data?')
    profdata = BUILD / 'rust.profdata'
    merge = [rust_llvm_tool('llvm-profdata'), 'merge', '-sparse',
             *[str(path) for path in profraw], '-o', str(profdata)]
    result = run(merge)
    require(result, 'llvm-profdata merge')
    command = [rust_llvm_tool('llvm-cov'), 'export', '--summary-only',
               '--instr-profile', str(profdata), '--format=text']
    for executable in executables:
        command += ['--object', executable]
    result = run(command)
    require(result, 'llvm-cov export')
    blob = json.loads(result.stdout)
    files = []
    for entry in blob.get('data', [{}])[0].get('files', []):
        filename = entry.get('filename', '')
        try:
            relative = str(Path(filename).resolve().relative_to(ROOT))
        except ValueError:
            continue
        if not relative.startswith(('engine/', 'src/')) or '/tests/' in relative:
            continue
        summary = entry.get('summary', {})
        lines = summary.get('lines', {})
        functions = summary.get('functions', {})
        regions = summary.get('regions', {})
        files.append({
            'file': relative,
            'lines': {'covered': lines.get('covered', 0), 'total': lines.get('count', 0)},
            'functions': {'covered': functions.get('covered', 0), 'total': functions.get('count', 0)},
            'regions': {'covered': regions.get('covered', 0), 'total': regions.get('count', 0)},
        })
    if not files:
        raise SystemExit('llvm-cov returned no owned Rust files')
    covered_lines = sum(entry['lines']['covered'] for entry in files)
    total_lines = sum(entry['lines']['total'] for entry in files)
    covered_funcs = sum(entry['functions']['covered'] for entry in files)
    total_funcs = sum(entry['functions']['total'] for entry in files)
    print(f"Rust workspace: {covered_lines}/{total_lines} lines = "
          f"{percent(covered_lines, total_lines):.0f}% covered; "
          f"{covered_funcs}/{total_funcs} functions = {percent(covered_funcs, total_funcs):.0f}%")
    print('\nRust files, most uncovered:')
    for entry in sorted(files, key=lambda item: -(item['lines']['total'] - item['lines']['covered']))[:15]:
        covered = entry['lines']['covered']
        total = entry['lines']['total']
        uncovered = total - covered
        if total:
            print(f"  {uncovered:5d}/{total:5d} uncovered ({100 * covered / total:3.0f}%)  {entry['file']}")
    print()
    return {
        'lines': {'covered': covered_lines, 'total': total_lines,
                  'percent': percent(covered_lines, total_lines)},
        'functions': {'covered': covered_funcs, 'total': total_funcs,
                      'percent': percent(covered_funcs, total_funcs)},
        'files': files,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    # Keep the existing standalone Rust invocation usable.
    parser.add_argument('--rust-only', action='store_true', help=argparse.SUPPRESS)
    parser.parse_args()
    BUILD.mkdir(parents=True, exist_ok=True)
    report = {'rust': rust_coverage()}
    output = BUILD / 'coverage-summary.json'
    output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(f'coverage report: {output}')


if __name__ == '__main__':
    sys.exit(main())
