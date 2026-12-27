#!/usr/bin/env python3
"""Contain Windows test descendants and optionally collect exit diagnostics."""
import ctypes
import os
import subprocess
import sys


def contain(process):
    # Closing this job when CTest kills the launcher also kills its child.
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.CreateJobObjectW.restype = ctypes.c_void_p
    kernel.SetInformationJobObject.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p, ctypes.c_ulong]
    kernel.AssignProcessToJobObject.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    job = kernel.CreateJobObjectW(None, None)
    limits = ctypes.create_string_buffer(144)  # JOBOBJECT_EXTENDED_LIMIT_INFORMATION, x64
    ctypes.c_uint32.from_buffer(limits, 16).value = 0x2000  # KILL_ON_JOB_CLOSE
    if not job or not kernel.SetInformationJobObject(job, 9, limits, len(limits)) or not kernel.AssignProcessToJobObject(job, int(process._handle)):
        raise ctypes.WinError(ctypes.get_last_error())
    # ctypes returns a raw handle. Windows closes it at launcher exit, including on timeout.


def main():
    root = os.environ.get('QIMGV_EXIT_DIAGNOSTICS')
    process = subprocess.Popen(sys.argv[1:], stdout=subprocess.PIPE if root else sys.stdout,
                               stderr=subprocess.STDOUT if root else sys.stderr)
    try:
        contain(process)
    except OSError:
        process.kill()
        process.wait()
        raise
    return wait_with_diagnostics(process, root) if root else process.wait()


def wait_with_diagnostics(process, root):
    import json
    from pathlib import Path
    import shutil
    import threading
    import time

    directory = Path(root) / (str(os.getpid()) + '-' + str(time.time_ns()))
    directory.mkdir(parents=True)
    started = time.monotonic()
    returned = threading.Event()
    evidence = {'pid': process.pid, 'command': sys.argv[1:], 'python': sys.executable,
                'gdb': shutil.which('gdb'), 'cpu_count': os.cpu_count(),
                'environment': {key: value for key, value in os.environ.items()
                                if key == 'PATH' or key.startswith(('QT_', 'QIMGV_', 'RUNNER_'))}}
    (directory / 'environment.json').write_text(json.dumps(evidence, indent=2), encoding='utf-8')

    def output():
        with (directory / 'output.log').open('wb') as log:
            for line in iter(process.stdout.readline, b''):
                log.write(line)
                log.flush()
                sys.stdout.buffer.write(line)
                sys.stdout.buffer.flush()
                if b'EXIT_DIAGNOSTIC tests_returned' in line:
                    returned.set()
    reader = threading.Thread(target=output, daemon=True)
    reader.start()
    captured = False
    returned_at = None
    with (directory / 'timeline.log').open('w', encoding='utf-8', buffering=1) as timeline:
        timeline.write(f'0 pid={process.pid}\n')
        while process.poll() is None:
            elapsed = time.monotonic() - started
            if returned.is_set() and returned_at is None:
                returned_at = elapsed
                timeline.write(f'{elapsed:.3f} observed tests_returned\n')
            if not captured and (elapsed >= 20 or returned_at is not None and elapsed - returned_at >= 2):
                captured = True
                timeline.write(f'{elapsed:.3f} capture begin\n')
                try:
                    trace = subprocess.run(['gdb', '-batch', '-ex', 'set pagination off',
                                            '-ex', 'info sharedlibrary', '-ex', 'thread apply all bt',
                                            '-p', str(process.pid)], capture_output=True, timeout=6)
                    (directory / 'gdb.log').write_bytes(trace.stdout + trace.stderr)
                    timeline.write(f'{time.monotonic() - started:.3f} gdb exit={trace.returncode}\n')
                except subprocess.TimeoutExpired as error:
                    (directory / 'gdb.log').write_bytes(
                        (error.stdout or b'') + (error.stderr or b'') + b'\nGDB capture timed out\n')
                except OSError as error:
                    (directory / 'gdb.log').write_text(str(error), encoding='utf-8')
            time.sleep(.05)
        timeline.write(f'{time.monotonic() - started:.3f} child exit={process.returncode}\n')
    reader.join(timeout=1)
    # Keep successful captures too: they can explain a slow exit that recovered.
    # A detached grandchild can inherit stdout and keep the pipe open after the
    # test exits. The reader still owns output.log then: retain the evidence
    # instead of racing its writer (Windows refuses to unlink the open file).
    # Launcher exit closes the job and contains those remaining descendants.
    if not captured and process.returncode == 0 and not reader.is_alive():
        shutil.rmtree(directory)
    return process.returncode


if __name__ == '__main__':
    sys.exit(main())
