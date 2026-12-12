#!/usr/bin/env python3
"""Run the standard tidy assertion check with Qt debug assertions visible.

Analyze every owned production compile-database entry. Clang handles real header
lookup, macro includes and platform preprocessing; this adapter neither selects
assertion sites nor judges side effects. Only this pass expands debug assertions.
"""
import concurrent.futures
import json
import os
import shutil
import subprocess
import sys
from layer_compile import ROOT, absolute, command_argv, syntax_command
import tree_scope

sys.path.insert(0, os.path.join(ROOT, 'scripts'))
from lint_jobs import lint_workers


def analyze(tidy, source, flags, directory):
    return subprocess.run([tidy, source, '--config-file=' + os.path.join(ROOT, '.clang-tidy'),
                           '--checks=-*,bugprone-assert-side-effect',
                           '--warnings-as-errors=bugprone-assert-side-effect', '--',
                           *flags, '-DQT_FORCE_ASSERTS', '-UNDEBUG', '-Wno-error'], cwd=directory,
                          capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=60)


def check(build):
    tidy = shutil.which('clang-tidy')
    if not tidy:
        raise RuntimeError('clang-tidy is required for Qt assertion contracts')
    owned = {os.path.realpath(path) for path, rel in tree_scope.sources()
             if not rel.startswith('src/tests/')}
    with open(os.path.join(build, 'compile_commands.json'), encoding='utf-8') as stream:
        database = json.load(stream)
    commands = []
    for entry in database:
        directory = absolute(entry['directory'], build)
        source = absolute(entry['file'], directory)
        if source in owned:
            flags = syntax_command(command_argv(entry, directory), source, directory)[1:-3]
            commands.append((source, flags, directory))
    if not commands:
        raise RuntimeError('no owned production compile commands; reconfigure this checkout')
    workers = lint_workers(per_worker_mib=768)
    print(f'Qt assertions: standard tidy check on {len(commands)} production configurations, '
          f'{workers} workers', flush=True)
    failures = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as executor:
        pending = {executor.submit(analyze, tidy, *command): command[0] for command in commands}
        for completed, future in enumerate(concurrent.futures.as_completed(pending), 1):
            result = future.result()
            if result.returncode:
                failures.append(pending[future] + '\n' + result.stdout + result.stderr)
            if completed % 25 == 0 or completed == len(commands):
                print(f'Qt assertions: completed {completed}/{len(commands)} configurations', flush=True)
    if failures:
        raise RuntimeError('assert contract failed:\n' + '\n'.join(failures))
    print('Qt assertion contract passed: every selected production configuration, '
          'with compiler-resolved active headers (no include traversal or site heuristic)')


if __name__ == '__main__':
    check(os.path.realpath(sys.argv[1]))
