#!/usr/bin/env python3
"""Resolve Clazy's current level0/1 checks for its clang-tidy module."""
import argparse
import re
import subprocess


def _output(command):
    result = subprocess.run(command, capture_output=True, text=True,
                            encoding='utf-8', errors='replace', timeout=30)
    if result.returncode:
        raise RuntimeError(f'{command[0]} exited {result.returncode}: '
                           f'{(result.stderr or result.stdout).strip()}')
    return result.stdout


def clazy_checks(clazy, tidy, plugin):
    """Return explicit plugin checks, refusing a partial or incompatible module."""
    enabled = _output([clazy, '--checks=level0,level1', '--list-checks'])
    names = re.findall(r'^    ([a-z0-9-]+)[ \t]*$', enabled, re.M)
    if 'Enabled checks:' not in enabled or not names or len(set(names)) != len(names):
        raise RuntimeError('cannot determine Clazy level0/1 checks')
    checks = tuple('clazy-' + name for name in names)
    available = _output([tidy, '--load=' + str(plugin), '--config={}',
                         '--checks=-*,clazy-*', '--list-checks'])
    registered = set(re.findall(r'^    (clazy-[a-z0-9-]+)[ \t]*$', available, re.M))
    missing = sorted(set(checks) - registered)
    if missing:
        raise RuntimeError('Clazy clang-tidy module is missing: ' + ', '.join(missing))
    return checks


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--clazy', required=True)
    parser.add_argument('--tidy', required=True)
    parser.add_argument('--plugin', required=True)
    args = parser.parse_args()
    try:
        print(','.join(clazy_checks(args.clazy, args.tidy, args.plugin)))
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        parser.exit(1, str(error) + '\n')


if __name__ == '__main__':
    main()
