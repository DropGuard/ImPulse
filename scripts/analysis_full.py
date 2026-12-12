#!/usr/bin/env python3
"""Formal full-database analysis. No profile, file selection or cache switches."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

from check_resources import budget, child_environment


def complete(report):
    rows = report.get('coverage', [])
    tools = {row['tool'] for row in rows}
    configs = report.get('configurations', 0)
    return (report.get('status') == 'passed' and report.get('scope') == 'complete-database'
            and report.get('profile') == 'full' and report.get('full_analysis_gate') is True
            and report.get('analysis_cache') == 'bypassed' and configs > 0
            and tools in ({'clang-combined', 'cppcheck'}, {'clazy', 'clang-tidy', 'cppcheck'})
            and all(row['expected_configurations'] == configs for row in rows)
            and len(rows) == len(tools)
            and all(row.get('expected_invocations', 0) > 0
                    and row.get('failed_invocations', 0) == 0
                    and row.get('completed_invocations') == row.get('expected_invocations')
                    for row in rows if row['tool'] != 'cppcheck')
            and all(row['expected_sources'] > 0 and row['completed_sources'] == row['expected_sources']
                    for row in rows if row['tool'] == 'cppcheck'))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build_dir')
    args = parser.parse_args()
    # Preserve a caller's symlink spelling. CMake may write that same spelling
    # into compile_commands.json, and Cppcheck path exclusions/suppressions need
    # to match the paths used by those compiler arguments.
    build = Path(os.path.abspath(args.build_dir))
    report_path = build / 'analysis' / 'full-report.json'
    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text('{"status":"running","entry":"analysis_full"}\n', encoding='utf-8')
    try:
        resources = budget()
        print('FULL ANALYSIS: complete compilation database; full profile; analysis caches bypassed', flush=True)
        status = subprocess.call([sys.executable, str(Path(__file__).with_name('lint.py')), str(build),
                                  '--profile', 'full', '--gate', '--no-cache', '--show-sites'],
                                 env=dict(os.environ, **child_environment(resources['jobs'])))
        if status == 0 and not complete(json.loads(report_path.read_text(encoding='utf-8'))):
            raise ValueError('full analysis returned no complete coverage report')
        return status
    except BaseException as error:
        report_path.write_text(json.dumps(dict(status='interrupted' if isinstance(error, KeyboardInterrupt)
                                              else 'failed', error=str(error))) + '\n', encoding='utf-8')
        raise


if __name__ == '__main__':
    sys.exit(main())
