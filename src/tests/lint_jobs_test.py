#!/usr/bin/env python3
"""Shared CPU/memory arithmetic and nested AST limits; no external tools."""
import os
import sys
from unittest.mock import patch

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'scripts'))
from check_resources import budget, child_environment
from lint_jobs import lint_workers


def jobs(cpus, memory=65536, **env):
    return budget(env=env, cpus=cpus, memory=memory)['jobs']


assert jobs(1) == 1
assert jobs(3) == 1
assert jobs(16) == 8
assert jobs(16, QIMGV_JOBS='3') == 3
assert jobs(2, QIMGV_JOBS='12') == 12  # explicit CPU override, still memory bounded
assert jobs(32, memory=2560) == 2
assert jobs(32, memory=20) == 1
for raw in ('0', '-1', 'abc', '1.5'):
    try:
        jobs(8, QIMGV_JOBS=raw)
    except ValueError:
        pass
    else:
        raise AssertionError(f'invalid QIMGV_JOBS accepted: {raw}')
with patch('check_resources.available_mib', return_value=None):
    assert budget(env={}, cpus=8)['jobs'] == 4
    assert 'unknown' in budget(env={}, cpus=8)['reason']
assert lint_workers(env={'QIMGV_JOBS': '4', 'LINT_JOBS': '20'}, cpus=32, avail=65536) == 4
assert lint_workers(env={'QIMGV_JOBS': '4', 'LINT_JOBS': '2'}, cpus=32, avail=65536) == 2
assert lint_workers(env={}, cpus=8, avail=100, per_worker_mib=450) == 1
assert lint_workers(env={'QIMGV_JOBS': '16'}, cpus=32, avail=65536, ceiling=8) == 8
for key in ('LINT_JOBS', 'CARGO_BUILD_JOBS', 'CMAKE_BUILD_PARALLEL_LEVEL', 'CTEST_PARALLEL_LEVEL'):
    assert child_environment(3)[key] == '3'
assert child_environment(3)['RUST_TEST_THREADS'] == '1'
print('shared check budget contracts hold')
