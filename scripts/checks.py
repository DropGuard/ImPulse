#!/usr/bin/env python3
"""Budgeted native feedback or complete functional checks for a named preset."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import uuid

from check_resources import budget, child_environment

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('mode', choices=('feedback', 'check'))
    parser.add_argument('preset', help='feedback requires a dev-* preset; check uses its configured tree')
    args = parser.parse_args()
    if args.mode == 'feedback' and not args.preset.startswith('dev-'):
        parser.error('feedback requires a dev-* native-analysis preset')
    if not args.preset.replace('-', '').replace('_', '').isalnum():
        parser.error('preset name must contain only letters, digits, hyphens and underscores')
    report = ROOT / 'build' / 'check-reports' / (args.mode + '-' + args.preset + '.json')
    report.parent.mkdir(parents=True, exist_ok=True)
    invocations = report.parent / 'incremental' / uuid.uuid4().hex
    data = dict(scope='native-incremental' if args.mode == 'feedback' else 'functional-suite',
                full_analysis_gate=False, preset=args.preset, resources=None,
                status='running',
                coverage='Ninja dependency graph; no claim of full analysis coverage' if args.mode == 'feedback'
                else 'all registered CTest checks in configured tree')
    def save():
        temporary = report.with_suffix('.tmp')
        temporary.write_text(json.dumps(data, indent=2) + '\n', encoding='utf-8')
        temporary.replace(report)
    save()
    started = time.monotonic()
    try:
        resources = budget()
        data['resources'] = resources
        print(json.dumps(data), flush=True)
        env = dict(os.environ, **child_environment(resources['jobs']))
        if args.mode == 'feedback':
            env['QIMGV_FEEDBACK_REPORT_DIR'] = str(invocations)
        if args.mode == 'feedback':
            configure_started = time.monotonic()
            status = subprocess.call(['cmake', '--preset', args.preset], cwd=ROOT, env=env)
            data['configure_wall_seconds'] = round(time.monotonic() - configure_started, 3)
            if status:
                data.update(status='failed', exit_status=status)
                return status
        build_started = time.monotonic()
        cmd = ['cmake', '--build', '--preset', args.preset, '--parallel', str(resources['jobs'])]
        cmd += ['--target', 'feedback' if args.mode == 'feedback' else 'check']
        status = subprocess.call(cmd, cwd=ROOT, env=env)
        data['build_wall_seconds'] = round(time.monotonic() - build_started, 3)
        data['status'] = 'passed' if status == 0 else 'failed'
        data['exit_status'] = status
        return status
    except BaseException as error:
        data['status'] = 'interrupted' if isinstance(error, KeyboardInterrupt) else 'failed'
        data['error'] = str(error)
        raise
    finally:
        if args.mode == 'feedback':
            rows = [json.loads(path.read_text(encoding='utf-8')) for path in invocations.glob('*.json')]
            data['expected_invocations'] = len(rows)
            data['completed_invocations'] = sum(row['status'] == 'completed' for row in rows)
            data['invocation_reports'] = str(invocations)
            data['counts_meaning'] = 'invoked native tidy edges, not full database coverage'
        data['wall_seconds'] = round(time.monotonic() - started, 3)
        save()
        print(f'check report: {report}', flush=True)


if __name__ == '__main__':
    sys.exit(main())
