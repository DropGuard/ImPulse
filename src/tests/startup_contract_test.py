#!/usr/bin/env python3
import subprocess
import sys

for arguments, success in [([], True), (['require'], False)]:
    result = subprocess.run([sys.argv[1], *arguments], capture_output=True, text=True,
                            encoding='utf-8', errors='replace', timeout=10)
    if success and result.returncode != 0:
        raise RuntimeError(result.stderr)
    if not success and (result.returncode == 0 or 'application required' not in result.stderr):
        raise RuntimeError('missing application did not fail at the contract: ' + result.stderr)
print('startup, application lifetime, teardown and absent application contracts passed')
