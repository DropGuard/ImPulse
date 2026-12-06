#!/usr/bin/env python3
# Pins scripts/lint_jobs.lint_workers, the one place every lint pass asks how
# many workers to run. The incident it guards: LINT_JOBS capped the gcc pass
# only, while clazy and clang-tidy hard-coded 8, so the knob AGENTS.md calls
# "one cap" was a cap on a third of the scan. Pure arithmetic, no tools: it
# never skips.
import os, sys
from unittest.mock import patch

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'scripts'))
from lint_jobs import lint_workers  # noqa: E402

failures = []


def expect(got, want, what):
    if got != want:
        failures.append(f'{what}: got {got}, want {want}')


# no knob: cores, under the pass ceiling
expect(lint_workers(env={}, cpus=16), 16, 'gcc pass, no LINT_JOBS, 16 cores')
expect(lint_workers(ceiling=8, env={}, cpus=16), 8, 'AST pass ceiling on 16 cores')
expect(lint_workers(ceiling=8, env={}, cpus=4), 4, 'AST pass on 4 cores')
# the knob reaches the AST passes too — the bug this file exists for
expect(lint_workers(ceiling=8, env={'LINT_JOBS': '2'}, cpus=16), 2, 'LINT_JOBS=2 caps the AST pass')
expect(lint_workers(env={'LINT_JOBS': '3'}, cpus=16), 3, 'LINT_JOBS=3 caps the gcc pass')
# the knob never raises past the pass ceiling
expect(lint_workers(ceiling=8, env={'LINT_JOBS': '32'}, cpus=64), 8, 'LINT_JOBS above the ceiling')
# unset, empty, 0, garbage and negatives all mean "no knob", as documented
for raw in ('', '0', 'abc', '-4'):
    expect(lint_workers(env={'LINT_JOBS': raw}, cpus=6), 6, f'LINT_JOBS={raw!r} means full cores')
# memory: what is free right now bounds the AST passes
expect(lint_workers(ceiling=8, per_worker_mib=450, env={}, cpus=16, avail=6 * 1024), 8, '6 GiB free fits 8')
expect(lint_workers(ceiling=8, per_worker_mib=450, env={}, cpus=16, avail=2048), 4, '2 GiB free fits 4')
expect(lint_workers(ceiling=8, per_worker_mib=450, env={}, cpus=16, avail=100), 1, 'starved: one, never zero')
# no meminfo (Windows): the memory limit is unknown, not zero
with patch('lint_jobs.available_mib', return_value=None):
    expect(lint_workers(ceiling=8, per_worker_mib=450, env={}, cpus=16), 8, 'unknown memory')
# every limit together: the smallest wins
expect(lint_workers(ceiling=8, per_worker_mib=450, env={'LINT_JOBS': '6'}, cpus=16, avail=2048), 4,
       'memory below LINT_JOBS below ceiling')

# and lint.py asks it: every pool's size comes from lint_workers, none from a
# literal or a private reading of the environment. Structural, because the
# original drift was exactly a second pool that never asked.
import ast  # noqa: E402
LINT_PY = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'scripts', 'lint.py')
with open(LINT_PY, encoding='utf-8') as f:
    src = f.read()
pools = [node for node in ast.walk(ast.parse(src, filename=LINT_PY))
         if isinstance(node, ast.Call)
         and ((isinstance(node.func, ast.Name) and node.func.id == 'ThreadPoolExecutor')
              or (isinstance(node.func, ast.Attribute)
                  and node.func.attr == 'ThreadPoolExecutor'))]
if not pools:
    failures.append('lint.py: no ThreadPoolExecutor found')
for pool in pools:
    size = next((arg.value for arg in pool.keywords if arg.arg == 'max_workers'), None)
    if not (isinstance(size, ast.Call) and isinstance(size.func, ast.Name)
            and size.func.id == 'lint_workers'):
        failures.append(f'lint.py:{pool.lineno}: a pool must be sized by lint_workers()')

for f in failures:
    print('FAIL', f)
print(f'lint_workers: {len(failures)} failure(s)')
sys.exit(1 if failures else 0)
