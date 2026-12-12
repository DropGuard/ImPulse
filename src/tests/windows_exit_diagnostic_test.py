#!/usr/bin/env python3
"""A detached stdout holder must not turn a successful test into a failure."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

if sys.platform != 'win32':
    print('Windows pipe sharing contract requires native Windows')
    sys.exit(77)

launcher = Path(__file__).resolve().parents[2] / 'scripts/windows_exit_diagnostic.py'
with tempfile.TemporaryDirectory(prefix='impulse-exit-contract-') as temporary:
    root = Path(temporary)
    for inherited in (False, True):
        evidence = root / str(inherited)
        child = ('import subprocess,sys; '
                 'subprocess.Popen([sys.executable,"-c","import time; time.sleep(15)"]); '
                 if inherited else '')
        child += 'print("EXIT_DIAGNOSTIC tests_returned", flush=True)'
        result = subprocess.run([sys.executable, str(launcher), sys.executable, '-c', child],
                                env=dict(os.environ, QIMGV_EXIT_DIAGNOSTICS=str(evidence)),
                                capture_output=True, timeout=20)
        assert result.returncode == 0, result.stdout + result.stderr
        directories = list(evidence.iterdir())
        assert bool(directories) == inherited, directories
        if inherited:
            assert b'tests_returned' in (directories[0] / 'output.log').read_bytes()
print('Windows normal cleanup and inherited stdout retention passed')
