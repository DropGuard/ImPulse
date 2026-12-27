#!/usr/bin/env python3
"""Check the configured CTest inventory for environment, selectors, timeouts and locks.

Explicit registrations carry TEST_ENV in ENVIRONMENT. GoogleTest discovery
requires the same variables in its launcher. ARCH_RULES supplies the reference
without its Python-only entries. Run from the build directory.
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

SENTINEL = 'QIMGV_TEST_ENV=1'
# Root-level tool checks do not launch the Qt suites: Rust checks select their
# own toolchain environment, Miri selects nightly, and LINT reads compile commands.
EXEMPT = {'ENGINE_RUST', 'RUST_CLIPPY', 'RUST_FORMAT', 'MIRI', 'LINT'}
HEAVY = {'ENGINE_RUST', 'RUST_CLIPPY', 'LAYER_COMPILE', 'ANALYSIS_DRIVER',
         'ANALYSIS_CLANG_BUNDLE', 'ANALYSIS_CPPCHECK_CACHE', 'CHECK_INFRASTRUCTURE', 'BOUNDARY_COMPILE'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('ctest')
    parser.add_argument('case_timeout', type=int)
    parser.add_argument('targets', nargs='+')
    parser.add_argument('--config', default='')
    args = parser.parse_args()
    out = subprocess.run([args.ctest, '--show-only=json-v1', '-C', args.config],
                         capture_output=True, check=True).stdout
    record = json.loads(out.decode('utf-8'))
    tests = record['tests']
    names = {t['name'] for t in tests}
    failures = [f'{name}: missing required test' for name in sorted(HEAVY - names)]
    reference = next(t for t in tests if t['name'] == 'ARCH_RULES')
    reference_props = {p['name']: p['value'] for p in reference.get('properties', [])}
    reference_env = [entry for entry in reference_props.get('ENVIRONMENT', [])
                     if not entry.startswith('PYTHON')]
    suites = dict.fromkeys(args.targets, 0)
    discovered = 0
    for test in tests:
        # Discovered add_test calls lack source backtraces. Their filtered
        # commands remain visible in CTest's record.
        command = test.get('command', [])
        is_gtest = any(arg.startswith('--gtest_filter=') for arg in command)
        if is_gtest:
            discovered += 1
        name = test['name']
        props = test.get('properties', [])
        stray = [p['name'] for p in props if '=' in p['name']]
        if stray:
            failures.append(f'{name}: environment elements became property names: {stray}')
        values = {p['name']: p['value'] for p in props}
        if name in HEAVY or name in ('LINT', 'MIRI'):
            if values.get('RUN_SERIAL') is not True or 'qimgv_heavy' not in values.get('RESOURCE_LOCK', []):
                failures.append(f'{name}: requires RUN_SERIAL and the qimgv_heavy lock')
        if name == 'LINT' and (len(command) != 3 or Path(command[1]).name != 'analysis_full.py'):
            failures.append('LINT: expected the full analysis entry with only the build directory')
        timeout = values.get('TIMEOUT', 0)
        if not isinstance(timeout, (int, float)) or timeout <= 0:
            failures.append(f'{name}: missing a positive wall-clock timeout')
        launch_env = None
        if is_gtest:
            if (len(command) >= 5 and Path(command[0]).name.lower().removesuffix('.exe') == 'cmake'
                    and command[1:3] == ['-E', 'env'] and '--' in command[3:]):
                separator = command.index('--', 3)
                launch_env = command[3:separator]
                # CMake's Windows launcher normalizes PATH through CreateProcess;
                # MSYS may expand it with inherited entries even when the same
                # configured value is present in CTest's ENVIRONMENT property.
                # Compare every controlled variable exactly and require the
                # launcher PATH to retain the configured toolchain prefix.
                comparable_launch = [entry for entry in launch_env if not entry.startswith('PATH=')]
                comparable_reference = [entry for entry in reference_env if not entry.startswith('PATH=')]
                launch_path = next((entry[5:] for entry in launch_env if entry.startswith('PATH=')), '')
                reference_path = next((entry[5:] for entry in reference_env if entry.startswith('PATH=')), '')
                path_matches = launch_path == reference_path or (
                    os.name == 'nt' and launch_path.startswith(reference_path + ';'))
                if comparable_launch != comparable_reference or not path_matches:
                    failures.append(f'{name}: launcher and shared environments differ')
                command = command[separator + 1:]
            else:
                failures.append(f'{name}: discovery does not use the shared environment launcher')
        # CMake writes suite executables as absolute paths, including behind a
        # TEST_LAUNCHER. Bare positional target names passed to this inventory
        # are not executable paths.
        if is_gtest:
            filter_index = next(i for i, arg in enumerate(command) if arg.startswith('--gtest_filter='))
            executable_args = command[:filter_index]
        else:
            executable_args = command
        programs = [Path(arg).name.lower().removesuffix('.exe')
                    for i, arg in enumerate(executable_args) if i == 0 or Path(arg).is_absolute()]
        target = '' if name in EXEMPT else next((program for program in programs if program in suites), '')
        labels = [label for label in values.get('LABELS', []) if label.startswith('suite_')]
        if target in suites:
            suites[target] += 1
            if labels != [f'suite_{target}']:
                failures.append(f'{name}: wrong suite selector {labels} for {target}')
            if timeout != args.case_timeout:
                failures.append(f'{name}: timeout {timeout}, expected {args.case_timeout}')
        elif labels or is_gtest:
            failures.append(f'{name}: unregistered suite target {target!r} ({labels})')
        env = launch_env if launch_env is not None else values.get('ENVIRONMENT', [])
        if name in EXEMPT:
            continue
        if SENTINEL not in env:
            failures.append(f'{name}: TEST_ENV did not arrive whole (ENVIRONMENT={env})')
        if 'QT_FORCE_STDERR_LOGGING=1' not in env:
            failures.append(f'{name}: Qt logs are not routed to stderr')
    exempt = EXEMPT & names
    checked = len(tests) - len(exempt)
    # Check the discovered cases as well as the explicit registrations. A fixed
    # historical count rejects valid test retirement and still misses partial loss.
    if not discovered:
        failures.append('no filtered GoogleTest cases in the CTest record')
    for target, count in suites.items():
        if not count:
            failures.append(f'{target}: no registered cases in this configuration')
    if failures:
        print(f'{len(failures)} test registration error(s):')
        for f in failures[:25]:
            print('  ', f)
        if len(failures) > 25:
            print(f'   ... and {len(failures) - 25} more')
        return 1
    print(f'test environment OK: {checked} tests carry TEST_ENV through its sentinel; '
          f'{discovered} filtered GoogleTest cases; '
          f'{len(suites)} suites use {args.case_timeout}s and their check selectors; '
          f'{len(exempt)} exempt by design ({", ".join(sorted(exempt))})')
    return 0


if __name__ == '__main__':
    sys.exit(main())
