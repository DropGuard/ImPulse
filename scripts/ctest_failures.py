#!/usr/bin/env python3
# Splits a ctest LastTest.log into one file per test that did not pass.
#
#   scripts/ctest_failures.py <LastTest.log> <out-dir>
#
# Prints one line per file written: "<status>\t<path>". Exit 0 when the log
# held at least one test block, 3 when it held none (the wrong file, or a run
# that never reached ctest), 2 on a usage or I/O error.
#
# Why it exists: the Windows check wrote its full log to one remote file that
# the next run overwrote, and the local side printed a grep summary and three
# lines of tail. The rename regression's first evidence was a line saying
# "Other error." and nothing else that survived; reading a failing test's whole
# output meant another ssh round trip, before the next run erased it.
# scripts/verify-windows.sh brings the log home and hands it to this.
#
# The log is read as bytes and written as bytes. On the zh-CN Windows box
# ctest writes CRLF and stamps every block with a time zone name in the ANSI
# codepage ("\xd6\xd0\xb9\xfa..." is GBK for China Standard Time), which no
# single text encoding reads cleanly. Only the line endings are normalized;
# the test name, which is ASCII in this tree, is the one thing decoded.
#
# A block opens at "N/M Testing: <name>" and closes at '"<name>" time
# elapsed:'. Its status is the "Test <status>." line inside it. Anything that
# is not "Passed" is kept, a block with no status line included ("Unfinished":
# a run cut off mid-test, or a log truncated in transit), because an
# unrecognized outcome is exactly the one that must not be dropped silently.
#
# A test skipped through SKIP_REGULAR_EXPRESSION (gtest's "[  SKIPPED ]")
# carries no "Test <status>." line at all: ctest writes "Test Pass Reason:"
# and, on the next line, "Skip regular expression found in output.". It was
# reported as Unfinished, four false entries on every Windows run. It is
# "Skipped" now, and still written: the file holds the skip's reason.
#
# A test that passes through PASS_REGULAR_EXPRESSION has the same shape with a
# different reason: "Test Pass Reason:" then "Required regular expression
# found. Regex=[...]", and no "Test Passed." line. It was reported as
# Unfinished (SCHED_LOG_REACHES_OUTPUT, d175436e's Windows run, which in fact
# passed). It is "Passed" now, so it is not written at all.
import os, re, sys

START = re.compile(rb'^\d+/\d+ Testing: (.+)$')
STATUS = re.compile(rb'^Test (?!time\b)([A-Za-z][A-Za-z ]*)\.$')
SKIP_REASON = re.compile(rb'^Skip (regular expression found in output|return code)')
PASS_REASON = re.compile(rb'^Required regular expression found\.')


def blocks(data):
    """Yield (name, status, lines) for every test block, lines without EOLs."""
    name = None
    status = None
    lines = []
    for raw in data.split(b'\n'):
        line = raw[:-1] if raw.endswith(b'\r') else raw
        opened = START.match(line)
        if opened:
            if name is not None:
                yield name, status or 'Unfinished', lines
            name = opened.group(1).decode('utf-8', 'replace')
            status = None
            lines = [line]
            continue
        if name is None:
            continue
        lines.append(line)
        found = STATUS.match(line)
        if found:
            status = found.group(1).decode('ascii')
        elif status is None and SKIP_REASON.match(line):
            status = 'Skipped'
        elif status is None and PASS_REASON.match(line):
            status = 'Passed'
        if line.startswith(b'"' + name.encode('utf-8') + b'" time elapsed:'):
            yield name, status or 'Unfinished', lines
            name = None
    if name is not None:
        yield name, status or 'Unfinished', lines


def safe_name(name):
    # SortingModes/TestFolderBoundarySorting.x/name has slashes; a file name
    # cannot, on either platform
    return re.sub(r'[^A-Za-z0-9._-]', '_', name)


def split(data, out_dir):
    """Write the non-passing blocks; return (blocks seen, [(status, path)])."""
    seen = 0
    written = []
    used = {}
    for name, status, lines in blocks(data):
        seen += 1
        if status == 'Passed':
            continue
        stem = safe_name(name)
        used[stem] = used.get(stem, 0) + 1
        # a --repeat run logs one test several times: each attempt is its own file
        suffix = '' if used[stem] == 1 else f'.{used[stem]}'
        path = os.path.join(out_dir, f'{stem}{suffix}.log')
        with open(path, 'wb') as f:
            f.write(b'\n'.join(lines) + b'\n')
        written.append((status, path))
    return seen, written


def main(argv):
    if len(argv) != 3:
        print('usage: ctest_failures.py <LastTest.log> <out-dir>', file=sys.stderr)
        return 2
    try:
        with open(argv[1], 'rb') as f:
            data = f.read()
        os.makedirs(argv[2], exist_ok=True)
        seen, written = split(data, argv[2])
    except OSError as e:
        print(f'ctest_failures: {e}', file=sys.stderr)
        return 2
    if seen == 0:
        print(f'ctest_failures: no test block in {argv[1]}', file=sys.stderr)
        return 3
    for status, path in written:
        print(f'{status}\t{path}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
