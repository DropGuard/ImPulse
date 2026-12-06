#!/usr/bin/env python3
"""Observe a newly installed application's own visible Win32 window."""
import ctypes
from ctypes import wintypes
import subprocess
import time
from pathlib import Path


def check_native_window(executable: Path, image: Path, env: dict, cwd: Path) -> dict:
    user32 = ctypes.WinDLL('user32', use_last_error=True)
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    user32.EnumWindows.argtypes = [callback_type, wintypes.LPARAM]
    user32.EnumWindows.restype = wintypes.BOOL
    user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    user32.GetWindowThreadProcessId.restype = wintypes.DWORD
    user32.IsWindowVisible.argtypes = [wintypes.HWND]
    user32.IsWindowVisible.restype = wintypes.BOOL
    user32.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
    user32.GetWindowTextW.restype = ctypes.c_int
    native_env = {**env, 'QT_QPA_PLATFORM': 'windows'}
    process = subprocess.Popen([str(executable), str(image)], env=native_env, cwd=cwd,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    observed = {}
    started = time.monotonic()

    @callback_type
    def visit(window, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(window, ctypes.byref(owner))
        if owner.value == process.pid and user32.IsWindowVisible(window):
            title = ctypes.create_unicode_buffer(1024)
            user32.GetWindowTextW(window, title, len(title))
            if title.value:
                observed.update(title=title.value, visible=True)
        return True

    try:
        deadline = started + 20
        while process.poll() is None and time.monotonic() < deadline:
            user32.EnumWindows(visit, 0)
            if observed:
                break
            time.sleep(0.05)
        if not observed:
            raise RuntimeError('No visible window owned by the installed application appeared')
        # Wait for image load and delayed plugin initialization, not just the
        # first show event. A later fatal warning must still fail verification.
        try:
            process.wait(timeout=2)
        except subprocess.TimeoutExpired:
            pass
        if process.poll() is not None:
            raise RuntimeError(f'The installed application exited during startup: {process.returncode}')
        observed.update(checked=True, startupSeconds=round(time.monotonic() - started, 3))
        return observed
    finally:
        if process.poll() is None:
            process.terminate()  # only this verification process
        stdout, stderr = process.communicate(timeout=10)
        if not observed and stderr:
            print(stderr.decode('utf-8', errors='replace'), flush=True)
        if observed:
            observed['stdout'] = stdout.decode('utf-8', errors='replace')
            observed['stderr'] = stderr.decode('utf-8', errors='replace')
