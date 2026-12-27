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

# The native fixture has no imports. A stale BMI can still make a removed API
# look valid, and a failed build can stop Ninja before the full driver starts.
compiler = shutil.which('clang++') or shutil.which('clang++-21')
if len(sys.argv) > 1:
    cache = (Path(sys.argv[1]) / 'CMakeCache.txt').read_text(encoding='utf-8')
    configured = next(line.partition('=')[2] for line in cache.splitlines()
                      if line.startswith('CMAKE_CXX_COMPILER:'))
    if 'clang' in Path(configured).name:
        compiler = configured
if not compiler:
    print('native dependencies passed; module fixture skipped: missing Clang')
    sys.exit(77)
with tempfile.TemporaryDirectory(prefix='module-contract-') as temporary:
    tree = Path(temporary)
    build = tree / 'build'
    cmake = '''cmake_minimum_required(VERSION 4.2)
project(module_contract LANGUAGES CXX)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Match production scanning. Global scanning can add synthetic libc++ modules
# to the CLANG64 database even though neither fixture source imports std.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
include("@ROOT@/cmake/StaticAnalysis.cmake")
add_library(provider STATIC)
target_sources(provider PUBLIC FILE_SET CXX_MODULES FILES api.cpp)
add_library(client OBJECT client.cpp)
set_source_files_properties(client.cpp PROPERTIES CXX_SCAN_FOR_MODULES ON)
target_link_libraries(client PRIVATE provider)
qimgv_add_analysis_targets(client)
'''.replace('@ROOT@', ROOT.as_posix())
    (tree / 'CMakeLists.txt').write_text(cmake, encoding='utf-8')
    (tree / 'api.cpp').write_text('export module probe;\n#include "api.h"\n', encoding='utf-8')
    header = tree / 'api.h'
    original = b'export int answer() { return 42; }\n'
    header.write_bytes(original)
    client = tree / 'client.cpp'
    client.write_text('import probe;\nint readValue() { return answer(); }\n', encoding='utf-8')
    run(['cmake', '-S', tree, '-B', build, '-G', 'Ninja', '-DCMAKE_CXX_COMPILER=' + compiler])
    report = build / 'analysis/full-report.json'
    full = [sys.executable, ROOT / 'scripts/analysis_full.py', build]
    target = ['cmake', '--build', build, '--target', 'analysis-full', '--parallel', '1']
    run(full)
    machine = json.loads(report.read_bytes())
    assert complete(machine) and machine['configurations'] == machine['sources'] == 2
    bmi = next(build.rglob('probe.pcm'))
    database = json.loads((build / 'compile_commands.json').read_bytes())
    assert sorted(Path(row['file']).name for row in database) == ['api.cpp', 'client.cpp']
    objects = [build / row['output'] for row in database] + [bmi]
    before = [path.stat().st_mtime_ns for path in objects]
    repeat = run(target)
    assert (repeat.stdout + repeat.stderr).count('lint: cppcheck start') == 1
    assert complete(json.loads(report.read_bytes()))
    assert before == [path.stat().st_mtime_ns for path in objects]
    try:
        # Only a depfile knows this header. A stamp based on SOURCES misses it.
        header.write_bytes(original.replace(b'answer', b'otherAnswer'))
        failed = run(target, success=False)
        assert failed.returncode and 'answer' in failed.stdout + failed.stderr
        assert 'lint: initialization start' not in failed.stdout + failed.stderr
        assert not report.exists() or json.loads(report.read_bytes())['status'] == 'failed'
        assert run(full, success=False).returncode
        assert json.loads(report.read_bytes())['status'] == 'failed'
    finally:
        header.write_bytes(original)
        run([sys.executable, ROOT / 'scripts/lint.py', build, '--files', client])
        assert all(path.stat().st_mtime_ns > old for path, old in zip(objects, before))
print('fixed entries, failure reports, heavy boundary, native and module dependencies hold')
