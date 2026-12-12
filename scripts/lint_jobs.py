"""AST pass limits within the shared check budget; LINT_JOBS may lower it."""
import os
from check_resources import available_mib, budget


def lint_workers(ceiling=None, per_worker_mib=None, env=None, cpus=None, avail=None):
    env = os.environ if env is None else env
    n = budget(env=env, cpus=cpus, memory=avail)['jobs']
    try:
        requested = int(env.get('LINT_JOBS', '') or 0)
    except ValueError:
        requested = 0
    if requested > 0:
        n = min(n, requested)
    if ceiling is not None:
        n = min(n, ceiling)
    if per_worker_mib:
        free = available_mib() if avail is None else avail
        if free is not None:
            n = min(n, free // per_worker_mib)
    return max(1, n)
