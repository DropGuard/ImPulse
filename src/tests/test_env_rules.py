#!/usr/bin/env python3
"""Every registered test receives the whole shared test environment.

TEST_ENV (src/tests/CMakeLists.txt) is a list, and it reaches a test through
two registration paths: add_test + set_tests_properties, which keeps the list,
and gtest_discover_tests, whose PROPERTIES serialization on this tree's Linux
CMake (4.2) kept only the first element and turned the rest into stray
"properties" named after them. Nothing failed: the discovered cases simply ran
without the environment, and a self-check registered through add_test passed
over it. So this reads ctest's own record of every case instead of trusting
either path.

TEST_ENV's last element is the sentinel QIMGV_TEST_ENV=1, so a case that has
it received the list through to its end. A property whose NAME contains "="
is the flattening's signature and fails on its own.

The same inventory checks the suite labels used by check-<binary> and the
case timeout. A missing label would silently omit a case from that entry point.

usage: test_env_rules.py <ctest> <case-seconds> <targets...> [--config=...]
Run from the build directory.
"""
import argparse
import json
from pathlib import Path
import subprocess
import sys

SENTINEL = 'QIMGV_TEST_ENV=1'
# Root-level tool checks do not launch the Qt suites: Rust checks select their
# own toolchain environment, Miri selects nightly, and LINT reads compile commands.
EXEMPT = {'ENGINE_RUST', 'RUST_CLIPPY', 'RUST_FORMAT', 'MIRI', 'LINT'}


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
    suites = dict.fromkeys(args.targets, 0)
    discovered = 0
    failures = []
    for test in tests:
        # Discovered add_test calls do not have backtraces on every CMake
        # version. Their filtered commands remain visible in CTest's record.
        if any(arg.startswith('--gtest_filter=') for arg in test.get('command', [])):
            discovered += 1
        name = test['name']
        props = test.get('properties', [])
        stray = [p['name'] for p in props if '=' in p['name']]
        if stray:
            failures.append(f'{name}: environment elements became property names: {stray}')
        values = {p['name']: p['value'] for p in props}
        timeout = values.get('TIMEOUT', 0)
        if not isinstance(timeout, (int, float)) or timeout <= 0:
            failures.append(f'{name}: missing a positive wall-clock timeout')
        command = test.get('command', [])
        program = Path(command[0]).name if command else ''
        target = program[:-4] if program.lower().endswith('.exe') else program
        labels = [label for label in values.get('LABELS', []) if label.startswith('suite_')]
        if target in suites:
            suites[target] += 1
            if labels != [f'suite_{target}']:
                failures.append(f'{name}: wrong suite selector {labels} for {target}')
            if timeout != args.case_timeout:
                failures.append(f'{name}: timeout {timeout}, expected {args.case_timeout}')
        elif labels or any(arg.startswith('--gtest_filter=') for arg in command):
            failures.append(f'{name}: unregistered suite target {target!r} ({labels})')
        if name in EXEMPT:
            continue
        env = values.get('ENVIRONMENT', [])
        if SENTINEL not in env:
            failures.append(f'{name}: TEST_ENV did not arrive whole (ENVIRONMENT={env})')
        if 'QT_FORCE_STDERR_LOGGING=1' not in env:
            failures.append(f'{name}: Qt logs are not routed to stderr')
    exempt = EXEMPT & {t['name'] for t in tests}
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
