#!/usr/bin/env python3
# Pins the lint cache's contract: a warm run must produce the identical table
# cold, a header edit must fan out to every dependent TU, a .cpp edit must not
# touch its siblings, --no-cache must bypass, and a new file shadowing an
# include path must invalidate. The biggest failure mode this guards: a stale
# hit reporting zero while real debt grows — the counts-only-shrink gate would
# be fooled silently.
import json, os, re, shutil, subprocess, sys, tempfile

LINT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'scripts', 'lint.py')

for tool in ('c++', 'clazy-standalone', 'clang-tidy', 'cppcheck'):
    if not shutil.which(tool):
        print(f'{tool} not installed — lint cache test skipped')
        sys.exit(77)

failures = []

# the lint.py children print through a pipe, whose encoding is the locale's
# unless the child is told: pin it, and read it back as what it is
CHILD_ENV = dict(os.environ, PYTHONIOENCODING='utf-8')

def check(cond, msg):
    if not cond:
        failures.append(msg)

def write(path, text):
    with open(path, 'w', encoding='utf-8') as f:
        f.write(text)

def lint(build, *args):
    p = subprocess.run([sys.executable, LINT, build, *args], capture_output=True, text=True,
                       encoding='utf-8', errors='replace', env=CHILD_ENV)
    check(p.returncode == 0, f'lint {args} exited {p.returncode}:\n{p.stdout}{p.stderr}')
    names = ('initialization', 'gcc', 'clazy', 'clang-tidy', 'cppcheck')
    events = re.findall(r'^lint: (\S+) (start|end)\b', p.stderr, re.M)
    check(events == [(name, event) for name in names for event in ('start', 'end')],
          f'missing or unordered phase diagnostics:\n{p.stderr}')
    for name in names:
        check(re.search(rf'^lint: {name} end elapsed=\d+\.\d+s$', p.stderr, re.M) is not None,
              f'{name} must report elapsed time:\n{p.stderr}')
    for name in names[1:]:
        check(re.search(rf'^lint: {name} start tus=2 workers=[1-9]\d*$', p.stderr, re.M) is not None,
              f'{name} must name its TU and worker counts:\n{p.stderr}')
    return p.stdout

def hits(out, tool):
    m = re.search(rf'^cache: {tool} (\d+) hits, (\d+) misses$', out, re.M)
    check(m is not None, f'no cache status line for {tool} in:\n{out}')
    return (int(m.group(1)), int(m.group(2))) if m else (-1, -1)

def table(out):
    # everything except the first line (build dir + fingerprint) and the
    # cache status lines is the verdict table
    return [l for l in out.splitlines()[1:] if not l.startswith('cache:')]

with tempfile.TemporaryDirectory() as tmp:
    inc1, inc2 = os.path.join(tmp, 'inc1'), os.path.join(tmp, 'inc2')
    os.makedirs(inc1)
    os.makedirs(inc2)
    write(os.path.join(tmp, 'h.h'), '#pragma once\ninline int add(int a, int b) { return a + b; }\n')
    write(os.path.join(inc1, 'shadow.h'), '#pragma once\n#define SHADOW 1\n')
    write(os.path.join(tmp, 'a.cpp'), '#include "h.h"\n#include "shadow.h"\nint a() { return add(1, 2) + SHADOW; }\n')
    write(os.path.join(tmp, 'b.cpp'), '#include "h.h"\nint b() { return add(3, 4); }\n')
    db = [{'directory': tmp, 'file': os.path.join(tmp, f),
           'command': f'c++ -I{tmp}' + (f' -I{inc2} -I{inc1}' if f == 'a.cpp' else '')
                      + f' -c {os.path.join(tmp, f)} -o {os.path.join(tmp, f)}.o'}
          for f in ('a.cpp', 'b.cpp')]
    write(os.path.join(tmp, 'compile_commands.json'), json.dumps(db))

    cold = lint(tmp)
    check(hits(cold, 'gcc') == (0, 2), 'cold run must miss every TU (gcc)')
    check(hits(cold, 'clazy') == (0, 2), 'cold run must miss every TU (clazy)')
    check(hits(cold, 'clang-tidy') == (0, 2), 'cold run must miss every TU (clang-tidy)')

    warm = lint(tmp)
    check(hits(warm, 'gcc') == (2, 0), 'warm run must hit every TU (gcc)')
    check(hits(warm, 'clazy') == (2, 0), 'warm run must hit every TU (clazy)')
    check(hits(warm, 'clang-tidy') == (2, 0), 'warm run must hit every TU (clang-tidy)')
    check(table(warm) == table(cold), 'warm table differs from cold table')

    # header edit: both TUs include h.h, both must re-scan
    with open(os.path.join(tmp, 'h.h'), 'a', encoding='utf-8') as f:
        f.write('// touched\n')
    fanout = lint(tmp)
    check(hits(fanout, 'gcc') == (0, 2), 'header edit must fan out to all dependents (gcc)')
    check(hits(fanout, 'clazy') == (0, 2), 'header edit must fan out to all dependents (clazy)')
    check(hits(fanout, 'clang-tidy') == (0, 2), 'header edit must fan out to all dependents (clang-tidy)')
    check(table(fanout) == table(cold), 'comment-only header edit changed the table')

    # .cpp edit: only that TU re-scans
    with open(os.path.join(tmp, 'a.cpp'), 'a', encoding='utf-8') as f:
        f.write('// touched\n')
    local = lint(tmp)
    check(hits(local, 'gcc') == (1, 1), '.cpp edit must miss exactly one TU (gcc)')
    check(hits(local, 'clazy') == (1, 1), '.cpp edit must miss exactly one TU (clazy)')
    check(hits(local, 'clang-tidy') == (1, 1), '.cpp edit must miss exactly one TU (clang-tidy)')

    bypass = lint(tmp, '--no-cache')
    check('cache:' not in bypass, '--no-cache must not report cache status')
    check(table(bypass) == table(cold), '--no-cache table differs from cold table')
    check(hits(lint(tmp), 'gcc') == (2, 0), '--no-cache must not poison the cache')

    # new file on an earlier -I dir shadows the existing include: no tracked
    # file changed, but the directory listing did, so a.cpp must re-scan
    write(os.path.join(inc2, 'shadow.h'), '#pragma once\n#define SHADOW 2\n')
    shadow = lint(tmp)
    check(hits(shadow, 'gcc') == (1, 1), 'shadowing new header must invalidate the including TU (gcc)')
    check(hits(shadow, 'clazy') == (1, 1), 'shadowing new header must invalidate the including TU (clazy)')
    check(hits(shadow, 'clang-tidy') == (1, 1), 'shadowing new header must invalidate the including TU (clang-tidy)')

    # A real compiler error is not an empty, successful lint verdict. Pin the
    # status even when it is cached or bypasses the cache entirely.
    b_path = os.path.join(tmp, 'b.cpp')
    with open(b_path, encoding='utf-8') as f:
        valid_b = f.read()
    write(b_path, valid_b + 'int broken() { return lint_missing_identifier; }\n')
    for mode, args in (('cold', ()), ('warm', ()), ('bypass', ('--no-cache',))):
        bad = subprocess.run([sys.executable, LINT, tmp, '--gate', *args],
                             capture_output=True, text=True, encoding='utf-8', errors='replace', env=CHILD_ENV)
        check(bad.returncode != 0, f'a real compiler error must fail ({mode})')
        for tool in ('gcc', 'clazy', 'clang-tidy'):
            check(re.search(rf'UNFINISHED {tool}: .*b\.cpp exited 1,', bad.stdout) is not None,
                  f'{tool} must reject a real compiler error ({mode}):\n{bad.stdout}{bad.stderr}')
            if mode == 'warm':
                check(re.search(rf'^lint: {tool}: .*b\.cpp exited 1 \(cached\)', bad.stderr, re.M) is not None,
                      f'{tool} must retain a cached compiler error:\n{bad.stderr}')
    write(b_path, valid_b)

    # ---------------------------------------------------------------------
    # An UNFINISHED tool must fail the gate by name, not read as "no findings".
    #
    # This is the invariant the crash check exists for, pinned without the real
    # clazy bug and without any of the tools' wording: a stand-in binary exits
    # 134 (SIGABRT, the shell's 128+6) for exactly one TU. The exit status is
    # the signal; text matching was tried first and shipped two dead markers
    # (`stack dump:` is really `Stack dump:`), which is why this test asserts on
    # the status alone.
    #
    # The other half is that the run must be CACHED with its status: a crash
    # that only shows on a cold run turns into a silent zero the moment the
    # output is reused, and the gate would go green on the second invocation.
    # A stand-in compiled with the same c++ the db commands name. A #!/bin/sh
    # script cannot be exec'd by CreateProcess on Windows (WinError 193), and
    # the stand-in must be a real executable on both platforms for the exit
    # status - the whole signal this section pins - to exist at all.
    fake_src = (
        '#include <stdio.h>\n'
        '#include <stdlib.h>\n'
        '#include <string.h>\n'
        'int main(int argc, char **argv) {\n'
        '    int version = 0, hit = 0;\n'
        '    const char *dep = NULL, *tu = NULL, *value = getenv("LINT_PROBE_STATUS");\n'
        '    int status = value ? atoi(value) : 134;\n'
        '    for (int i = 1; i < argc; i++) {\n'
        '        if (strstr(argv[i], "--version")) version = 1;\n'
        '        if (strstr(argv[i], "b.cpp")) hit = 1;\n'
        '        size_t n = strlen(argv[i]);\n'
        '        if (n >= 4 && !strcmp(argv[i] + n - 4, ".cpp")) tu = argv[i];\n'
        '        if (!strcmp(argv[i], "-MF") && i + 1 < argc) dep = argv[i + 1];\n'
        '    }\n'
        '    if (version) { printf("clazy version 1.17\\n"); return 0; }\n'
        '    if (strstr(argv[0], "cppcheck")) {\n'
        '        printf("Checking %s ...\\nChecking %s ...\\n", getenv("LINT_PROBE_A"), getenv("LINT_PROBE_B"));\n'
        '        return status;\n'
        '    }\n'
        '    if (dep && tu && getenv("LINT_PROBE_DEPFILE")) {\n'
        '        FILE *f = fopen(dep, "w");\n'
        '        if (!f) return 3;\n'
        '        fprintf(f, "probe.o: %s\\n", tu); fclose(f);\n'
        '    }\n'
        '    if (hit) { fprintf(stderr, "Assertion `x == 1` failed.\\n"); return status; }\n'
        '    return 0;\n'
        '}\n'
    )
    fake = os.path.join(tmp, 'clazy-standalone')
    if os.name == 'nt':
        fake += '.exe'
    r = subprocess.run(['c++', '-x', 'c', '-', '-o', fake], input=fake_src,
                       capture_output=True, text=True, encoding='utf-8', errors='replace')
    check(r.returncode == 0, f'the stand-in clazy did not compile: {r.stderr}')
    env = dict(CHILD_ENV)
    env['PATH'] = tmp + os.pathsep + env.get('PATH', '')

    def lint_env(build, *args):
        return subprocess.run([sys.executable, LINT, build, *args],
                              capture_output=True, text=True, encoding='utf-8', errors='replace', env=env)

    # --no-cache so the stand-in is actually invoked, and the same tree the
    # cache tests above used (a.cpp, b.cpp, h.h)
    crash_cold = lint_env(tmp, '--gate', '--no-cache')
    check(crash_cold.returncode != 0, 'an aborted TU must fail the run')
    check('UNFINISHED clazy' in crash_cold.stdout,
          f'the crash must be reported by tool name, got:\n{crash_cold.stdout}')
    check('b.cpp' in crash_cold.stdout,
          f'the crash must name the TU, got:\n{crash_cold.stdout}')
    check(re.search(r'^lint: clazy: .*b\.cpp exited 134 — ', crash_cold.stderr, re.M) is not None,
          f'the crash must immediately report its real status on stderr:\n{crash_cold.stderr}')

    # and the status must survive the cache: run warm, still reported
    lint_env(tmp, '--gate')
    crash_warm = lint_env(tmp, '--gate')
    check(crash_warm.returncode != 0, 'a cached aborted TU must fail the run')
    check('UNFINISHED clazy' in crash_warm.stdout,
          f'a cached crash must not become a silent zero, got:\n{crash_warm.stdout}')
    check(re.search(r'^lint: clazy: .*b\.cpp exited 134 \(cached\) — ', crash_warm.stderr, re.M) is not None,
          f'a cached crash must retain the diagnostic status:\n{crash_warm.stderr}')

    # The same native stand-in is a compiler that aborts before writing a
    # depfile. Both that early return and --no-cache used to lose gcc's status.
    # A unique name avoids Windows searching Python's directory for real c++
    # before PATH; the compile db and version probe both select this stand-in.
    fake_gcc = os.path.join(tmp, 'lint-gcc-probe' + ('.exe' if os.name == 'nt' else ''))
    shutil.copyfile(fake, fake_gcc)
    shutil.copymode(fake, fake_gcc)
    for entry in db:
        entry['command'] = entry['command'].replace('c++ ', 'lint-gcc-probe ', 1)
    write(os.path.join(tmp, 'compile_commands.json'), json.dumps(db))
    for args in (('--no-cache',), ()):
        gcc_crash = lint_env(tmp, '--gate', *args)
        check(gcc_crash.returncode != 0, f'an aborted gcc TU must fail the run {args}')
        check(re.search(r'UNFINISHED gcc: .*b\.cpp exited 134', gcc_crash.stdout) is not None,
              f'gcc must retain its real status without a depfile {args}:\n{gcc_crash.stdout}')
        check(re.search(r'^lint: gcc: .*b\.cpp exited 134 — ', gcc_crash.stderr, re.M) is not None,
              f'gcc must report the TU and status on stderr {args}:\n{gcc_crash.stderr}')

    # Exit 1/2 are failed verdicts too, not only crashes. Write a depfile so
    # gcc's failed status really is replayed by the warm-cache invocation.
    fake_tidy = os.path.join(tmp, 'clang-tidy' + ('.exe' if os.name == 'nt' else ''))
    shutil.copyfile(fake, fake_tidy)
    shutil.copymode(fake, fake_tidy)
    env['LINT_PROBE_DEPFILE'] = '1'
    for status in (1, 2):
        env['LINT_PROBE_STATUS'] = str(status)
        for name in ('a.cpp', 'b.cpp'):
            path = os.path.join(tmp, name)
            with open(path, encoding='utf-8') as f:
                source = f.read()
            write(path, source + f'// status {status}\n')
        for mode, args in (('cold', ()), ('warm', ()), ('bypass', ('--no-cache',))):
            bad = lint_env(tmp, '--gate', *args)
            check(bad.returncode != 0, f'exit {status} must fail ({mode})')
            for tool in ('gcc', 'clazy', 'clang-tidy'):
                check(re.search(rf'UNFINISHED {tool}: .*b\.cpp exited {status},', bad.stdout) is not None,
                      f'{tool} must reject exit {status} ({mode}):\n{bad.stdout}{bad.stderr}')
                if mode == 'warm':
                    check(re.search(rf'^lint: {tool}: .*b\.cpp exited {status} \(cached\)', bad.stderr, re.M) is not None,
                          f'{tool} must preserve cached exit {status}:\n{bad.stderr}')

    # cppcheck has no TU cache. Give it complete Checking lines, so this pins
    # its exit-status gate rather than accidentally failing the coverage gate.
    fake_cppcheck = os.path.join(tmp, 'cppcheck' + ('.exe' if os.name == 'nt' else ''))
    shutil.copyfile(fake, fake_cppcheck)
    shutil.copymode(fake, fake_cppcheck)
    env['LINT_PROBE_A'] = os.path.join(tmp, 'a.cpp')
    env['LINT_PROBE_B'] = b_path
    for status in (1, 2):
        env['LINT_PROBE_STATUS'] = str(status)
        for args in ((), (), ('--no-cache',)):
            bad = lint_env(tmp, '--gate', *args)
            check(bad.returncode != 0, f'cppcheck exit {status} must fail {args}')
            check(f'cppcheck exited {status} — its findings are untrustworthy' in bad.stderr,
                  f'cppcheck must reject exit {status} before interpreting findings:\n{bad.stdout}{bad.stderr}')

    # Ordinary warnings still return 0 and can be accepted by a matching
    # baseline. Keep the copied script and baseline wholly inside this fixture.
    baseline_scripts = os.path.join(tmp, 'baseline-fixture', 'scripts')
    os.makedirs(baseline_scripts)
    for name in ('lint.py', 'lint_jobs.py'):
        shutil.copyfile(os.path.join(os.path.dirname(LINT), name), os.path.join(baseline_scripts, name))
    baseline_lint = os.path.join(baseline_scripts, 'lint.py')
    for entry in db:
        entry['command'] = entry['command'].replace('lint-gcc-probe ', 'c++ ', 1)
    write(os.path.join(tmp, 'compile_commands.json'), json.dumps(db))
    write(b_path, valid_b + 'int old_cast(double value) { return (int)value; }\n')
    report = subprocess.run([sys.executable, baseline_lint, tmp, '--no-cache'],
                            capture_output=True, text=True, encoding='utf-8', errors='replace', env=CHILD_ENV)
    check(report.returncode == 0 and 'UNFINISHED' not in report.stdout,
          f'ordinary warnings must yield valid verdicts:\n{report.stdout}{report.stderr}')
    records = []
    tool = None
    headers = {'gcc, report-only families': 'gcc', 'clazy': 'clazy',
               'clang-tidy': 'clang-tidy', 'cppcheck': 'cppcheck'}
    for line in report.stdout.splitlines():
        if line.endswith(':'):
            tool = headers.get(line[:-1])
        elif tool and (match := re.fullmatch(r'\s+(\d+)\s+(\S+)', line)):
            records.append(f'{tool} {match[2]} {match[1]}')
    check(any(line.startswith('gcc old-style-cast ') for line in records),
          f'the fixture must produce a real baseline warning:\n{report.stdout}')
    instrument = re.search(r' instrument (\S+)', report.stdout)
    check(instrument is not None, f'the warning report needs an instrument:\n{report.stdout}')
    if instrument:
        write(os.path.join(baseline_scripts, 'lint-baseline.txt'),
              f'instrument {instrument[1]}\n' + '\n'.join(records) + '\n')
        for args in ((), (), ('--no-cache',)):
            accepted = subprocess.run([sys.executable, baseline_lint, tmp, '--gate', *args],
                                      capture_output=True, text=True, encoding='utf-8', errors='replace', env=CHILD_ENV)
            check(accepted.returncode == 0 and 'lint baseline holds' in accepted.stdout,
                  f'a matching ordinary-warning baseline must pass {args}:\n{accepted.stdout}{accepted.stderr}')

if failures:
    print('\n'.join(f'FAIL: {f}' for f in failures))
    sys.exit(1)
print('lint cache contract holds')