#!/usr/bin/env python3
# Pins scripts/ctest_failures.py, the splitter scripts/verify-windows.sh hands
# the Windows box's LastTest.log to. The cases are the shapes that log really
# has: CRLF line ends, a time zone name in the ANSI codepage (GBK bytes, not
# UTF-8), a --repeat run that logs one test several times, a parameterized
# name with slashes, a log cut off mid-test, and a file that is no log at all.
# Pure bytes in, files out: no tools, it never skips.
import os, sys, tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'scripts'))
import ctest_failures  # noqa: E402

failures = []


def expect(cond, what):
    if not cond:
        failures.append(what)


# GBK for China Standard Time, exactly as the zh-CN box stamps every block
ZONE = b'\xd6\xd0\xb9\xfa\xb1\xea\xd7\xbc\xca\xb1\xbc\xe4'


def block(n, name, status, body=b'[ RUN      ] x\n', closed=True):
    lines = [f'{n}/9 Testing: {name}'.encode(), f'{n}/9 Test: {name}'.encode(),
             b'Command: "t.exe"', b'Output:', b'-' * 10, body.rstrip(b'\n'), b'<end of output>',
             b'Test time =   0.33 sec', b'-' * 10]
    if status == 'skip-regex':
        # ctest's own wording for a SKIP_REGULAR_EXPRESSION match: no
        # "Test <status>." line, a reason line instead
        lines += [b'Test Pass Reason:',
                  b'Skip regular expression found in output. Regex=[\\[  SKIPPED \\]]']
    elif status == 'pass-regex':
        # ctest's wording for a PASS_REGULAR_EXPRESSION match: no
        # "Test Passed." line either, only the reason
        lines += [b'Test Pass Reason:',
                  b'Required regular expression found. Regex=[qimgv\\.sched\\.nav: dwell scheduled]']
    elif status:
        lines.append(f'Test {status}.'.encode())
    if closed:
        lines.append(f'"{name}" end time: Nov 24 16:40 '.encode() + ZONE)
        lines.append(f'"{name}" time elapsed: 00:00:00'.encode())
        lines.append(b'-' * 10)
    return b'\r\n'.join(lines) + b'\r\n'


LOG = (b'Start testing: Nov 24 16:40 ' + ZONE + b'\r\n' + b'-' * 10 + b'\r\n'
       + block(1, 'Suite.passes', 'Passed')
       + block(2, 'Suite.fails', 'Failed', b'[probe] GetLastError 32\n')
       + block(3, 'Suite.fails', 'Failed')
       + block(4, 'Modes/Suite.param/name', 'Not Run')
       + block(6, 'Suite.skipped', 'skip-regex', b'[  SKIPPED ] Suite.skipped (1 ms)\n')
       + block(7, 'SELF_CHECK_BY_REGEX', 'pass-regex', b'qimgv.sched.nav: dwell scheduled\n')
       + block(5, 'Suite.cutOff', None, closed=False))

with tempfile.TemporaryDirectory() as tmp:
    src = os.path.join(tmp, 'LastTest.log')
    with open(src, 'wb') as f:
        f.write(LOG)
    out = os.path.join(tmp, 'out')
    os.makedirs(out)
    seen, written = ctest_failures.split(LOG, out)

    expect(seen == 7, f'blocks seen: got {seen}, want 7')
    got = {os.path.basename(p): s for s, p in written}
    want = {
        'Suite.fails.log': 'Failed',
        'Suite.fails.2.log': 'Failed',  # the repeat is its own file, not an overwrite
        'Modes_Suite.param_name.log': 'Not Run',
        'Suite.skipped.log': 'Skipped',  # a gtest skip, not a run cut off

        'Suite.cutOff.log': 'Unfinished',  # no status line: kept, not dropped
    }
    expect(got == want, f'files written: got {got}, want {want}')
    expect(not os.path.exists(os.path.join(out, 'Suite.passes.log')), 'a passing test was written')
    expect(not os.path.exists(os.path.join(out, 'SELF_CHECK_BY_REGEX.log')),
           'a test that passed by its required regex was written as not passed')

    first = os.path.join(out, 'Suite.fails.log')
    if os.path.exists(first):
        with open(first, 'rb') as f:
            text = f.read()
        expect(b'\r' not in text, 'CR survived the split')
        expect(b'GetLastError 32' in text, "the failing test's own output is not in its file")
        expect(ZONE in text, 'the codepage bytes were not carried through untouched')
        expect(text.startswith(b'2/9 Testing: Suite.fails\n'), 'the file does not open at its own block')
        expect(text.rstrip(b'\n').endswith(b'time elapsed: 00:00:00'), 'the file does not close at its own block')

    # the command line: 0 with blocks, 3 with none, 2 on bad usage
    expect(ctest_failures.main(['x', src, os.path.join(tmp, 'cli')]) == 0, 'a real log did not exit 0')
    expect(ctest_failures.main(['x', os.path.abspath(__file__), os.path.join(tmp, 'none')]) == 3,
           'a file with no test block did not exit 3')
    expect(ctest_failures.main(['x']) == 2, 'bad usage did not exit 2')

for f in failures:
    print('FAIL', f)
print(f'ctest_failures: {len(failures)} failure(s)')
sys.exit(1 if failures else 0)
