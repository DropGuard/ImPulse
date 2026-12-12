#!/usr/bin/env python3
"""One conservative process budget for a check invocation (not a host scheduler)."""
import argparse
import ctypes
import json
import os


def available_mib():
    if os.name == 'nt':
        class Memory(ctypes.Structure):
            _fields_ = [('length', ctypes.c_ulong), ('load', ctypes.c_ulong)] + [
                (name, ctypes.c_ulonglong) for name in
                ('total_phys', 'avail_phys', 'total_page', 'avail_page', 'total_virtual', 'avail_virtual', 'extended')]
        memory = Memory()
        memory.length = ctypes.sizeof(memory)
        if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(memory)):
            return memory.avail_phys // (1024 * 1024)
        return None
    try:
        with open('/proc/meminfo', encoding='utf-8') as stream:
            for line in stream:
                if line.startswith('MemAvailable:'):
                    return int(line.split()[1]) // 1024
    except (OSError, ValueError, IndexError):
        pass
    return None


def cpu_count():
    try:
        return len(os.sched_getaffinity(0))
    except (AttributeError, OSError):
        return os.cpu_count() or 1


def budget(env=None, cpus=None, memory=None):
    env = os.environ if env is None else env
    cpus = cpu_count() if cpus is None else max(1, cpus)
    raw = env.get('QIMGV_JOBS', '')
    if raw and (not raw.isdecimal() or int(raw) < 1):
        raise ValueError('QIMGV_JOBS must be a positive integer')
    requested = int(raw) if raw else max(1, cpus // 2)
    memory = available_mib() if memory is None else memory
    # Estimate, not a measured process-tree peak: leave room for the desktop.
    memory_cap = max(1, (memory - 1024) // 768) if memory is not None else requested
    jobs = min(requested, memory_cap)
    return dict(jobs=jobs, cpus=cpus, requested=requested, available_mib=memory,
                reason=('explicit QIMGV_JOBS' if raw else 'half available CPUs') +
                       ('; memory reserve 1024 MiB, allowance 768 MiB/job' if memory is not None else '; memory unknown'))


def child_environment(jobs):
    # Heavy CTest processes are exclusive. Ordinary test processes get one thread.
    return dict(QIMGV_JOBS=str(jobs), LINT_JOBS=str(jobs), CARGO_BUILD_JOBS=str(jobs),
                RUST_TEST_THREADS='1', OMP_NUM_THREADS='1', OPENBLAS_NUM_THREADS='1',
                CMAKE_BUILD_PARALLEL_LEVEL=str(jobs), CTEST_PARALLEL_LEVEL=str(jobs))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--jobs', action='store_true')
    args = parser.parse_args()
    try:
        result = budget()
    except ValueError as error:
        parser.error(str(error))
    print(result['jobs'] if args.jobs else json.dumps(result))
