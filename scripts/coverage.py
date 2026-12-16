#!/usr/bin/env python3
"""Line/branch coverage reports for the C++ suites and the Rust workspace.

C++ uses the shared GCC coverage preset over all registered C++ GoogleTest
suites. Rust uses rustc's instrument-coverage profile data with the matching
LLVM tools from the Rust toolchain (install `llvm-tools`). Coverage is a
priority-sorting report, not a percentage gate; output JSON lives under
build/coverage/coverage-summary.json.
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
sys.path.insert(0, str(ROOT / 'scripts'))
from check_resources import budget  # noqa: E402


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


def cpp_coverage(jobs):
    result = run(['cmake', '--preset', 'coverage'])
    require(result, 'coverage configure')
    result = run(['cmake', '--build', '--preset', 'coverage', '--parallel', str(jobs)])
    require(result, 'coverage build')
    for gcda in BUILD.rglob('*.gcda'):
        gcda.unlink()
    env = dict(os.environ, QT_QPA_PLATFORM=os.environ.get('QT_QPA_PLATFORM', 'offscreen'))
    result = run(['ctest', '--test-dir', str(BUILD), '--output-on-failure',
                  '--no-tests=error', '-L', '^suite_', '-j', str(jobs)], env=env)
    require(result, 'coverage C++ suite')

    stats = {}
    das = sorted(BUILD.rglob('*.gcda'))
    if not das:
        raise SystemExit('no .gcda files — the coverage build produced no test runs?')
    for gcda in das:
        result = run(['gcov', '--json-format', '-t', str(gcda)])
        if result.returncode:
            raise SystemExit(f'gcov failed on {gcda}: {result.stderr[-500:]}')
        try:
            blob = json.loads(result.stdout)
            files = blob['files']
        except (json.JSONDecodeError, KeyError) as error:
            raise SystemExit(f'unexpected gcov JSON shape from {gcda}: {error}')
        cwd_field = blob.get('current_working_directory', '')

        def absolutize(path):
            return path if os.path.isabs(path) else os.path.join(cwd_field, path)

        for entry in files:
            source = os.path.normpath(absolutize(entry['file']))
            if not source.startswith(str(ROOT / 'src') + os.sep):
                continue
            if source.endswith('.moc') or '3rdparty' in source:
                continue
            relative = source[len(str(ROOT / 'src')) + 1:].replace(os.sep, '/')
            slot = stats.setdefault(relative, {'lines': [0, 0], 'branches': [0, 0]})
            for line in entry['lines']:
                slot['lines'][0 if line['count'] > 0 else 1] += 1
                for branch in line.get('branches', []):
                    slot['branches'][0 if branch.get('count', 0) > 0 else 1] += 1

    def is_gui(name):
        return name.split('/', 1)[-1].startswith('gui/')

    logic = {name: values for name, values in stats.items()
             if not is_gui(name) and not name.startswith('tests/')}
    gui = {name: values for name, values in stats.items() if is_gui(name)}

    def totals(selection):
        lines = [sum(v['lines'][i] for v in selection.values()) for i in (0, 1)]
        branches = [sum(v['branches'][i] for v in selection.values()) for i in (0, 1)]
        return {
            'lines': {'covered': lines[0], 'total': lines[0] + lines[1],
                      'percent': percent(lines[0], lines[0] + lines[1])},
            'branches': {'covered': branches[0], 'total': branches[0] + branches[1],
                         'percent': percent(branches[0], branches[0] + branches[1])},
        }

    def render(label, selection):
        summary = totals(selection)
        line_count = summary['lines']
        branch_count = summary['branches']
        print(f"{label}: {line_count['covered']}/{line_count['total']} lines = "
              f"{line_count['percent']:.0f}% covered", end='')
        if branch_count['total']:
            print(f"; {branch_count['covered']}/{branch_count['total']} branches = "
                  f"{branch_count['percent']:.0f}%")
        else:
            print()
        print(f"\n{label}, most uncovered:")
        for name, values in sorted(selection.items(),
                                   key=lambda item: -(item[1]['lines'][1] / max(1, sum(item[1]['lines']))))[:15]:
            covered, uncovered = values['lines']
            total = covered + uncovered
            if total:
                print(f"  {uncovered:5d}/{total:5d} uncovered ({100 * covered / total:3.0f}%)  {name}")
        print(f"\n{label} files at 100%: {sum(1 for c, u in (v['lines'] for v in selection.values()) if u == 0)}"
              f" / {len(selection)}\n")

    render('logic layer', logic)
    render('gui layer', gui)
    files = {}
    for name, values in stats.items():
        files[name] = {
            'lines': {'covered': values['lines'][0], 'uncovered': values['lines'][1]},
            'branches': {'covered': values['branches'][0], 'uncovered': values['branches'][1]},
        }
    return {'logic': totals(logic), 'gui': totals(gui), 'files': files}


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


def rust_coverage(jobs):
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
    parser.add_argument('--cpp-only', action='store_true')
    parser.add_argument('--rust-only', action='store_true')
    args = parser.parse_args()
    if args.cpp_only and args.rust_only:
        parser.error('choose at most one of --cpp-only and --rust-only')
    BUILD.mkdir(parents=True, exist_ok=True)
    jobs = budget()['jobs']
    report = {}
    if not args.rust_only:
        report['cpp'] = cpp_coverage(jobs)
    if not args.cpp_only:
        report['rust'] = rust_coverage(jobs)
    output = BUILD / 'coverage-summary.json'
    output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(f'coverage report: {output}')


if __name__ == '__main__':
    sys.exit(main())
