#!/usr/bin/env python3
"""Exercise fixed entries, actual native dependency invalidation and CTest policy."""
import copy
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'scripts'))
from analysis_full import complete
ENV = dict(os.environ, QIMGV_JOBS='1', LINT_JOBS='1')
ENV.pop('QIMGV_FEEDBACK_REPORT_DIR', None)


def run(command, cwd=ROOT, success=True):
    result = subprocess.run([str(arg) for arg in command], cwd=cwd, env=ENV,
                            capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=180)
    if success and result.returncode:
        raise AssertionError(f'{command}\n{result.stdout}\n{result.stderr}')
    return result


with tempfile.TemporaryDirectory(prefix='check-contract-') as temporary:
    tree = Path(temporary)
    for options in (('--profile', 'review'), ('--files', 'a.cpp'), ('--gate',), ('--no-cache',)):
        result = run([sys.executable, ROOT / 'scripts/analysis_full.py', tree, *options], success=False)
        assert result.returncode == 2, result.stderr
    # An empty/missing database can never produce a successful full report.
    (tree / 'compile_commands.json').write_text('[]', encoding='utf-8')
    result = run([sys.executable, ROOT / 'scripts/analysis_full.py', tree], success=False)
    assert result.returncode != 0
    report = json.loads((tree / 'analysis/full-report.json').read_text(encoding='utf-8'))
    assert report['status'] == 'failed'
    assert 'no source' in report['error']
    # A killed native invocation replaces an old verdict with running/failed.
    command = [sys.executable, ROOT / 'scripts/native_analysis.py', tree,
               sys.executable, '-c', 'raise SystemExit(7)']
    assert run(command, success=False).returncode == 7
    reports = list((tree / 'analysis/incremental').glob('*.json'))
    assert len(reports) == 1
    native = json.loads(reports[0].read_text(encoding='utf-8'))
    assert native['status'] == 'failed' and native['full_analysis_gate'] is False

if len(sys.argv) > 1:
    inventory = json.loads(run(['ctest', '--test-dir', sys.argv[1], '--show-only=json-v1']).stdout)
    tests = {test['name']: {p['name']: p['value'] for p in test['properties']} for test in inventory['tests']}
    for name in ('ENGINE_RUST', 'RUST_CLIPPY', 'LAYER_COMPILE', 'ANALYSIS_DRIVER', 'ANALYSIS_CLANG_BUNDLE',
                 'ANALYSIS_CPPCHECK_CACHE', 'CHECK_INFRASTRUCTURE'):
        assert tests[name]['RUN_SERIAL'] is True, name
        assert 'qimgv_heavy' in tests[name]['RESOURCE_LOCK'], name
    if 'LINT' in tests:
        assert tests['LINT']['RUN_SERIAL'] is True
        command = next(test['command'] for test in inventory['tests'] if test['name'] == 'LINT')
        assert Path(command[1]).name == 'analysis_full.py' and len(command) == 3


# Use the real production CMake integration, in an isolated miniature project.
required = ('cmake', 'ninja', 'clang-tidy', 'clazy-standalone')
if not all(shutil.which(tool) for tool in required):
    print('entry/report contracts passed; native dependency fixture skipped: missing tools')
    sys.exit(77)
with tempfile.TemporaryDirectory(prefix='native-contract-') as temporary:
    tree = Path(temporary)
    (tree / 'scripts').mkdir()
    for name in ('clang_bundle.py', 'native_analysis.py'):
        shutil.copyfile(ROOT / 'scripts' / name, tree / 'scripts' / name)
    shutil.copyfile(ROOT / '.clang-tidy', tree / '.clang-tidy')
    (tree / 'shared.h').write_text('#pragma once\ninline int value() { return 1; }\n', encoding='utf-8')
    (tree / 'a.cpp').write_text('#include "shared.h"\n#include "generated.h"\nint a() { return value() + GENERATED; }\n', encoding='utf-8')
    (tree / 'generated.in').write_text('#define GENERATED 1\n', encoding='utf-8')
    cmake = '''cmake_minimum_required(VERSION 4.2)
project(native_contract LANGUAGES CXX)
find_package(Qt6 6.9 REQUIRED COMPONENTS Core)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(QIMGV_INCREMENTAL_ANALYSIS ON)
include("@ROOT@/cmake/StaticAnalysis.cmake")
configure_file(generated.in generated.h COPYONLY)
foreach(name first second)
  add_library(${name} OBJECT a.cpp)
  target_include_directories(${name} PRIVATE "${CMAKE_BINARY_DIR}")
  target_compile_definitions(${name} PRIVATE CONFIG_${name}=1)
endforeach()
'''.replace('@ROOT@', ROOT.as_posix())
    (tree / 'CMakeLists.txt').write_text(cmake, encoding='utf-8')
    build = tree / 'build'
    configure = ['cmake', '-S', tree, '-B', build, '-G', 'Ninja']
    if shutil.which('clang++'):
        configure += ['-DCMAKE_CXX_COMPILER=' + shutil.which('clang++')]
    run(configure)
    # The official entry must succeed only with a complete fresh coverage report.
    full = run([sys.executable, ROOT / 'scripts/analysis_full.py', build])
    machine = json.loads((build / 'analysis/full-report.json').read_text(encoding='utf-8'))
    assert machine['status'] == 'passed' and machine['configurations'] == 2
    assert machine['analysis_cache'] == 'bypassed'
    assert all(row['expected_configurations'] == 2 for row in machine['coverage'])
    assert complete(machine)
    for key, value in (('scope', 'selected-sources'), ('profile', 'review'),
                       ('analysis_cache', 'cppcheck-native'), ('status', 'running'), ('configurations', 0)):
        altered = dict(machine, **{key: value})
        assert not complete(altered), f'weakened report accepted: {key}'
    partial = copy.deepcopy(machine)
    partial['coverage'][0]['expected_configurations'] = 1
    assert not complete(partial), 'missing configuration accepted'
    partial = copy.deepcopy(machine)
    partial['coverage'] = [row for row in partial['coverage'] if row['tool'] != 'cppcheck']
    assert not complete(partial), 'missing analyzer accepted'
    def compile_count():
        before = {p.name: p.read_bytes() for p in (build / 'analysis/incremental').glob('*.json')}
        run(['cmake', '--build', build, '--parallel', '1'])
        after = {p.name: p.read_bytes() for p in (build / 'analysis/incremental').glob('*.json')}
        return sum(before.get(key) != value for key, value in after.items())
    assert compile_count() == 2, 'both compile configurations must run'
    assert compile_count() == 0, 'unchanged build must not rerun native analysis'
    with (tree / 'shared.h').open('a', encoding='utf-8') as stream:
        stream.write('// changed dependency\n')
    assert compile_count() == 2, 'header consumers must rerun in both configurations'
    (tree / 'generated.in').write_text('#define GENERATED 2\n', encoding='utf-8')
    assert compile_count() == 2, 'generated header consumers must rerun'
    with (tree / '.clang-tidy').open('a', encoding='utf-8') as stream:
        stream.write('\n# changed policy\n')
    assert compile_count() == 2, 'policy change must rerun both configurations'
    with (tree / 'scripts/native_analysis.py').open('a', encoding='utf-8') as stream:
        stream.write('\n# changed driver\n')
    assert compile_count() == 2, 'analysis driver identity must invalidate feedback'
    (tree / 'src').mkdir()
    (tree / 'src/new.h').write_text('// newly available header\n', encoding='utf-8')
    assert compile_count() == 2, 'new header inventory must conservatively invalidate feedback'
    (tree / 'src/new.h').unlink()
    assert compile_count() == 2, 'deleted header inventory must invalidate feedback'
print('fixed entries, failure reports, heavy boundary and native dependencies hold')
