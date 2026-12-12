#!/usr/bin/env python3
"""Run the complete registered suite with the current shared process budget."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import xml.etree.ElementTree as ET
from check_resources import budget, child_environment


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build_dir')
    parser.add_argument('configuration')
    args = parser.parse_args()
    build = Path(args.build_dir).resolve()
    directory = build / 'analysis'
    directory.mkdir(parents=True, exist_ok=True)
    report = directory / 'functional-report.json'
    junit = directory / 'functional-results.xml'
    junit.unlink(missing_ok=True)
    data = dict(scope='complete-ctest-suite', full_analysis_gate=False, status='running',
                expected=None, completed=0, configuration=args.configuration)
    def save():
        temporary = report.with_suffix('.tmp')
        temporary.write_text(json.dumps(data, indent=2) + '\n', encoding='utf-8')
        temporary.replace(report)
    save()
    started = time.monotonic()
    try:
        resources = budget()
        data['resources'] = resources
        env = dict(os.environ, **child_environment(resources['jobs']))
        base = ['ctest', '--test-dir', str(build), '-C', args.configuration]
        inventory = subprocess.run(base + ['--show-only=json-v1'], capture_output=True,
                                   text=True, encoding='utf-8', errors='replace', check=True, env=env)
        data['expected'] = len(json.loads(inventory.stdout)['tests'])
        if not data['expected']:
            raise ValueError('no registered tests')
        status = subprocess.call(base + ['--output-on-failure', '--no-tests=error',
                                         '--output-junit', str(junit), '-j', str(resources['jobs'])], env=env)
        if junit.exists():
            cases = ET.parse(junit).getroot().findall('.//testcase')
            data['completed'] = len(cases)  # completed results include explained skips
            data['skipped'] = sum(case.find('skipped') is not None for case in cases)
        data['status'] = 'passed' if status == 0 and data['completed'] == data['expected'] else 'failed'
        data['exit_status'] = status
        return status or (0 if data['status'] == 'passed' else 1)
    except BaseException as error:
        data.update(status='interrupted' if isinstance(error, KeyboardInterrupt) else 'failed', error=str(error))
        raise
    finally:
        data['wall_seconds'] = round(time.monotonic() - started, 3)
        save()
        print(f'functional report: {report}', flush=True)


if __name__ == '__main__':
    sys.exit(main())
