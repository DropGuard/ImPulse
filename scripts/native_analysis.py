#!/usr/bin/env python3
"""Record each native incremental tidy invocation; never a full-gate verdict."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import time


def main():
    build, *command = sys.argv[1:]
    directory = Path(os.environ.get('QIMGV_FEEDBACK_REPORT_DIR', str(Path(build) / 'analysis' / 'incremental')))
    directory.mkdir(parents=True, exist_ok=True)
    key = hashlib.sha256(json.dumps([str(Path.cwd()), command]).encode()).hexdigest()
    report = directory / (key + '.json')
    data = dict(scope='native-incremental-invocation', full_analysis_gate=False,
                command=command, directory=str(Path.cwd()), status='running', started_ns=time.time_ns())
    def save():
        temporary = report.with_suffix('.tmp')
        temporary.write_text(json.dumps(data, indent=2) + '\n', encoding='utf-8')
        temporary.replace(report)
    save()
    started = time.monotonic()
    try:
        status = subprocess.call(command)
        data.update(status='completed' if status == 0 else 'failed', exit_status=status)
        return status
    except BaseException:
        data['status'] = 'interrupted'
        raise
    finally:
        data['wall_seconds'] = round(time.monotonic() - started, 3)
        save()


if __name__ == '__main__':
    sys.exit(main())
