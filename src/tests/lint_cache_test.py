#!/usr/bin/env python3
"""Exercise Cppcheck's native cache through the real lint driver entry point."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

SCRIPT = Path(__file__).resolve().parents[2] / 'scripts' / 'lint.py'
WARNING = 'nullPointerRedundantCheck'
RUN = '''
import json, pathlib, runpy, sys
script, build, *options = sys.argv[1:]
sys.path.insert(0, str(pathlib.Path(script).parent))
sys.argv = [script, build, *options]
lint = runpy.run_path(script)
found = lint['cppcheck_counts'](lint['entries']())
print(json.dumps({check: sorted(sites) for check, sites in found.items()}, sort_keys=True))
'''
failures = []


def check(condition, message):
    if not condition:
        failures.append(message)


def write(path, text):
    path.write_text(text, encoding='utf-8')


def snapshot(root):
    return {str(path.relative_to(root)): (path.stat().st_mtime_ns, path.read_bytes())
            for path in root.rglob('*') if path.is_file()} if root.exists() else {}


def main():
    if not shutil.which('cppcheck'):
        print('cppcheck not installed — native cache test skipped')
        return 77
    with tempfile.TemporaryDirectory(prefix='cppcheck-cache-') as temporary:
        root = Path(temporary)
        source, build = root / 'src', root / 'build'
        source.mkdir()
        build.mkdir()
        header, a, b = source / 'shared.h', source / 'a.cpp', source / 'b.cpp'
        warning = ('int {name}(const int *p) {{ const int value = *p; '
                   'if (p) return value; return 0; }}\n')
        header_text = '#pragma once\ninline ' + warning.format(name='shared')
        write(header, header_text)
        write(a, '#include "shared.h"\n#if CACHE_MODE == 2\n' + warning.format(name='alternate') +
              '#endif\n#if CACHE_MODE == 3\n' + warning.format(name='changed') +
              '#endif\nint a(const int *p) { return shared(p); }\n')
        write(b, '#include "shared.h"\nint b(const int *p) { return shared(p); }\n'
              'int cache_model();\nvoid use_model() { cache_model(); }\n')
        model = build / 'cppcheck-qt.cfg'
        write(model, '<def format="2"/>\n')
        database = build / 'compile_commands.json'
        rows = [{'directory': str(source), 'file': str(path),
                 'arguments': ['c++', '-DCACHE_MODE=1', '-c', str(path)]} for path in (a, b)]
        write(database, json.dumps(rows))
        cache = build / '.cppcheck-cache'
        runs = 0

        def run(label, *options):
            nonlocal runs
            runs += 1
            result = subprocess.run([sys.executable, '-c', RUN, str(SCRIPT), str(build), *options],
                                    capture_output=True, text=True, encoding='utf-8', errors='replace',
                                    env=dict(os.environ, PYTHONIOENCODING='utf-8', LINT_JOBS='1'))
            check(result.returncode == 0, f'{label}: exit {result.returncode}\n{result.stdout}{result.stderr}')
            try:
                return json.loads(result.stdout)
            except ValueError:
                check(False, f'{label}: no complete findings\n{result.stdout}{result.stderr}')
                return {}

        reference = run('initial bypass', '--no-cache')
        check(not cache.exists(), '--no-cache created a native cache directory')
        check(reference.get(WARNING) == [[str(header), '2']],
              f'the fixture must report one shared-header warning: {reference}')
        cold = run('cold cache')
        check(cold == reference, f'cold findings differ from independent bypass: {cold}')
        check(bool(snapshot(cache)), 'Cppcheck did not populate its native cache')
        warm = run('warm cache')
        check(warm == reference, f'warm cache lost complete diagnostic sites: {warm}')
        before = snapshot(cache)
        check(run('warm bypass', '--no-cache') == reference, 'bypass changed the measured findings')
        check(snapshot(cache) == before, '--no-cache changed native cache bytes or mtimes')
        check(run('gate bypass', '--gate') == reference, 'gate bypass changed the measured findings')
        check(snapshot(cache) == before, '--gate changed native cache bytes or mtimes')

        # Changing a shared input must refresh both consumers instead of replaying
        # the old warning. Its timestamp is deliberately restored after the edit.
        old_stat = header.stat()
        write(header, '#pragma once\ninline int shared(const int *p) { return p ? *p : 0; }\n')
        os.utime(header, ns=(old_stat.st_atime_ns, old_stat.st_mtime_ns))
        changed = run('shared header repaired')
        check(not changed.get(WARNING), f'header repair replayed stale findings: {changed}')
        write(header, header_text)
        check(run('shared header restored') == reference, 'restored header warning was not measured')

        alternate = dict(rows[0], arguments=[argument.replace('CACHE_MODE=1', 'CACHE_MODE=2')
                                            for argument in rows[0]['arguments']])
        write(database, json.dumps([rows[0], alternate, rows[1]]))
        multiple = run('two configurations')
        expected = sorted([[str(header), '2'], [str(a), '3']])
        check(multiple.get(WARNING) == expected, f'alternate configuration was not checked: {multiple}')
        changed_first = dict(rows[0], arguments=[argument.replace('CACHE_MODE=1', 'CACHE_MODE=3')
                                                for argument in rows[0]['arguments']])
        write(database, json.dumps([changed_first, alternate, rows[1]]))
        changed = run('first configuration changed')
        check(changed.get(WARNING) == sorted(expected + [[str(a), '6']]),
              f'changed nonrepresentative command reused stale results: {changed}')
        check(run('multiple configurations bypass', '--no-cache') == changed,
              'native cache findings differ from independent multi-configuration analysis')
        write(database, json.dumps(rows))
        check(run('original commands restored') == reference, 'old configuration findings survived restoration')

        model_stat = model.stat()
        write(model, '<def format="2"><function name="cache_model"><use-retval/></function></def>\n')
        os.utime(model, ns=(model_stat.st_atime_ns, model_stat.st_mtime_ns))
        modeled = run('Qt model content changed')
        check(modeled.get('ignoredReturnValue') == [[str(b), '4']],
              f'model change did not produce its real warning: {modeled}')
        check(run('changed Qt model warm') == modeled, 'warm native cache lost the model warning')
        check(run('changed Qt model bypass', '--no-cache') == modeled,
              'cached model findings differ from independent analysis')
        write(model, '<def format="2"/>\n')
        check(run('Qt model restored') == reference, 'old model findings survived restoration')

    if failures:
        print('\n'.join(f'FAIL: {failure}' for failure in failures))
        return 1
    print(f'Cppcheck native cache contract holds ({runs} real driver calls)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
