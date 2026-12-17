#!/usr/bin/env python3
# Every invocation must measure current inputs and reject incomplete verdicts.
import ctypes, json, os, re, shlex, shutil, subprocess, sys, tempfile
import xml.etree.ElementTree as ET

LINT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'scripts', 'lint.py')
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(LINT)))
for tool in ('c++', 'clazy-standalone', 'clang-tidy', 'cppcheck'):
    if not shutil.which(tool):
        print(f'{tool} not installed — lint driver test skipped')
        sys.exit(77)

# Record the interpreter actually selected by CTest, rather than assuming the
# shell's `python` is the same interpreter. ASCII JSON survives inherited pipes.
evidence = {'python': sys.executable, 'python_version': sys.version,
            'platform': sys.platform, 'unicode_clang_mode': 'standalone',
            'tools': {tool: shutil.which(tool)
                      for tool in ('c++', 'clazy-standalone', 'clang-tidy', 'cppcheck')}}
evidence['tool_versions'] = {}
for tool, executable in evidence['tools'].items():
    version = subprocess.run([executable, '--version'], capture_output=True,
                             text=True, encoding='utf-8', errors='replace')
    evidence['tool_versions'][tool] = {'exit': version.returncode,
                                      'output': (version.stdout + version.stderr).strip()}
if os.name == 'nt':
    evidence['active_code_page'] = ctypes.windll.kernel32.GetACP()
    evidence['oem_code_page'] = ctypes.windll.kernel32.GetOEMCP()
print('lint driver environment: ' + json.dumps(evidence, ensure_ascii=True), flush=True)

failures = []
CHILD_ENV = dict(os.environ, PYTHONIOENCODING='utf-8', LINT_JOBS='1')

def check(cond, msg):
    if not cond:
        failures.append(msg)

def write(path, text):
    with open(path, 'w', encoding='utf-8') as f:
        f.write(text)

def run(build, *args, script=LINT, env=CHILD_ENV, tus=2, files=2, profile='full', combined=False):
    p = subprocess.run([sys.executable, script, build, '--no-cache', '--profile', profile, *args],
                       capture_output=True, text=True, encoding='utf-8', errors='replace', env=env)
    names = ('initialization', 'clang-combined', 'cppcheck') if combined else (
        'initialization', 'clazy', 'clang-tidy', 'cppcheck')
    events = re.findall(r'^lint: (\S+) (start|end)\b', p.stderr, re.M)
    check(events == [(name, event) for name in names for event in ('start', 'end')],
          f'missing or unordered phase diagnostics:\n{p.stdout}{p.stderr}')
    for name in names:
        check(re.search(rf'^lint: {name} end elapsed=\d+\.\d+s$', p.stderr, re.M) is not None,
              f'{name} must report elapsed time:\n{p.stderr}')
    invocations = {'clazy': files, 'clang-tidy': files, 'clang-combined': files, 'cppcheck': 1}
    for name in names[1:]:
        check(re.search(rf'^lint: {name} start tus={tus} workers=1 invocations={invocations[name]}$',
                        p.stderr, re.M) is not None,
              f'{name} must report command coverage and honor LINT_JOBS=1:\n{p.stderr}')
    check(re.search(rf'\bprofile[ =]+{profile}\b', p.stdout) is not None,
          f'the report must name the analyzed profile {profile}:\n{p.stdout}')
    if p.returncode == 0:
        report_name = 'full-report.json' if '--gate' in args and profile == 'full' else 'feedback-report.json'
        with open(os.path.join(build, 'analysis', report_name), encoding='utf-8') as stream:
            machine_report = json.load(stream)
        check(machine_report['status'] == 'passed' and machine_report['configurations'] == tus,
              'machine report must retain all actual compile configurations')
        check(all(row['expected_configurations'] == tus for row in machine_report['coverage']),
              'each analyzer must report complete multi-configuration coverage')
    return p

def logged_commands(path):
    with open(path, encoding='utf-8') as source:
        return [line.rstrip('\n').split('\t') for line in source]

def identity(report):
    match = re.search(r' instrument (\S+)', report)
    check(match is not None, f'the report needs an instrument:\n{report}')
    return match[1] if match else None

def counts(report):
    result, family = {}, None
    for line in report.splitlines():
        if line.endswith(':'):
            family = line[:-1] if line[:-1] in ('clazy', 'clang-tidy', 'cppcheck') else None
        elif family and (match := re.fullmatch(r'\s+(\d+)\s+(\S+)', line)):
            result[(family, match[2])] = int(match[1])
    return result

def clean(build, *args, **kwargs):
    p = run(build, *args, **kwargs)
    check(p.returncode == 0 and 'exited ' not in p.stderr,
          f'complete analysis failed:\n{p.stdout}{p.stderr}')
    return p.stdout

def unfinished(p, tools, status, files=('b.cpp',)):
    check(p.returncode != 0, f'an incomplete verdict must fail:\n{p.stdout}{p.stderr}')
    for tool in tools:
        for name in files:
            check(re.search(rf'UNFINISHED {tool}: .*{re.escape(name)} exited {status},', p.stdout) is not None,
                  f'{tool} must reject {name} exit {status}:\n{p.stdout}{p.stderr}')
            check(re.search(rf'^lint: {tool}: .*{re.escape(name)} exited {status} — ', p.stderr, re.M) is not None,
                  f'{tool} must immediately report its failed TU:\n{p.stderr}')

with tempfile.TemporaryDirectory(prefix='lint-driver-') as tmp:
    leaf = os.path.join(tmp, 'leaf.h')
    valid_leaf = '#pragma once\ninline int add(int a, int b) { return a + b; }\n'
    write(leaf, valid_leaf)
    write(os.path.join(tmp, 'h.h'), '#include "leaf.h"\n')
    write(os.path.join(tmp, 'a.cpp'), '#include "h.h"\nint a() { return add(1, 2); }\n')
    b_path = os.path.join(tmp, 'b.cpp')
    valid_b = '#include "h.h"\nint b() { return add(3, 4); }\n'
    write(b_path, valid_b)
    db = [{'directory': tmp, 'file': os.path.join(tmp, name),
           'arguments': ['c++', '-I' + tmp, '-c',
                         os.path.join(tmp, name), '-o', os.path.join(tmp, name + ' output.o')]}
          for name in ('a.cpp', 'b.cpp')]
    database = os.path.join(tmp, 'compile_commands.json')
    write(database, json.dumps(db))
    first = clean(tmp)
    write(leaf, '#error transitive_header_changed\n')
    unfinished(run(tmp, '--gate'), ('clazy', 'clang-tidy'), 1, ('a.cpp', 'b.cpp'))
    write(leaf, valid_leaf)
    check(clean(tmp).splitlines()[1:] == first.splitlines()[1:], 'restoring a header did not recover')

    # Both ClangTool drivers must still analyze every command for a source,
    # including an error enabled only in a later configuration of the same TU.
    a_path = db[0]['file']
    valid_a = '#include "h.h"\nint a() { return add(1, 2); }\n'
    alternate = dict(db[0], arguments=db[0]['arguments'] + ['-DLINT_DRIVER_VARIANT=2'])
    write(database, json.dumps([db[0], alternate, db[1]]))
    write(a_path, valid_a + '#if LINT_DRIVER_VARIANT == 2\n#error alternate_command_must_be_analyzed\n#endif\n')
    unfinished(run(tmp, '--gate', tus=3), ('clazy', 'clang-tidy'), 1, ('a.cpp',))
    write(a_path, valid_a)
    write(database, json.dumps(db))

    # Local feedback must exclude an unrelated broken source, preserve every
    # selected configuration, and never claim a complete baseline verdict.
    write(b_path, '#error unrelated_source_must_not_be_analyzed\n')
    local = run(tmp, '--files', a_path, tus=1, files=1)
    check(local.returncode == 0 and 'LOCAL FEEDBACK ONLY' in local.stdout
          and 'lint baseline holds' not in local.stdout,
          f'local feedback must be scoped and visibly incomplete:\n{local.stdout}{local.stderr}')
    for tool in ('clazy', 'clang-tidy'):
        check(f'lint: {tool} progress=1/1 ' in local.stderr,
              f'{tool} must stream completed work')
    write(database, json.dumps([db[0], alternate, db[1]]))
    write(a_path, valid_a + '#if LINT_DRIVER_VARIANT == 2\n#error selected_alternate_configuration\n#endif\n')
    unfinished(run(tmp, '--files', a_path, tus=2, files=1),
               ('clazy', 'clang-tidy'), 1, ('a.cpp',))
    for profile in ('review', 'full'):
        for options in (('--gate', '--files', a_path), ('--gate', '--changed'),
                        ('--files', a_path, '--changed'), ('--files', leaf), ('--unknown-option',),
                        ('--profile', 'unknown')):
            rejected = subprocess.run([sys.executable, LINT, tmp, '--profile', profile, *options],
                                      capture_output=True, text=True, encoding='utf-8', env=CHILD_ENV)
            check(rejected.returncode == 2 and 'lint: clazy start' not in rejected.stderr,
                  f'invalid scope/options must fail before analysis: {profile} {options}\n{rejected.stderr}')
    usage = subprocess.run([sys.executable, LINT, '--help'],
                           capture_output=True, text=True, encoding='utf-8', env=CHILD_ENV)
    check(usage.returncode == 0 and '--files' in usage.stdout and '--changed' in usage.stdout
          and '--profile' in usage.stdout and 'lint:' not in usage.stderr,
          'help must not start analyzers')

    # --changed selects working-tree and untracked sources in the compilation
    # database; headers-only or uncompiled sources must ask for full lint.
    changed_root = os.path.join(tmp, 'changed-fixture')
    changed_scripts = os.path.join(changed_root, 'scripts')
    os.makedirs(changed_scripts)
    for name in ('lint.py', 'lint_jobs.py', 'clang_bundle.py', 'check_resources.py'):
        shutil.copyfile(os.path.join(os.path.dirname(LINT), name), os.path.join(changed_scripts, name))
    shutil.copyfile(os.path.join(ROOT, '.clang-tidy'), os.path.join(changed_root, '.clang-tidy'))
    changed_lint = os.path.join(changed_scripts, 'lint.py')
    changed_build = os.path.join(tmp, 'changed-build')
    os.makedirs(changed_build)
    changed_db = os.path.join(changed_build, 'compile_commands.json')
    changed_sources = [os.path.join(changed_root, name) for name in ('a.cpp', 'b.cpp')]
    changed_a = 'int a() { return 1; }\n'
    changed_b = 'int b() { return 2; }\n'
    write(changed_sources[0], changed_a)
    write(changed_sources[1], changed_b)
    def write_changed_db(paths):
        write(changed_db, json.dumps([
            {'directory': changed_root, 'file': path,
             'arguments': ['c++', '-I' + changed_root, '-c', path, '-o', path + '.o']}
            for path in paths]))
    write_changed_db(changed_sources)
    def git(*args):
        result = subprocess.run(['git', '-C', changed_root, *args], capture_output=True, text=True,
                                encoding='utf-8', errors='replace')
        check(result.returncode == 0, f'changed fixture git {" ".join(args)} failed:\n{result.stderr}')
        return result.stdout
    git('init')
    git('add', '-A')
    git('-c', 'user.name=Impulse Test', '-c', 'user.email=test@example.invalid', 'commit', '-m', 'base')
    git('update-ref', 'refs/remotes/origin/rustcore', 'HEAD')
    write(changed_sources[0], changed_a + 'int changed_value() { return 7; }\n')
    changed = run(changed_build, '--changed', script=changed_lint, tus=1, files=1)
    with open(os.path.join(changed_build, 'analysis', 'feedback-report.json'), encoding='utf-8') as stream:
        changed_report = json.load(stream)
    check(changed.returncode == 0 and changed_report['scope'] == 'selected-sources'
          and changed_report['full_analysis_gate'] is False and 'LOCAL FEEDBACK ONLY' in changed.stdout,
          f'--changed must analyze only the changed TU as local feedback:\n{changed.stdout}{changed.stderr}')
    untracked_path = os.path.join(changed_root, 'c.cpp')
    write(untracked_path, 'int c() { return 9; }\n')
    write_changed_db(changed_sources + [untracked_path])
    changed = run(changed_build, '--changed', script=changed_lint, tus=2, files=2)
    check(changed.returncode == 0, f'--changed must include untracked database sources:\n{changed.stderr}')
    write(changed_sources[0], changed_a)
    os.unlink(untracked_path)
    write_changed_db(changed_sources)
    header_path = os.path.join(changed_root, 'only.h')
    write(header_path, '#pragma once\n')
    header_only = subprocess.run([sys.executable, changed_lint, changed_build, '--profile', 'full', '--changed'],
                                 capture_output=True, text=True, encoding='utf-8', env=CHILD_ENV)
    check(header_only.returncode == 2 and 'only headers changed' in header_only.stderr
          and 'full lint gate' in header_only.stderr and 'lint: clazy start' not in header_only.stderr,
          f'header-only changes must not claim a pass:\n{header_only.stdout}{header_only.stderr}')
    os.unlink(header_path)
    missing_path = os.path.join(changed_root, 'missing.cpp')
    write(missing_path, 'int missing() { return 0; }\n')
    missing = subprocess.run([sys.executable, changed_lint, changed_build, '--profile', 'full', '--changed'],
                             capture_output=True, text=True, encoding='utf-8', env=CHILD_ENV)
    check(missing.returncode == 2 and 'not in the compilation database' in missing.stderr
          and 'lint: clazy start' not in missing.stderr,
          f'uncompiled sources must not be silently ignored:\n{missing.stdout}{missing.stderr}')
    os.unlink(missing_path)
    write(os.path.join(changed_root, 'README.md'), '# note\n')
    no_sources = subprocess.run([sys.executable, changed_lint, changed_build, '--profile', 'full', '--changed'],
                                capture_output=True, text=True, encoding='utf-8', env=CHILD_ENV)
    check(no_sources.returncode == 0 and 'no changed compilation-database sources to lint' in no_sources.stdout
          and 'lint: clazy start' not in no_sources.stderr,
          f'non-source changes should report a clean no-op:\n{no_sources.stdout}{no_sources.stderr}')
    os.unlink(os.path.join(changed_root, 'README.md'))
    write(a_path, valid_a)
    write(b_path, valid_b)
    write(database, json.dumps(db))

    # Redirected reports and progress must keep real Unicode paths even when
    # the caller forces Python's inherited pipe encoding to ASCII.
    unicode_build = os.path.join(tmp, 'unicode 路径')
    os.makedirs(unicode_build)
    unicode_path = os.path.join(unicode_build, '源 file.cpp')
    write(unicode_path, 'class NamingFixture { int value = 1; public: int get() const { return value; } };\n')
    write(os.path.join(unicode_build, 'compile_commands.json'), json.dumps([
        {'directory': unicode_build, 'file': unicode_path,
         'arguments': ['c++', '-c', unicode_path, '-o', unicode_path + '.o']}]))
    unicode_runs = {
        encoding: run(unicode_build, '--files', unicode_path, '--show-sites',
                      env=dict(CHILD_ENV, PYTHONIOENCODING=encoding), tus=1, files=1, profile='review')
        for encoding in ('utf-8', 'ascii')}
    control, encoded = unicode_runs['utf-8'], unicode_runs['ascii']
    check(counts(control.stdout).get(('clang-tidy', 'readability-identifier-naming'), 0) > 0,
          f'the UTF-8 control must retain a real, nonempty tidy finding:\n{control.stdout}{control.stderr}')
    check(encoded.stdout == control.stdout,
          f'inherited pipe encoding must not change findings or incomplete verdicts:\n'
          f'UTF-8:\n{control.stdout}\nASCII:\n{encoded.stdout}')

    for encoding, report in unicode_runs.items():
        check(f'build dir {unicode_build},' in report.stdout and f'{unicode_path}:1' in report.stdout,
              f'{encoding}: redirected reports must retain UTF-8 build and finding paths:\n{report.stdout}')
        for tool in ('clazy', 'clang-tidy'):
            check(any(line.startswith(f'lint: {tool} progress=1/1 ')
                      and line.endswith(os.path.join('unicode 路径', '源 file.cpp'))
                      for line in report.stderr.splitlines()),
                  f'{encoding}: {tool} progress must retain the UTF-8 source path:\n{report.stderr}')
        check(report.returncode == 0 and 'UNFINISHED' not in report.stdout and 'exited ' not in report.stderr,
              f'analysis under inherited {encoding} encoding must complete:\n{report.stdout}{report.stderr}')

    # Native executable stand-ins work with CreateProcess on Windows as well
    # as POSIX. Record analysis and version probes separately: compilers still
    # identify the database toolchain, but normal builds own their warning gate.
    fake_src = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv) {
    int hit = 0, list = 0;
    const char *project = NULL;
    const char *value = getenv("LINT_PROBE_STATUS");
    const char *mode = getenv("LINT_PROBE_XML");
    const char *bundle = getenv("LINT_PROBE_BUNDLE");
    int status = value ? atoi(value) : 0;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--version")) {
            FILE *versions = fopen(getenv("LINT_PROBE_VERSIONS"), "a");
            if (!versions) return 3;
            fprintf(versions, "%s\n", argv[0]); fclose(versions);
            puts("lint fixture version 1"); return 0;
        }
        if (strstr(argv[i], "b.cpp")) hit = 1;
        if (!strcmp(argv[i], "--list-checks")) list = 1;
        if (!strncmp(argv[i], "--project=", 10)) project = argv[i] + 10;
    }
    if (list) {
        FILE *probe = fopen(getenv("LINT_PROBE_BUNDLE_LOG"), "a");
        if (!probe) return 3;
        fputs(argv[0], probe);
        for (int i = 1; i < argc; ++i) fprintf(probe, "\t%s", argv[i]);
        fputc('\n', probe); fclose(probe);
        if (strstr(argv[0], "clazy-standalone")) {
            if (!bundle || strcmp(bundle, "no-header")) puts("Enabled checks:");
            if (bundle && !strcmp(bundle, "empty")) return 0;
            puts("    qstring-arg\n    qgetenv\n    non-pod-global-static");
            if (bundle && !strcmp(bundle, "duplicate")) puts("    qstring-arg");
            if (bundle && !strcmp(bundle, "expanded")) puts("    qstring-ref");
            return 0;
        }
        if (bundle && (!strcmp(bundle, "load") || !strcmp(bundle, "abi"))) {
            fputs("fixture Clazy module load/ABI failure\n", stderr);
            return !strcmp(bundle, "abi") ? 134 : 2;
        }
        puts("Enabled checks:\n    clazy-qstring-arg");
        if (!bundle || strcmp(bundle, "incomplete"))
            puts("    clazy-qgetenv\n    clazy-non-pod-global-static\n    clazy-qstring-ref");
        return 0;
    }
    FILE *log = fopen(getenv("LINT_PROBE_LOG"), "a");
    if (!log) return 3;
    fputs(argv[0], log);
    for (int i = 1; i < argc; ++i) fprintf(log, "\t%s", argv[i]);
    fputc('\n', log); fclose(log);
    if (project) {
        FILE *source = fopen(project, "rb");
        FILE *copy = fopen(getenv("LINT_PROBE_DATABASE"), "wb");
        if (!source || !copy) return 3;
        for (int c; (c = fgetc(source)) != EOF;) fputc(c, copy);
        fclose(source); fclose(copy);
        printf("Checking %s ...\n", getenv("LINT_PROBE_A"));
        if (!mode || strcmp(mode, "missing-tu"))
            printf("Checking %s ...\n", getenv("LINT_PROBE_B"));
        if (mode && !strcmp(mode, "bad-xml")) fputs("<results><errors>", stderr);
        else if (mode && !strcmp(mode, "error"))
            fputs("<results><errors><error id='syntaxError' severity='error' msg='bad source'/>"
                  "<error id='nullPointer' severity='error' msg='second error'>"
                  "<location file='later.hpp' line='7'/></error></errors></results>", stderr);
        else fputs("<results><errors/></results>", stderr);
        return status;
    }
    if (hit && getenv("LINT_PROBE_FRONTEND_ERROR"))
        fputs("fixture.cpp:1:1: error: frontend failed despite exit zero\n", stderr);
    const char *sites = getenv("LINT_PROBE_NAMING_SITES");
    if (hit && sites && strstr(argv[0], "clang-tidy"))
        for (int i = 0; i < atoi(sites); ++i)
            fprintf(stderr, "%s:%d:1: warning: fixture member [readability-identifier-naming]\n",
                    getenv("LINT_PROBE_B"), 3 + i);
    const char *tags = getenv("LINT_PROBE_TAGS");
    if (hit && tags && strstr(argv[0], "clang-tidy"))
        for (int i = 0; i < 2; ++i)
            fprintf(stderr, "%s:3:1: warning: fixture shared site [%s]\n",
                    getenv("LINT_PROBE_SITE") ? getenv("LINT_PROBE_SITE") : getenv("LINT_PROBE_B"), tags);
    if (hit && status) fputs("lint fixture unfinished\n", stderr);
    return hit ? status : 0;
}
'''
    suffix = '.exe' if os.name == 'nt' else ''
    fake = os.path.join(tmp, 'lint-compiler-probe' + suffix)
    compiled = subprocess.run(['c++', '-x', 'c', '-', '-o', fake], input=fake_src,
                              capture_output=True, text=True, encoding='utf-8', errors='replace')
    check(compiled.returncode == 0, f'the native stand-in did not compile:\n{compiled.stderr}')
    if compiled.returncode == 0:
        for name in ('clazy-standalone', 'clang-tidy', 'cppcheck'):
            shutil.copy2(fake, os.path.join(tmp, name + suffix))
        env = dict(CHILD_ENV, PATH=tmp + os.pathsep + CHILD_ENV.get('PATH', ''), LINT_JOBS='1',
                   LINT_PROBE_A=db[0]['file'], LINT_PROBE_B=db[1]['file'],
                   LINT_PROBE_LOG=os.path.join(tmp, 'invocations.log'),
                   LINT_PROBE_VERSIONS=os.path.join(tmp, 'versions.log'),
                   LINT_PROBE_BUNDLE_LOG=os.path.join(tmp, 'bundle-probes.log'),
                   LINT_PROBE_DATABASE=os.path.join(tmp, 'cppcheck_commands.json'))
        for entry in db:
            entry['arguments'][0] = fake
        write(database, json.dumps(db))
        scans = 0
        # Exercise every exit class once, plus profile/gate interactions and
        # recovery after failures; the verdict logic does not need their product.
        verdict_cases = (
            ('full', (), 0), ('full', (), 1), ('full', (), 2), ('full', (), 134),
            ('full', (), 0), ('full', ('--gate',), 1),
            ('review', (), 2), ('review', ('--gate',), 134), ('review', ('--gate',), 0),
        )
        for profile, args, status in verdict_cases:
            env['LINT_PROBE_STATUS'] = str(status)
            p = run(tmp, *args, env=env, profile=profile)
            if status:
                unfinished(p, ('clazy', 'clang-tidy'), status)
                check(f'cppcheck exited {status} — its findings are untrustworthy' in p.stdout + p.stderr,
                      f'cppcheck must reject exit {status}:\n{p.stdout}{p.stderr}')
            else:
                check(p.returncode == 0 and 'exited ' not in p.stderr,
                      f'a recovered tool must run again:\n{p.stdout}{p.stderr}')
            scans += 5  # once per source for Clazy/tidy, one whole-tree cppcheck
            with open(env['LINT_PROBE_LOG'], encoding='utf-8') as f:
                check(len(f.readlines()) == scans, 'every invocation must execute every analyzer again')
        with open(env['LINT_PROBE_VERSIONS'], encoding='utf-8') as f:
            probes = [os.path.normcase(os.path.basename(line.strip())) for line in f]
        expected_probes = ['lint-compiler-probe', 'clazy-standalone', 'clang-tidy', 'cppcheck']
        check(all(probes.count(os.path.normcase(name + suffix)) == scans // 5
                  for name in expected_probes), 'every run must identify the compiler and all analyzers')
        for profile in ('review', 'full'):
            env['LINT_PROBE_FRONTEND_ERROR'] = '1'
            unfinished(run(tmp, '--gate', env=env, profile=profile), ('clazy', 'clang-tidy'), 1)
        env.pop('LINT_PROBE_FRONTEND_ERROR')
        for mode, expected in (('error', 'cppcheck error [syntaxError]'),
                               ('bad-xml', 'cppcheck produced no complete XML verdict'),
                               ('missing-tu', 'cppcheck did not scan the whole tree')):
            env['LINT_PROBE_XML'] = mode
            profile, args = ('review', ('--gate',)) if mode == 'bad-xml' else ('full', ())
            p = run(tmp, *args, env=env, profile=profile)
            check(p.returncode != 0 and expected in p.stdout + p.stderr,
                  f'cppcheck exit 0 with {mode} must fail:\n{p.stdout}{p.stderr}')
            if mode == 'error':
                check('cppcheck error [nullPointer]: later.hpp:7: second error' in p.stdout,
                      f'all cppcheck errors must retain their locations:\n{p.stdout}')

        # Count actual launches, rather than just trusting phase counters.
        # ClangTool visits every file once using the unchanged multi-command DB;
        # its warnings remain measurable even when normal builds pass -Werror.
        env.pop('LINT_PROBE_XML', None)
        env['LINT_PROBE_STATUS'] = '0'
        with open(env['LINT_PROBE_LOG'], encoding='utf-8') as f:
            before = len(f.readlines())
        alternate = dict(db[0], arguments=db[0]['arguments'] + ['-DLINT_DRIVER_VARIANT=2'])
        write(database, json.dumps([db[0], alternate, db[1]]))
        clean(tmp, '--gate', env=env, tus=3)
        with open(env['LINT_PROBE_LOG'], encoding='utf-8') as f:
            commands = [line.rstrip('\n').split('\t') for line in f.readlines()[before:]]
        expected = {'lint-compiler-probe': 0, 'clazy-standalone': 2, 'clang-tidy': 2, 'cppcheck': 1}
        check(len(commands) == sum(expected.values()), 'duplicate sources must remove only repeated AST launches')
        for tool, count in expected.items():
            actual = [argv for argv in commands if os.path.normcase(os.path.basename(argv[0])) == os.path.normcase(tool + suffix)]
            check(len(actual) == count, f'{tool} launched {len(actual)} times, expected {count}')
            if tool in ('clazy-standalone', 'clang-tidy'):
                check(sorted(argv[-1] for argv in actual) == sorted(e['file'] for e in db),
                      f'{tool} must visit every source exactly once')
                check(all('--extra-arg=-Wno-error' in argv for argv in actual),
                      f'{tool} must measure analyzer warnings without the normal build -Werror gate')
        with open(env['LINT_PROBE_DATABASE'], encoding='utf-8') as f:
            effective = json.load(f)
        check(len(effective) == 3 and any('-DLINT_DRIVER_VARIANT=2' in e['arguments'] for e in effective),
              'Cppcheck must receive all configurations, including repeated sources')
        for profile in ('review', 'full'):
            with open(env['LINT_PROBE_LOG'], encoding='utf-8') as f:
                before = len(f.readlines())
            clean(tmp, '--gate', env=env, tus=3, profile=profile)
            with open(env['LINT_PROBE_LOG'], encoding='utf-8') as f:
                selected = [line.rstrip('\n').split('\t') for line in f.readlines()[before:]]
            tidy_commands = [argv for argv in selected
                             if os.path.normcase(os.path.basename(argv[0])) == os.path.normcase('clang-tidy' + suffix)]
            check(len(tidy_commands) == 2 and all(
                ('--checks=-*,readability-identifier-naming' in argv) == (profile == 'review')
                and '--config-file=' + os.path.join(ROOT, '.clang-tidy') in argv
                and '--extra-arg=-Wno-error' in argv for argv in tidy_commands),
                f'{profile} must select naming-only or full checks while retaining the shared config')
            clazy_commands = [argv for argv in selected
                              if os.path.normcase(os.path.basename(argv[0])) == os.path.normcase('clazy-standalone' + suffix)]
            check(len(clazy_commands) == 2 and all(
                '--checks=level0,level1' in argv and '--extra-arg=-Wno-error' in argv for argv in clazy_commands),
                f'{profile} must retain the Qt checks and warning measurement')

        # Reuse these tools and the repeated-source database for the fused
        # driver. Compatibility probes must not masquerade as AST launches.
        plugin = os.path.join(tmp, 'Clazy fixture module' + ('.dll' if os.name == 'nt' else '.so'))
        write(plugin, 'fixture module bytes 1\n')
        fused_args = ('--clazy-plugin', plugin)
        clazy_checks = ('clazy-qstring-arg', 'clazy-qgetenv', 'clazy-non-pod-global-static')
        fused_identities = {}
        for profile in ('review', 'full'):
            before = len(logged_commands(env['LINT_PROBE_LOG']))
            report = clean(tmp, *fused_args, env=env, tus=3, profile=profile, combined=True)
            fused_identities[profile] = identity(report)
            selected = logged_commands(env['LINT_PROBE_LOG'])[before:]
            tidy_commands = [argv for argv in selected
                             if os.path.normcase(os.path.basename(argv[0])) == os.path.normcase('clang-tidy' + suffix)]
            checks = ','.join(clazy_checks)
            if profile == 'review':
                checks = '-*,readability-identifier-naming,' + checks
            check(len(selected) == 3 and len(tidy_commands) == 2
                  and sorted(argv[-1] for argv in tidy_commands) == sorted(e['file'] for e in db)
                  and all('--load=' + plugin in argv and '--checks=' + checks in argv
                          and '--config-file=' + os.path.join(ROOT, '.clang-tidy') in argv
                          and '--extra-arg=-Wno-error' in argv for argv in tidy_commands),
                  f'{profile}: fusion must retain full config and visit every source once: {selected}')
            with open(env['LINT_PROBE_DATABASE'], encoding='utf-8') as source:
                effective = json.load(source)
            check(len(effective) == 3 and any('-DLINT_DRIVER_VARIANT=2' in e['arguments'] for e in effective),
                  'fusion must preserve every command for Cppcheck too')
            probes = logged_commands(env['LINT_PROBE_BUNDLE_LOG'])[-2:]
            check(probes[0][1:] == ['--checks=level0,level1', '--list-checks']
                  and probes[1][1:] == ['--load=' + plugin, '--config={}', '--checks=-*,clazy-*', '--list-checks'],
                  f'fusion must verify the complete canonical Clazy set without project config: {probes}')
        split_report = clean(tmp, *fused_args, '--separate-clang-tools', env=env, tus=3)
        check(identity(split_report) != fused_identities['full'], 'split and fused modes must have distinct instruments')
        check(fused_identities['review'] != fused_identities['full'], 'fused profiles must have distinct instruments')
        write(plugin, 'fixture module bytes 2\n')
        check(identity(clean(tmp, *fused_args, env=env, tus=3, combined=True)) != fused_identities['full'],
              'changed module bytes must change the fused instrument')
        write(plugin, 'fixture module bytes 1\n')
        env['LINT_PROBE_BUNDLE'] = 'expanded'
        check(identity(clean(tmp, *fused_args, env=env, tus=3, combined=True)) != fused_identities['full'],
              'changed canonical checks must change the fused instrument')
        env.pop('LINT_PROBE_BUNDLE')
        other_plugin = plugin + '.copy'
        shutil.copyfile(plugin, other_plugin)
        check(identity(clean(tmp, '--clazy-plugin', other_plugin, env=env, tus=3, combined=True))
              != fused_identities['full'], 'the selected module path must be part of the fused instrument')

        cache = os.path.join(tmp, 'CMakeCache.txt')
        write(cache, 'QIMGV_CLAZY_TIDY_PLUGIN:FILEPATH=' + plugin + '\n')
        check(identity(clean(tmp, env=env, tus=3, combined=True)) == fused_identities['full'],
              'the configured module must select the same complete instrument as its explicit path')
        for mode in ('load', 'abi', 'incomplete', 'empty', 'duplicate', 'no-header'):
            env['LINT_PROBE_BUNDLE'] = mode
            before = len(logged_commands(env['LINT_PROBE_LOG']))
            rejected = subprocess.run([sys.executable, LINT, tmp, '--no-cache', *fused_args],
                                      capture_output=True, text=True, encoding='utf-8', env=env)
            check(rejected.returncode == 1 and 'cannot use the requested Clazy clang-tidy module:' in rejected.stderr
                  and re.findall(r'^lint: (\S+) (start|end)\b', rejected.stderr, re.M)
                  == [('initialization', 'start'), ('initialization', 'end')]
                  and len(logged_commands(env['LINT_PROBE_LOG'])) == before,
                  f'explicit {mode} module must fail during initialization:\n{rejected.stdout}{rejected.stderr}')
            fallback = run(tmp, env=env, tus=3)
            check(fallback.returncode == 0 and 'running complete tools separately:' in fallback.stderr,
                  f'automatic {mode} module must safely run complete split analysis:\n{fallback.stdout}{fallback.stderr}')
            selected = logged_commands(env['LINT_PROBE_LOG'])[before:]
            fallback_tidy = [argv for argv in selected
                             if os.path.normcase(os.path.basename(argv[0])) == os.path.normcase('clang-tidy' + suffix)]
            check(len(selected) == 5 and len(fallback_tidy) == 2
                  and all(not any(arg.startswith(('--checks=', '--load=')) for arg in argv)
                          and '--config-file=' + os.path.join(ROOT, '.clang-tidy') in argv for argv in fallback_tidy),
                  f'auto {mode} fallback must retain every full tidy rule: {selected}')
        before = len(logged_commands(env['LINT_PROBE_BUNDLE_LOG']))
        clean(tmp, *fused_args, '--separate-clang-tools', env=env, tus=3)
        check(len(logged_commands(env['LINT_PROBE_BUNDLE_LOG'])) == before,
              'explicit separation must bypass even an incompatible configured module')
        env.pop('LINT_PROBE_BUNDLE')
        os.remove(cache)

        for invalid_plugin in ('', plugin + '-NOTFOUND'):
            before = len(logged_commands(env['LINT_PROBE_LOG']))
            rejected = subprocess.run([sys.executable, LINT, tmp, '--no-cache', '--clazy-plugin=' + invalid_plugin],
                                      capture_output=True, text=True, encoding='utf-8', env=env)
            check(rejected.returncode == 1 and 'cannot use the requested Clazy clang-tidy module:' in rejected.stderr
                  and re.findall(r'^lint: (\S+) (start|end)\b', rejected.stderr, re.M)
                  == [('initialization', 'start'), ('initialization', 'end')]
                  and len(logged_commands(env['LINT_PROBE_LOG'])) == before,
                  f'explicit plugin {invalid_plugin!r} must fail during initialization:\n'
                  f'{rejected.stdout}{rejected.stderr}')

        # A single diagnostic can name several checks, even from both families.
        # Repeated messages at that site count once per check, not once per tag list.
        env['LINT_PROBE_TAGS'] = ', '.join((*clazy_checks, 'readability-identifier-naming', 'bugprone-branch-clone'))
        tagged = clean(tmp, *fused_args, '--show-sites', env=env, tus=3, combined=True)
        expected_tags = {('clazy', name.removeprefix('clazy-')): 1 for name in clazy_checks}
        expected_tags.update({('clang-tidy', 'readability-identifier-naming'): 1,
                              ('clang-tidy', 'bugprone-branch-clone'): 1})
        check(counts(tagged) == expected_tags and tagged.count(f'{b_path}:3') == len(expected_tags),
              f'all comma-separated tags must retain independent unique sites:\n{tagged}')
        env['LINT_PROBE_SITE'] = os.path.join(tmp, 'tests', 'noise.h')
        env['LINT_PROBE_TAGS'] = ('clazy-non-pod-global-static, clazy-qgetenv, readability-identifier-naming, '
                                  'bugprone-unchecked-optional-access, bugprone-unchecked-string-to-number-conversion, '
                                  'bugprone-exception-escape')
        filtered = clean(tmp, *fused_args, env=env, tus=3, combined=True)
        check(counts(filtered) == {('clazy', 'qgetenv'): 1, ('clang-tidy', 'readability-identifier-naming'): 1},
              f'fusion must retain the exact Clazy/test-noise filters:\n{filtered}')
        env.pop('LINT_PROBE_SITE')
        env.pop('LINT_PROBE_TAGS')
        for profile in ('review', 'full'):
            env['LINT_PROBE_FRONTEND_ERROR'] = '1'
            unfinished(run(tmp, *fused_args, '--gate', env=env, tus=3, profile=profile, combined=True),
                       ('clang-combined',), 1)
        env.pop('LINT_PROBE_FRONTEND_ERROR')
        for status, profile, args in ((1, 'full', ()), (2, 'full', ('--gate',)),
                                      (134, 'review', ('--gate',))):
            env['LINT_PROBE_STATUS'] = str(status)
            failed = run(tmp, *fused_args, *args, env=env, tus=3, profile=profile, combined=True)
            unfinished(failed, ('clang-combined',), status)
            check(f'cppcheck exited {status} — its findings are untrustworthy' in failed.stdout + failed.stderr,
                  'fused analysis must still reject a failed Cppcheck verdict')
        env['LINT_PROBE_STATUS'] = '0'
        clean(tmp, *fused_args, env=env, tus=3, combined=True)

        # Run the actual cppcheck with the driver's recorded options. Defining
        # its missing Clang builtin must not collapse configuration exploration:
        # every null dereference on both sides of these guards must be found.
        feature_source = '''\
#if UNRELATED
int unrelated_on() { int *p = nullptr; return *p; }
#else
int unrelated_off() { int *p = nullptr; return *p; }
#endif
#if __has_feature(custom_clang_feature) || defined(__CUSTOM_CLANG_FEATURE__)
int feature_on() { int *p = nullptr; return *p; }
#else
int feature_off() { int *p = nullptr; return *p; }
#endif
#if __has_feature(address_sanitizer) || defined(__SANITIZE_ADDRESS__)
int address_on() { int *p = nullptr; return *p; }
#else
int address_off() { int *p = nullptr; return *p; }
#endif
int unconditional() { int *p = nullptr; return *p; }
#define CHECK(condition) do { if (!(condition)) return 1; } while (false)
int called(int, int);
int numeric_macro() { CHECK(called(1, 2)); return 0; }
'''
        feature_path = os.path.join(tmp, 'features.cpp')
        feature_database = os.path.join(tmp, 'feature_commands.json')
        write(feature_path, feature_source)
        with open(env['LINT_PROBE_DATABASE'], encoding='utf-8') as f:
            feature_entry = json.load(f)[0]
        feature_entry['arguments'] = ['c++'] + [
            feature_path if arg == feature_entry['file'] else arg
            for arg in feature_entry['arguments'][1:]]
        feature_entry['file'] = feature_path
        write(feature_database, json.dumps([feature_entry]))
        cppcheck_command = next(argv for argv in commands
                                if os.path.normcase(os.path.basename(argv[0])) == os.path.normcase('cppcheck' + suffix))
        cppcheck_command = [shutil.which('cppcheck')] + [
            '--project=' + feature_database if arg.startswith('--project=') else arg
            for arg in cppcheck_command[1:]]
        probe = subprocess.run(cppcheck_command, cwd=tmp, capture_output=True,
                               text=True, encoding='utf-8', errors='replace', env=CHILD_ENV)
        try:
            diagnostics = ET.fromstring(probe.stderr).findall('./errors/error')
            reported = {location.get('line') for error in diagnostics
                        if error.get('id') == 'nullPointer'
                        for location in error.findall('location')
                        if os.path.abspath(location.get('file', '')) == feature_path}
            expected = {str(i) for i, line in enumerate(feature_source.splitlines(), 1)
                        if 'return *p' in line}
            unexpected = [error.attrib for error in diagnostics
                          if error.get('severity') == 'error' and error.get('id') != 'nullPointer']
            check(probe.returncode == 0 and expected <= reported and not unexpected,
                  f'cppcheck must parse numeric macros and check both arms of guards:\n'
                  f'{probe.stdout}{probe.stderr}')
        except ET.ParseError:
            check(False, f'cppcheck feature probe produced invalid XML:\n{probe.stderr}')

    # Ordinary warnings remain valid verdicts. The baseline and config live in
    # a copied tiny fixture, so this never updates the project's ledger.
    baseline_root = os.path.join(tmp, 'baseline-fixture')
    baseline_scripts = os.path.join(baseline_root, 'scripts')
    os.makedirs(baseline_scripts)
    for name in ('lint.py', 'lint_jobs.py', 'clang_bundle.py', 'check_resources.py'):
        shutil.copyfile(os.path.join(os.path.dirname(LINT), name), os.path.join(baseline_scripts, name))
    shutil.copyfile(os.path.join(ROOT, '.clang-tidy'), os.path.join(baseline_root, '.clang-tidy'))
    baseline_lint = os.path.join(baseline_scripts, 'lint.py')
    for entry in db:
        entry['arguments'][0] = 'c++'
        entry['command'] = 'lint-command-field-must-not-run --invalid'
    write(database, json.dumps(db))
    write(b_path, valid_b + 'class NamingFixture { int value = 1; public: int get() const { return value; } };\n'
          + 'int duplicate_branch(bool enabled) { if (enabled) return 1; else return 1; }\n')
    report = clean(tmp, script=baseline_lint)
    review_report = clean(tmp, script=baseline_lint, profile='review')
    check('readability-identifier-naming' in review_report and 'bugprone-branch-clone' not in review_report
          and 'bugprone-branch-clone' in report,
          f'the actual tidy must select naming-only or full checks:\n{review_report}\n{report}')
    records, tool = [], None
    headers = {name: name for name in ('clazy', 'clang-tidy', 'cppcheck')}
    for line in report.splitlines():
        if line.endswith(':'):
            tool = headers.get(line[:-1])
        elif tool and (match := re.fullmatch(r'\s+(\d+)\s+(\S+)', line)):
            records.append(f'{tool} {match[2]} {match[1]}')
    check(any(line.startswith('clang-tidy readability-identifier-naming ') for line in records),
          f'the fixture must produce a real baseline warning:\n{report}')
    instrument = re.search(r' instrument (\S+)', report)
    check(instrument is not None, f'the report needs an instrument:\n{report}')
    if instrument:
        write(os.path.join(baseline_scripts, 'lint-baseline.txt'),
              f'instrument {instrument[1]}\n' + '\n'.join(records) + '\n')
        accepted = run(tmp, '--gate', script=baseline_lint)
        check(accepted.returncode == 0 and 'lint baseline holds' in accepted.stdout,
              f'arguments must override an invalid command and match the baseline:\n'
              f'{accepted.stdout}{accepted.stderr}')

    # Identity follows the effective arguments, never an ignored command field.
    db[0]['command'] += ' --ignored-change'
    write(database, json.dumps(db))
    unchanged = clean(tmp, script=baseline_lint)
    check(re.search(r' instrument (\S+)', unchanged)[1] == instrument[1],
          'an ignored command field changed the instrument')
    previous = instrument[1]
    db[0]['arguments'].insert(1, '-DLINT_DRIVER_ARGUMENT=1')
    for value in (1, 2):
        db[0]['arguments'][1] = f'-DLINT_DRIVER_ARGUMENT={value}'
        write(database, json.dumps(db))
        changed = clean(tmp, script=baseline_lint)
        current = re.search(r' instrument (\S+)', changed)[1]
        check(current != previous, 'changed effective arguments reused an instrument')
        previous = current

    # Command-only databases use platform quoting and may name relative files.
    # The space in the object path must not swallow the analyzer arguments.
    for entry in db:
        argv = entry.pop('arguments')
        entry['file'] = os.path.basename(entry['file'])
        argv[-3], argv[-1] = entry['file'], entry['file'] + ' output.o'
        entry['command'] = subprocess.list2cmdline(argv) if os.name == 'nt' else shlex.join(argv)
    write(database, json.dumps(db))
    relative = run(tmp, '--gate', '--show-sites', script=baseline_lint)
    check(relative.returncode != 0 and 'NEW     clang-tidy readability-identifier-naming: 1' in relative.stdout
          and 'UNFINISHED' not in relative.stdout and 'exited ' not in relative.stderr,
          f'a quoted command and relative source must produce a complete NEW verdict:\n'
          f'{relative.stdout}{relative.stderr}')
    check(f'{b_path}:3' in relative.stdout,
          f'a relative diagnostic must resolve against the compilation directory:\n{relative.stdout}')

    if compiled.returncode == 0:
        # Profile identity and ledger regressions use the same native stand-ins;
        # another copy keeps all deliberate baseline edits out of the checkout.
        profile_root = os.path.join(tmp, 'profile-fixture')
        profile_scripts = os.path.join(profile_root, 'scripts')
        os.makedirs(profile_scripts)
        for name in ('lint.py', 'lint_jobs.py', 'clang_bundle.py', 'check_resources.py'):
            shutil.copyfile(os.path.join(os.path.dirname(LINT), name), os.path.join(profile_scripts, name))
        config = os.path.join(profile_root, '.clang-tidy')
        shutil.copyfile(os.path.join(ROOT, '.clang-tidy'), config)
        script = os.path.join(profile_scripts, 'lint.py')
        baseline = os.path.join(profile_scripts, 'lint-baseline.txt')
        profile_db = [{'directory': tmp, 'file': path,
                       'arguments': [fake, '-Werror', '-I' + tmp, '-c', path, '-o', path + '.o']}
                      for path in (a_path, b_path)]
        write(database, json.dumps(profile_db))
        env['LINT_PROBE_NAMING_SITES'] = '0'
        identities = {}
        for profile in ('review', 'full'):
            report = clean(tmp, script=script, env=env, profile=profile)
            identities[profile] = re.search(r' instrument (\S+)', report)[1]
        check(identities['review'] != identities['full'], 'review and full must never share an instrument')
        with open(config, encoding='utf-8') as f:
            original_config = f.read()
        write(config, original_config + '\n# fixture policy identity changed\n')
        for profile in identities:
            changed = clean(tmp, script=script, env=env, profile=profile)
            check(re.search(r' instrument (\S+)', changed)[1] != identities[profile],
                  f'{profile} must fingerprint the actual configuration contents')
        write(config, original_config)
        retired = 'gcc old-style-cast 1\ngcc-gated sign-compare 1\n'
        bugprone = 'clang-tidy bugprone-branch-clone 1\n'
        naming = 'clang-tidy readability-identifier-naming'
        for profile, identity in identities.items():
            inactive = retired + (bugprone if profile == 'review' else '')
            for group in (identity, 'unrelated-instrument'):
                write(baseline, f'instrument {group}\n' + inactive)
                accepted = run(tmp, '--gate', script=script, env=env, profile=profile)
                check(accepted.returncode == 0 and 'lint baseline holds' in accepted.stdout,
                      f'{profile} must ignore unselected debt in existing or unknown groups:\n'
                      f'{accepted.stdout}{accepted.stderr}')
            write(baseline, f'instrument {identity}\n' + retired + bugprone)
            checked = run(tmp, '--gate', script=script, env=env, profile=profile)
            check((checked.returncode == 0) == (profile == 'review')
                  and (profile == 'review' or 'GONE    clang-tidy bugprone-branch-clone' in checked.stdout),
                  f'only full can judge absent bugprone findings:\n{checked.stdout}{checked.stderr}')
            write(baseline, 'instrument unrelated-instrument\n' + bugprone)
            checked = run(tmp, '--gate', script=script, env=env, profile=profile)
            check((checked.returncode == 0) == (profile == 'review')
                  and (profile == 'review' or 'has no group in the baseline' in checked.stdout),
                  f'{profile} unknown-instrument detection must use relevant finding keys:\n'
                  f'{checked.stdout}{checked.stderr}')
            write(baseline, 'instrument unrelated-instrument\n' + naming + ' 1\n')
            checked = run(tmp, '--gate', script=script, env=env, profile=profile)
            check(checked.returncode != 0 and 'has no group in the baseline' in checked.stdout,
                  f'{profile} cannot silently accept relevant debt measured by another instrument')
            write(baseline, 'instrument unrelated-instrument\n' + naming + f' 9\ninstrument {identity}\n')
            accepted = run(tmp, '--gate', script=script, env=env, profile=profile)
            check(accepted.returncode == 0, f'{profile} must use only its own recorded group')
            for sites, recorded, expected in ((1, None, 'NEW'), (2, 1, 'GREW'), (1, 2, 'STALE'),
                                              (0, 1, 'GONE'), (0, 0, 'GONE')):
                env['LINT_PROBE_NAMING_SITES'] = str(sites)
                row = '' if recorded is None else f'{naming} {recorded}\n'
                write(baseline, f'instrument {identity}\n' + row)
                checked = run(tmp, '--gate', script=script, env=env, profile=profile)
                check(checked.returncode != 0 and f'{expected:<8}{naming}' in checked.stdout,
                      f'{profile} must reject {expected} naming debt, including zero baseline rows:\n'
                      f'{checked.stdout}{checked.stderr}')
            env['LINT_PROBE_NAMING_SITES'] = '1'
            write(baseline, f'instrument {identity}\n{naming} 1\n')
            accepted = run(tmp, '--gate', script=script, env=env, profile=profile)
            check(accepted.returncode == 0 and 'lint baseline holds' in accepted.stdout,
                  f'{profile} must accept a matching warning count')
            env['LINT_PROBE_NAMING_SITES'] = '0'

if failures:
    print('\n'.join(f'FAIL: {failure}' for failure in failures))
    sys.exit(1)
print('lint driver contract holds')
