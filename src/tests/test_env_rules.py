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

usage: test_env_rules.py <ctest> (run from the build directory)
"""
import json
import subprocess
import sys

SENTINEL = 'QIMGV_TEST_ENV=1'
# Root-level tool checks do not launch the Qt suites: Rust checks select their
# own toolchain environment, Miri selects nightly, and LINT reads compile commands.
EXEMPT = {'ENGINE_RUST', 'RUST_CLIPPY', 'RUST_FORMAT', 'MIRI', 'LINT'}


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    out = subprocess.run([sys.argv[1], '--show-only=json-v1'], capture_output=True, check=True).stdout
    record = json.loads(out.decode('utf-8'))
    tests = record['tests']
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
        if name in EXEMPT:
            continue
        env = next((p['value'] for p in props if p['name'] == 'ENVIRONMENT'), [])
        if SENTINEL not in env:
            failures.append(f'{name}: TEST_ENV did not arrive whole (ENVIRONMENT={env})')
    exempt = EXEMPT & {t['name'] for t in tests}
    checked = len(tests) - len(exempt)
    # Check the discovered cases as well as the explicit registrations. A fixed
    # historical count rejects valid test retirement and still misses partial loss.
    if not discovered:
        failures.append('no filtered GoogleTest cases in the CTest record')
    if failures:
        print(f'{len(failures)} test(s) without the shared environment:')
        for f in failures[:25]:
            print('  ', f)
        if len(failures) > 25:
            print(f'   ... and {len(failures) - 25} more')
        return 1
    print(f'test environment OK: {checked} tests carry TEST_ENV through its sentinel; '
          f'{discovered} filtered GoogleTest cases; '
          f'{len(exempt)} exempt by design ({", ".join(sorted(exempt))})')
    return 0


if __name__ == '__main__':
    sys.exit(main())
