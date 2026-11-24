# How many workers a lint pass runs. One function, so the three passes in
# lint.py cannot drift apart again: LINT_JOBS used to cap the gcc pass alone,
# while clazy and clang-tidy hard-coded 8 and ignored it, so a desktop that
# set LINT_JOBS=2 to stay responsive still got eight ~400 MiB analyzers.
#
# The answer is the smallest of three limits:
#   - the pass's own ceiling (8 for the AST tools: measured on 133 TUs, 4
#     workers 114 s, 8 workers 64 s, 16 workers 54 s; past 8 the returns
#     flatten on memory bandwidth and header I/O);
#   - LINT_JOBS when it is a positive integer, else the core count;
#   - the memory the machine has free right now, divided by what one worker
#     peaks at. Priority (nice) keeps the desktop's CPU; it cannot give memory
#     back, and swapping is what actually freezes a desktop. A CI runner with
#     room computes the same 8 it always ran.
# Never below 1: a starved machine runs slowly, it does not refuse to run.
#
# Kept apart from lint.py because lint.py runs its scan at import; this module
# is pure and src/tests/lint_jobs_test.py imports it directly.
import os


def available_mib():
    """MemAvailable from /proc/meminfo, or None where there is no such file.

    None means "no memory limit is known", not "no memory": Windows (msys2)
    has no /proc/meminfo, and there the other two limits decide alone.
    """
    try:
        with open('/proc/meminfo', encoding='utf-8') as f:
            for line in f:
                if line.startswith('MemAvailable:'):
                    return int(line.split()[1]) // 1024
    except (OSError, ValueError, IndexError):
        pass
    return None


def lint_workers(ceiling=None, per_worker_mib=None, env=None, cpus=None, avail=None):
    """Worker count for one pass.

    ceiling: the pass's own maximum, or None for no ceiling.
    per_worker_mib: one worker's peak RSS, or None to skip the memory limit.
    env, cpus, avail: injectable for the test; default to the live machine.
    """
    env = os.environ if env is None else env
    cpus = (os.cpu_count() or 1) if cpus is None else cpus
    n = cpus
    try:
        requested = int(env.get('LINT_JOBS', '') or 0)
    except ValueError:
        requested = 0
    if requested > 0:
        n = requested
    if ceiling is not None:
        n = min(n, ceiling)
    if per_worker_mib:
        free = available_mib() if avail is None else avail
        if free is not None:
            n = min(n, free // per_worker_mib)
    return max(1, n)
