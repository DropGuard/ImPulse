#!/usr/bin/env python3
"""Real Qt findings must survive the Clazy/clang-tidy single-frontend mode."""
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SCRIPTS = ROOT / 'scripts'
sys.path.insert(0, str(SCRIPTS))
from clang_bundle import clazy_checks

ENV = dict(os.environ, PYTHONIOENCODING='utf-8', LINT_JOBS='1')
failures = []


def check(condition, message):
    if not condition:
        failures.append(message)


def execute(command):
    return subprocess.run(command, capture_output=True, text=True,
                          encoding='utf-8', errors='replace', env=ENV, timeout=180)


def skip(reason):
    print(reason + ' — Clazy bundle test skipped')
    sys.exit(77)


def sites(report):
    found, family, key = {}, None, None
    for line in report.splitlines():
        if line.endswith(':'):
            family = line[:-1] if line[:-1] in ('clazy', 'clang-tidy', 'cppcheck') else None
            key = None
        elif family and (match := re.fullmatch(r'\s+(\d+)\s+(\S+)', line)):
            key = (family, match[2])
            found[key] = set()
        elif key and (match := re.fullmatch(r'\s+(.+):(\d+)', line)):
            found[key].add((os.path.normcase(os.path.abspath(match[1])), int(match[2])))
    return found


required = ('clazy-standalone', 'clang-tidy', 'cppcheck', 'pkg-config')
tools = {tool: shutil.which(tool) for tool in required}
tools['c++'] = shutil.which('c++') or shutil.which('clang++')
for tool, path in tools.items():
    if not path:
        skip(tool + ' not installed')

# Clazy installs its module beside the executable on Windows and in lib or the
# multiarch library directory on Unix. Missing or incompatible modules must keep
# the independent tools' complete diagnostic coverage.
bindir = Path(tools['clazy-standalone']).resolve().parent
plugin = None
for directory in (bindir, bindir.parent / 'lib'):
    for name in ('ClazyClangTidy.dll', 'ClazyClangTidy.so', 'ClazyClangTidy.dylib',
                 '*/ClazyClangTidy.so'):
        plugin = next(directory.glob(name), None)
        if plugin:
            break
    if plugin:
        break
qt = execute([tools['pkg-config'], '--cflags', 'Qt6Core'])
if qt.returncode:
    skip('Qt6Core development flags unavailable')

checks = ()
if plugin:
    try:
        checks = clazy_checks(tools['clazy-standalone'], tools['clang-tidy'], plugin)
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        print('Installed Clazy module unavailable: ' + str(error))
    cli = execute([sys.executable, str(SCRIPTS / 'clang_bundle.py'),
                   '--clazy', tools['clazy-standalone'], '--tidy', tools['clang-tidy'], '--plugin', str(plugin)])
    if checks:
        check(isinstance(checks, tuple) and len(set(checks)) == len(checks)
              and all(re.fullmatch(r'clazy-[a-z0-9-]+', name) for name in checks),
              f'the API must expose unique explicit canonical checks: {checks}')
        check(cli.returncode == 0 and cli.stdout.strip() == ','.join(checks) and not cli.stderr,
              f'the CMake-facing CLI must match the Python check tuple:\n{cli.stdout}{cli.stderr}')
    else:
        check(cli.returncode != 0 and bool(cli.stderr.strip()),
              f'the CMake-facing CLI must reject an incompatible module:\n{cli.stdout}{cli.stderr}')

# Mark Qt includes as system headers. Both modes must compare owned diagnostics;
# standalone Clazy also reports Qt implementation details without this flag.
qt_flags = []
for flag in shlex.split(qt.stdout, posix=True):
    qt_flags.extend(['-isystem', flag[2:]] if flag.startswith('-I') else [flag])

with tempfile.TemporaryDirectory(prefix='clang-bundle-') as temporary:
    build = Path(temporary)
    owned = build / 'src'
    owned.mkdir()
    header = owned / 'qt_defects.h'
    header.write_text('''\
#pragma once
#include <QObject>
class HeaderSender : public QObject {
    Q_OBJECT
signals:
    void changed();
};
class HeaderDerived : public HeaderSender {
    Q_OBJECT
signals:
    void changed();
};
class HeaderNamingDefect { int value; };
inline void header_connect(HeaderSender *sender, QObject *receiver) {
    QObject::connect(sender, &HeaderSender::changed, [receiver] { receiver->setObjectName(QStringLiteral("bad")); });
}
inline int header_branch(bool active) { if (active) return 1; else return 1; }
''', encoding='utf-8')
    database = []
    for name in ('first.cpp', 'second.cpp'):
        source = owned / name
        source.write_text('#include "qt_defects.h"\n', encoding='utf-8')
        database.append({'directory': str(build), 'file': str(source),
                         'arguments': [tools['c++'], '-std=c++20', '-fPIC', *qt_flags,
                                       '-c', str(source), '-o', str(build / (name + '.o'))]})
    (build / 'compile_commands.json').write_text(json.dumps(database), encoding='utf-8')
    cached_plugin = str(plugin) if plugin else 'QIMGV_CLAZY_TIDY_PLUGIN-NOTFOUND'
    (build / 'CMakeCache.txt').write_text(
        'QIMGV_CLAZY_TIDY_PLUGIN:FILEPATH=' + cached_plugin + '\n', encoding='utf-8')
    measured = {}
    modes = [('split', ['--separate-clang-tools']), ('auto', [])]
    if checks:
        modes.append(('fused', ['--clazy-plugin', str(plugin)]))
    for mode, options in modes:
        result = execute([sys.executable, str(SCRIPTS / 'lint.py'), str(build),
                          '--no-cache', '--profile', 'full', '--show-sites', *options])
        check(result.returncode == 0 and 'UNFINISHED' not in result.stdout,
              f'{mode} must finish a real Qt verdict:\n{result.stdout}{result.stderr}')
        phases = re.findall(r'^lint: (\S+) start\b', result.stderr, re.M)
        combined = bool(checks) and mode != 'split'
        expected = ['initialization', 'clang-combined', 'cppcheck'] if combined else [
            'initialization', 'clazy', 'clang-tidy', 'cppcheck']
        check(phases == expected, f'{mode} must run the expected frontends: {phases}')
        if mode == 'auto' and plugin and not checks:
            check('running complete tools separately' in result.stderr,
                  f'auto must explain its incompatible-module fallback:\n{result.stderr}')
        measured[mode] = {key: value for key, value in sites(result.stdout).items() if value}
    if not checks:
        requested_plugin = str(plugin or build / 'missing-ClazyClangTidy')
        result = execute([sys.executable, str(SCRIPTS / 'lint.py'), str(build),
                          '--no-cache', '--profile', 'full', '--clazy-plugin', requested_plugin])
        check(result.returncode != 0 and 'cannot use the requested Clazy clang-tidy module' in result.stderr,
              f'explicit incompatible modules must fail initialization:\n{result.stdout}{result.stderr}')
        check(re.findall(r'^lint: (\S+) start\b', result.stderr, re.M) == ['initialization'],
              f'explicit incompatible modules must fail before analyzing:\n{result.stderr}')
    required_findings = {('clazy', 'overridden-signal'), ('clazy', 'connect-3arg-lambda'),
                         ('clang-tidy', 'readability-identifier-naming'), ('clang-tidy', 'bugprone-branch-clone')}
    header_path = os.path.normcase(str(header))
    for mode, found in measured.items():
        check(required_findings <= found.keys()
              and all(len(found[key]) == 1 and next(iter(found[key]))[0] == header_path
                      for key in required_findings if key in found),
              f'{mode} must find two Qt defects plus naming and bugprone in the shared owned header: {found}')
    check(all(found == measured['split'] for found in measured.values()),
          f'split, auto and explicit fused modes must preserve every nonempty unique finding site:\n{measured}')

for failure in failures:
    print('FAIL:', failure)
print(f'Clazy bundle: {len(checks)} canonical checks, real Qt sites preserved; {len(failures)} failure(s)')
sys.exit(bool(failures))
