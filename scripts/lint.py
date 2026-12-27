#!/usr/bin/env python3
"""Run the real static analyzers against the compilation database.

Usage: lint.py [build-dir] [--profile review|full] [--gate] [--show-sites] [--files source.cpp ... | --changed]
review runs Clazy, naming checks and Cppcheck; full also runs the bugprone checks.
--gate compares this profile's unique finding sites with its reviewed ledger.
--changed selects compilation-database sources changed since origin/rustcore,
including uncommitted and untracked files; local feedback only.
Compiler warnings are enforced by the normal build, without another syntax pass.
Cppcheck manages its native incremental cache; --gate and --no-cache bypass it.
"""
import argparse
import collections
import concurrent.futures
import contextlib
import ctypes
import hashlib
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

from clang_bundle import clazy_checks
from lint_jobs import lint_workers
from check_resources import budget

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('build_dir', nargs='?', default='build')
parser.add_argument('--profile', choices=('review', 'full'), default='full',
                    help='review: Qt, naming and Cppcheck; full: also all configured bugprone checks')
parser.add_argument('--gate', action='store_true')
parser.add_argument('--show-sites', '--sites', action='store_true')
parser.add_argument('--no-cache', action='store_true', help='disable Cppcheck native incremental analysis')
parser.add_argument('--clazy-plugin', help='Clazy clang-tidy module; defaults to the configured CMake path')
parser.add_argument('--separate-clang-tools', action='store_true', help='run standalone Clazy and clang-tidy separately')
parser.add_argument('--files', nargs='+', help='source paths relative to the invoking directory; local feedback only')
parser.add_argument('--changed', action='store_true',
                    help='analyze compilation-database sources changed since origin/rustcore; local feedback only')
ARGS = parser.parse_args()
if ARGS.files and ARGS.changed:
    parser.error('--files and --changed cannot be combined')
if ARGS.gate and (ARGS.files or ARGS.changed):
    parser.error('--files and --changed are local feedback and cannot be combined with --gate')
BUILD = os.path.abspath(ARGS.build_dir)
GATE = ARGS.gate
SELECTED = bool(ARGS.files or ARGS.changed)
SHOW_SITES = ARGS.show_sites
REPORT = {"status": "running", "phases": [], "coverage": []}
BASELINE = os.path.join(ROOT, 'scripts', 'lint-baseline.txt')
CONFIG = os.path.join(ROOT, '.clang-tidy')
TIMEOUT_STATUS = 124
REVIEW_TIDY_CHECKS = '-*,readability-identifier-naming'
# Retired checks have executable architecture rules; see lint-baseline.txt.
FROZEN = {'duplInheritedMember'}
# Test harness dataflow is outside tidy's model; production stays checked.
TEST_NOISE = {'bugprone-unchecked-optional-access', 'bugprone-unchecked-string-to-number-conversion',
              'bugprone-exception-escape'}
SKIP = ('/3rdparty/', '_autogen/', '/corrosion/', '/_deps/spdlog-src/', '.rc')
CLAZY = re.compile(r'^(.+?):(\d+):\d+: .* \[-Wclazy-([a-zA-Z0-9_-]+)\]$')
TIDY = re.compile(r'^(.+?):(\d+):\d+: .* \[((?:bugprone|readability)-[a-zA-Z0-9_-]+)(?:,.*)?\]$')
COMBINED = re.compile(r'^(.+?):(\d+):\d+: .* \[((?:(?:clazy|bugprone|readability)-[a-zA-Z0-9_-]+)(?:, ?(?:clazy|bugprone|readability)-[a-zA-Z0-9_-]+)*)\]$')


def skipped(path):
    return any(part in path.replace('\\', '/') for part in SKIP)


def split_argv(command):
    if os.name != 'nt':
        return shlex.split(command)
    # Let Windows implement its own quote/backslash rules, including empty args
    # and an include path ending in a backslash immediately before its quote.
    shell = ctypes.WinDLL('shell32', use_last_error=True)
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    shell.CommandLineToArgvW.argtypes = [ctypes.c_wchar_p, ctypes.POINTER(ctypes.c_int)]
    shell.CommandLineToArgvW.restype = ctypes.POINTER(ctypes.c_wchar_p)
    kernel.LocalFree.argtypes = [ctypes.c_void_p]
    kernel.LocalFree.restype = ctypes.c_void_p
    count = ctypes.c_int()
    argv = shell.CommandLineToArgvW(command, ctypes.byref(count))
    if not argv:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        return list(argv[:count.value])
    finally:
        kernel.LocalFree(ctypes.cast(argv, ctypes.c_void_p))


def entries():
    with open(os.path.join(BUILD, 'compile_commands.json'), encoding='utf-8') as f:
        raw = json.load(f)
    result = []
    for entry in raw:
        e = dict(entry)
        e['directory'] = os.path.abspath(os.path.join(BUILD, e['directory']))
        e['file'] = os.path.abspath(os.path.join(e['directory'], e['file']))
        if skipped(e['file']):
            continue
        e['argv'] = list(e['arguments']) if 'arguments' in e else split_argv(e['command'])
        if not e['argv']:
            raise ValueError('empty compiler invocation: ' + e['file'])
        result.append(e)
    if not result:
        raise ValueError('compilation database contains no source files')
    return result


def build_inputs(*targets):
    command = ['cmake', '--build', BUILD, '--parallel', str(budget()['jobs']), '--target']
    status = subprocess.call([*command, *targets])
    if status:
        REPORT['build_exit_status'] = status
        print(f'lint: building analysis inputs failed (exit {status})', file=sys.stderr)
        sys.exit(status)


def cache_value(key):
    cache = os.path.join(BUILD, 'CMakeCache.txt')
    if os.path.isfile(cache):
        with open(cache, encoding='utf-8') as stream:
            for line in stream:
                if line.startswith(key + '='):
                    return line.partition('=')[2].strip()
    return None


def prepare_database():
    # Only the enclosing graph for this exact tree has already built the
    # inputs. CTest children can also invoke lint on independent fixtures.
    ready = os.environ.get('QIMGV_ANALYSIS_READY')
    if ready and os.path.normcase(os.path.realpath(ready)) == os.path.normcase(os.path.realpath(BUILD)):
        return True, None
    target = cache_value('QIMGV_ANALYSIS_TARGET:INTERNAL')
    if (SELECTED or not target) and os.path.isfile(os.path.join(BUILD, 'build.ninja')):
        # Regenerate before resolving changed files or looking up object names,
        # including on trees configured before analysis-inputs existed.
        build_inputs('build.ninja')
        target = cache_value('QIMGV_ANALYSIS_TARGET:INTERNAL')
    if target and not SELECTED:
        build_inputs(target)
        return True, target
    return False, target


def build_objects(srcs, target):
    # Ninja's object edge includes Qt autogen and all transitive BMI producers.
    # Standalone compilation databases without modules need no native build.
    objects = []
    for entry in srcs:
        if target or any(arg.endswith('.modmap') for arg in entry['argv']):
            output = os.path.join(entry['directory'], entry['output'])
            objects.append(os.path.relpath(os.path.realpath(output), os.path.realpath(BUILD)))
    # Keep long --changed requests below the Windows command line limit.
    for start in range(0, len(objects), 64):
        build_inputs(*objects[start:start + 64])


DEFAULT_CHANGED_BASE = 'origin/rustcore'
HEADER_SUFFIXES = ('.h', '.hh', '.hpp', '.hxx', '.inl')
SOURCE_SUFFIXES = ('.c', '.cc', '.cpp', '.cxx')


def git_changed_paths(base):
    def git(*args):
        result = subprocess.run(['git', '-C', ROOT, '-c', 'core.quotepath=false', *args],
                                capture_output=True, text=True, encoding='utf-8', errors='replace')
        if result.returncode:
            sys.exit(f'cannot resolve changed files: git {args[0]} failed: {result.stderr.strip()}')
        return result.stdout

    merge_base = git('merge-base', base, 'HEAD').strip()
    if not merge_base:
        sys.exit(f'cannot resolve changed files: no merge-base between {base} and HEAD')
    tracked = git('diff', '--name-only', '--diff-filter=ACMR', merge_base)
    untracked = git('ls-files', '--others', '--exclude-standard')
    return sorted({path for path in (tracked + '\n' + untracked).splitlines() if path})


def resolve(tool):
    # CreateProcess otherwise searches Python's directory before PATH.
    return shutil.which(tool) or tool


def execute(cmd, cwd, timeout=1800):
    try:
        p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True,
                           encoding='utf-8', errors='replace', timeout=timeout)
        status = 128 - p.returncode if p.returncode < 0 else p.returncode
        return p.stdout, p.stderr, status
    except subprocess.TimeoutExpired as e:
        def text(value):
            return value.decode('utf-8', 'replace') if isinstance(value, bytes) else value or ''
        return text(e.stdout), text(e.stderr), TIMEOUT_STATUS
    except OSError as e:
        return '', str(e), 127


def run_status(cmd, cwd):
    # MSYS2 Clazy converts its narrow argv using the system code page. LLVM's
    # response-file reader accepts UTF-8 without that lossy conversion.
    if os.name == 'nt' and os.path.basename(cmd[0]).lower() == 'clazy-standalone.exe' and any(
            not arg.isascii() for arg in cmd[1:]):
        with tempfile.TemporaryDirectory(prefix='impulse-clazy-') as tmp:
            response = os.path.join(tmp, 'arguments.rsp')
            with open(response, 'w', encoding='utf-8') as stream:
                for arg in cmd[1:]:
                    stream.write('"' + arg.replace('\\', '\\\\').replace('"', '\\"') + '"\n')
            # A relative response filename also works when TEMP itself is
            # non-ASCII; CreateProcess accepts the working directory as UTF-16.
            stdout, stderr, status = execute([cmd[0], '@arguments.rsp'], tmp)
    else:
        stdout, stderr, status = execute(cmd, cwd)
    out = stdout + stderr
    # Clazy can return zero for driver errors before a TU is parsed. A printed
    # frontend error is never a successful verdict (or cacheable output).
    if status == 0 and re.search(r'^(?:[^\n]*?: )?(?:fatal )?error: |^Error while processing\b', out, re.M):
        status = 1
    return out, status


def summarize(out):
    for line in out.splitlines():
        if 'Assertion `' in line or 'fatal error' in line or 'PLEASE submit' in line:
            return line.strip()
    return next((line.strip() for line in out.splitlines() if line.strip()), 'no output')


def report_status(tool, subject, status, out):
    if status:
        print(f'lint: {tool}: {subject} exited {status} — {summarize(out)}',
              file=sys.stderr, flush=True)


@contextlib.contextmanager
def phase(name, **details):
    info = ''.join(f' {key}={value}' for key, value in details.items())
    started = time.monotonic()
    print(f'lint: {name} start{info}', file=sys.stderr, flush=True)
    try:
        yield
    finally:
        elapsed = time.monotonic() - started
        REPORT['phases'].append(dict(name=name, wall_seconds=round(elapsed, 3), **details))
        if 'save_report' in globals():
            save_report()
        print(f'lint: {name} end elapsed={elapsed:.2f}s',
              file=sys.stderr, flush=True)


def instrument_versions(srcs):
    tools = sorted({e['argv'][0] for e in srcs}) + ['clazy-standalone', 'clang-tidy', 'cppcheck']
    versions = []
    for tool in tools:
        out, status = run_status([resolve(tool), '--version'], ROOT)
        report_status(tool, '--version', status, out)
        if status:
            sys.exit(f'{tool} --version exited {status}; cannot identify the analyzer')
        versions.append([tool, out.strip()])
    return versions


def clang_module():
    if ARGS.separate_clang_tools:
        return None
    plugin = ARGS.clazy_plugin
    explicit = plugin is not None
    if not explicit:
        plugin = cache_value('QIMGV_CLAZY_TIDY_PLUGIN:FILEPATH')
    if not explicit and (not plugin or plugin.endswith('-NOTFOUND')):
        return None
    try:
        plugin = os.path.abspath(plugin)
        checks = clazy_checks(resolve('clazy-standalone'), resolve('clang-tidy'), plugin)
        with open(plugin, 'rb') as stream:
            identity = hashlib.sha256(stream.read()).hexdigest()
        return plugin, checks, identity
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        if explicit:
            sys.exit('cannot use the requested Clazy clang-tidy module: ' + str(error))
        print('lint: Clazy module unavailable; running complete tools separately: ' + str(error),
              file=sys.stderr, flush=True)
        return None


def fingerprint(srcs, versions):
    commands = [[e['file'], e['argv'] if 'arguments' in e else e['command']] for e in srcs]
    with open(CONFIG, encoding='utf-8') as config:
        policy = [ARGS.profile, config.read()]
    payload = json.dumps([commands, list(versions.items()), policy], sort_keys=True)
    return hashlib.sha256(payload.encode()).hexdigest()[:16]


def selected_findings(rows):
    # Review excludes configured bugprone checks; the full profile judges them.
    return {key: count for key, count in rows.items()
            if key[0] in ('clazy', 'clang-tidy', 'cppcheck') and
            (ARGS.profile == 'full' or key[0] != 'clang-tidy' or
             key[1] == 'readability-identifier-naming')}


def scan(srcs, tool, command, diagnostic):
    found = collections.defaultdict(set)
    crashes = []
    def one(e):
        out, status = run_status(command(e), e['directory'])
        report_status(tool, rel_to_root(e['file']), status, out)
        return e, out, status
    tasks = srcs
    completed_count = 0
    if tool in ('clazy', 'clang-tidy', 'clang-combined'):
        # ClangTool looks up ALL commands for each requested source in BUILD.
        # Launching once per database row repeats every configuration N times.
        # Keep the original database (and fingerprint), only deduplicate launches.
        tasks = list({e['file']: e for e in srcs}.values())
    workers = lint_workers(ceiling=8, per_worker_mib=450)
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex, \
            phase(tool, tus=len(srcs), workers=workers, invocations=len(tasks)):
        pending = [ex.submit(one, e) for e in tasks]
        for completed, future in enumerate(concurrent.futures.as_completed(pending), 1):
            e, out, status = future.result()
            completed_count += 1
            print(f'lint: {tool} progress={completed}/{len(tasks)} {rel_to_root(e["file"])}',
                  file=sys.stderr, flush=True)
            if status:
                crashes.append((e['file'], status, summarize(out)))
            for line in out.splitlines():
                m = diagnostic.match(line)
                if not m:
                    continue
                path, number, check = m.groups()
                path = os.path.abspath(os.path.join(e['directory'], path))
                test = '/tests/' in path.replace('\\', '/')
                for tag in check.split(',') if tool == 'clang-combined' else [check]:
                    tag = tag.strip()
                    family = tool
                    if tool == 'clang-combined':
                        family = 'clazy' if tag.startswith('clazy-') else 'clang-tidy'
                        if family == 'clazy':
                            tag = tag.removeprefix('clazy-')
                    if family == 'clazy' and test and tag == 'non-pod-global-static':
                        continue
                    if family == 'clang-tidy' and (skipped(path) or test and tag in TEST_NOISE):
                        continue
                    key = (family, tag) if tool == 'clang-combined' else tag
                    found[key].add((path, number))
    REPORT['coverage'].append(dict(tool=tool, expected_configurations=len(srcs),
                                   expected_invocations=len(tasks), completed_invocations=completed_count,
                                   failed_invocations=len(crashes)))
    return found, crashes


def cppcheck_cache(srcs, cmd, probe, cleanup):
    # The acceptance ledger needs current, exact sites. Native incremental mode
    # is for local feedback; cppcheck itself validates and replays its TU data.
    if ARGS.no_cache or GATE:
        return []
    try:
        libraries = [arg for arg in cmd if arg.startswith('--library=')]
        with open(probe, 'w', encoding='utf-8') as f:
            f.write('// cppcheck model lookup\n')
        out, status = run_status([cmd[0], '--debug-lookup', '--check-config', *libraries, probe], BUILD)
        paths = {os.path.abspath(os.path.join(BUILD, p))
                 for p in re.findall(r"looking for library '([^']+)'", out)}
        loaded = sorted(path for path in paths if os.path.isfile(path))
        configs = re.findall(r"looking for '([^']*cppcheck\.cfg)'", out)
        if status or not configs or not {'std.cfg', 'qt.cfg', 'googletest.cfg'} <= {os.path.basename(p) for p in loaded}:
            raise ValueError('model lookup unavailable')
        if any(os.path.exists(os.path.join(BUILD, path)) for path in configs):
            raise ValueError('external cppcheck.cfg')
        version, status = run_status([cmd[0], '--version'], BUILD)
        if status:
            raise ValueError('version unavailable')
        models = []
        for path in loaded:
            with open(path, 'rb') as f:
                models.append([path, hashlib.sha256(f.read()).hexdigest()])
        # Namespace explicit settings only: native hashes omit models/platform.
        # Exclude the temporary --project path, retain every ordered DB row.
        payload = json.dumps([srcs, cmd[:1] + cmd[2:], version, models], sort_keys=True)
        key = hashlib.sha256(payload.encode()).hexdigest()
        parent = os.path.join(BUILD, '.cppcheck-cache')
        os.makedirs(parent, exist_ok=True)
        lock = os.path.join(parent, key + '.lock')
        os.mkdir(lock)  # Do not share a native database with a concurrent run.
        cleanup.callback(os.rmdir, lock)
        directory = os.path.join(parent, key)
        os.makedirs(directory, exist_ok=True)
        return ['--cppcheck-build-dir=' + directory]
    except (OSError, ValueError) as e:
        print(f'lint: cppcheck native cache bypassed: {e}', file=sys.stderr, flush=True)
        return []


def cppcheck_executable(srcs, cleanup):
    executable = resolve('cppcheck')
    if os.name != 'nt' or all(path.isascii() for path in
            [BUILD, *(e['file'] for e in srcs), *(e['directory'] for e in srcs),
             *(arg for e in srcs for arg in e['argv'])]):
        return executable
    # Cppcheck uses narrow file I/O even for UTF-8 compilation databases.
    # Keep the installed tool untouched and preserve its relocatable MSYS2
    # bin/../share/cppcheck layout (including the implicit std.cfg lookup).
    models = os.path.join(os.path.dirname(os.path.dirname(executable)), 'share', 'cppcheck')
    if not os.path.isfile(os.path.join(models, 'cfg', 'std.cfg')):
        raise ValueError('cannot deploy UTF-8 cppcheck: missing share/cppcheck/cfg/std.cfg beside ' + executable)
    directory = cleanup.enter_context(tempfile.TemporaryDirectory(prefix='impulse-cppcheck-utf8-'))
    binary = os.path.join(directory, 'bin', 'cppcheck.exe')
    os.makedirs(os.path.dirname(binary))
    shutil.copy2(executable, binary)
    shutil.copytree(models, os.path.join(directory, 'share', 'cppcheck'))
    with open(binary + '.manifest', 'w', encoding='utf-8') as stream:
        stream.write('''<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
 <assemblyIdentity type="win32" name="ImPulse.Lint.Cppcheck" version="1.0.0.0"/>
 <application xmlns="urn:schemas-microsoft-com:asm.v3"><windowsSettings>
  <activeCodePage xmlns="http://schemas.microsoft.com/SMI/2019/WindowsSettings">UTF-8</activeCodePage>
 </windowsSettings></application>
</assembly>
''')
    return binary


def cppcheck_counts(srcs):
    # Use a filtered native database rather than hand-built compiler flags.
    # Generated moc TUs are excluded consistently from every analyzer.
    # Model Clang's builtin per command: cppcheck 2.19's --project plus a
    # global -D corrupts numeric macro arguments while exploring configurations.
    kept = [{'directory': e['directory'], 'file': e['file'],
             'arguments': e['argv'] + ['-D__has_feature(x)=0']} for e in srcs]
    with tempfile.TemporaryDirectory(prefix='impulse-cppcheck-') as tmp, contextlib.ExitStack() as cleanup:
        db = os.path.join(tmp, 'compile_commands.json')
        with open(db, 'w', encoding='utf-8') as f:
            json.dump(kept, f)
        # Preserve the default configuration search despite per-command -D.
        # Project sanitizer guards also test GCC's macros, covering both arms.
        cmd = [cppcheck_executable(srcs, cleanup), '--project=' + db, '--library=qt,googletest',
               '--max-configs=12',
               '--suppress=missingIncludeSystem', '--enable=warning,performance,portability',
               '--inline-suppr', '--xml', '--xml-version=2']
        # Pinned spdlog's bundled fmt is external, not project analysis scope.
        # Avoid inventing inactive SDK macro configurations (Clang _BitInt etc.).
        # Cppcheck 2.19 also mistakes fmt's back-inserter container reference for
        # a temporary: accessor(it).container points to the caller's container.
        # Suppress that single third-party site, never project/parser errors.
        spdlog = os.path.join(BUILD, '_deps', 'spdlog-src')
        if os.path.isfile(os.path.join(spdlog, 'include', 'spdlog', 'version.h')):
            cmd += ['--config-exclude=' + spdlog,
                    '--suppress=returnTempReference:' + os.path.join(
                        spdlog, 'include', 'spdlog', 'fmt', 'bundled', 'base.h') + ':508']
        qt_model = os.path.join(BUILD, 'cppcheck-qt.cfg')
        if os.path.isfile(qt_model):
            cmd.append('--library=' + qt_model)
        cmd += cppcheck_cache(kept, cmd, os.path.join(tmp, 'cache-probe.cpp'), cleanup)
        stdout, stderr, status = execute(cmd, BUILD)
    report_status('cppcheck', f'{len(srcs)} TUs', status, stdout + stderr)
    if status:
        raise ValueError(f'cppcheck exited {status} — its findings are untrustworthy ({summarize(stdout + stderr)})')
    try:
        xml = ET.fromstring(stderr)
        if xml.tag != 'results' or xml.find('errors') is None:
            raise ValueError('missing results/errors element')
    except (ET.ParseError, ValueError) as e:
        raise ValueError(f'cppcheck produced no complete XML verdict: {e}')
    checked = {os.path.abspath(os.path.join(BUILD, m.group(1)))
               for line in stdout.splitlines()
               if (m := re.match(r'^Checking (.+) \.{3}$', line))}
    expected = {e['file'] for e in srcs}
    REPORT['coverage'].append(dict(tool='cppcheck', expected_sources=len(expected),
                                   completed_sources=len(expected & checked),
                                   expected_configurations=len(srcs)))
    missing = sorted(expected - checked)
    if missing:
        raise ValueError(f'cppcheck did not scan the whole tree; unchecked: {missing[:5]}')
    found = collections.defaultdict(set)
    errors = []
    for error in xml.findall('./errors/error'):
        check = error.get('id')
        severity = error.get('severity')
        if not check or not severity:
            raise ValueError('cppcheck diagnostic lacks id or severity')
        # A zero exit is NOT proof of successful analysis. Parser/preprocessor
        # errors, and safety errors, are never allowed to disappear into debt.
        location = error.find('location')
        if severity == 'error' or check.startswith('internalError'):
            site = '' if location is None else f'{location.get("file", "?")}:{location.get("line", "?")}: '
            errors.append(f'cppcheck error [{check}]: {site}{error.get("msg", "")}')
            continue
        if location is None or not location.get('file') or not location.get('line'):
            raise ValueError(f'cppcheck [{check}] has no attributable location')
        path = os.path.abspath(os.path.join(BUILD, location.attrib['file']))
        if not skipped(path) and check not in FROZEN:
            found[check].add((path, location.attrib['line']))
    if errors:
        raise ValueError('\n    '.join(errors))
    return found


def show(name, found):
    print(f'\n{name}:')
    counts = {}
    for check, sites in sorted(found.items(), key=lambda kv: -len(kv[1])):
        # one header diagnostic repeats in every TU that includes it; what
        # matters is how many places in the tree still need fixing
        print(f'  {len(sites):6d}  {check}')
        if SHOW_SITES:
            for path, line in sorted(sites):
                print(f'          {path}:{line}')
        counts[check] = len(sites)
    return counts

def rel_to_root(path):
    # os.path.relpath cannot cross drives on Windows: the repo lives on one
    # and the scanned tree (or the driver test's temp dir) may live on another,
    # and a cross-drive relpath is a ValueError that would take the whole
    # crash report down instead of naming the TU. A same-drive path shortens;
    # a different drive is already as short as it gets.
    if os.path.splitdrive(path)[0].lower() != os.path.splitdrive(ROOT)[0].lower():
        return path
    return os.path.relpath(path, ROOT)

def database_hash():
    with open(os.path.join(BUILD, 'compile_commands.json'), 'rb') as stream:
        return hashlib.sha256(stream.read()).hexdigest()


def main():
    # Keep redirected diagnostics and non-ASCII source paths readable on Windows.
    sys.stdout.reconfigure(encoding='utf-8', line_buffering=True)
    sys.stderr.reconfigure(encoding='utf-8', line_buffering=True)
    with phase('initialization'):
        ready, target = prepare_database()
        srcs = entries()
        if ARGS.files:
            requested = {os.path.normcase(os.path.realpath(path)) for path in ARGS.files}
            known = {os.path.normcase(os.path.realpath(e['file'])) for e in srcs}
            missing = requested - known
            if missing:
                parser.error('not compilation database sources: ' + ', '.join(sorted(missing)))
            srcs = [e for e in srcs if os.path.normcase(os.path.realpath(e['file'])) in requested]
        elif ARGS.changed:
            known = {os.path.normcase(os.path.realpath(e['file'])) for e in srcs}
            requested = set()
            headers = []
            missing_sources = []
            for relative in git_changed_paths(DEFAULT_CHANGED_BASE):
                absolute = os.path.join(ROOT, relative)
                if skipped(absolute):
                    continue
                normalized = os.path.normcase(os.path.realpath(absolute))
                if normalized in known:
                    requested.add(normalized)
                elif relative.lower().endswith(HEADER_SUFFIXES):
                    headers.append(relative)
                elif relative.lower().endswith(SOURCE_SUFFIXES):
                    missing_sources.append(relative)
            if not requested:
                if headers:
                    parser.error('only headers changed (' + ', '.join(sorted(headers)) +
                                 '); changed-source lint cannot cover them, run the full lint gate')
                if missing_sources:
                    parser.error('changed sources are not in the compilation database: ' +
                                 ', '.join(sorted(missing_sources)) +
                                 '; reconfigure the build or run the full lint gate')
                print('no changed compilation-database sources to lint', flush=True)
                return
            if missing_sources:
                print('note: changed sources outside the compilation database were not analyzed: ' +
                      ', '.join(sorted(missing_sources)), file=sys.stderr, flush=True)
            if headers:
                print('note: changed headers are analyzed only through the selected translation units: ' +
                      ', '.join(sorted(headers)), file=sys.stderr, flush=True)
            srcs = [e for e in srcs if os.path.normcase(os.path.realpath(e['file'])) in requested]
        if not ready:
            build_objects(srcs, target)
        versions = dict(instrument_versions(srcs))
        module = clang_module()
        if module:
            versions['ClazyClangTidy'] = json.dumps(module)
        fp = fingerprint(srcs, versions)
        REPORT.update(scope='selected-sources' if SELECTED else 'complete-database',
                      profile=ARGS.profile, full_analysis_gate=bool(GATE and ARGS.profile == 'full' and not SELECTED),
                      analysis_cache='bypassed' if GATE or ARGS.no_cache else 'cppcheck-native',
                      instrument=fp, configurations=len(srcs), sources=len({e['file'] for e in srcs}),
                      resources=budget(),
                      database_sha256=database_hash())
    print(f'{len(srcs)} translation units, build dir {BUILD}, profile {ARGS.profile}, instrument {fp}')
    if SELECTED:
        print('LOCAL FEEDBACK ONLY: selected sources; headers and other translation units may remain unchecked. '
              'This run cannot certify the lint baseline.')
    now = {}
    # Let the ledger judge analyzer warnings, including the reviewed test noise.
    # The normal build independently enforces compiler warnings as errors.
    if module:
        plugin, checks, _ = module
        selected = ','.join(checks)
        if ARGS.profile == 'review':
            selected = REVIEW_TIDY_CHECKS + ',' + selected
        combined, crashes = scan(srcs, 'clang-combined',
            lambda e: [resolve('clang-tidy'), '--load=' + plugin, '-p', BUILD,
                       '--config-file=' + CONFIG, '--checks=' + selected,
                       '--extra-arg=-Wno-error', '--quiet', e['file']], COMBINED)
        clazy_found = {check: sites for (tool, check), sites in combined.items() if tool == 'clazy'}
        tidy_found = {check: sites for (tool, check), sites in combined.items() if tool == 'clang-tidy'}
        clang_crashes = [('clang-combined', crashes)]
    else:
        clazy_found, clazy_crashes = scan(srcs, 'clazy',
            lambda e: [resolve('clazy-standalone'), '-p', BUILD, '--checks=level0,level1',
                       '--extra-arg=-Wno-error', e['file']], CLAZY)
        tidy_options = ['--checks=' + REVIEW_TIDY_CHECKS] if ARGS.profile == 'review' else []
        tidy_found, tidy_crashes = scan(srcs, 'clang-tidy',
            lambda e: [resolve('clang-tidy'), '-p', BUILD, '--config-file=' + CONFIG,
                       '--extra-arg=-Wno-error', '--quiet', *tidy_options, e['file']], TIDY)
        clang_crashes = [('clazy', clazy_crashes), ('clang-tidy', tidy_crashes)]
    now.update({('clazy', k): v for k, v in show('clazy', clazy_found).items()})
    now.update({('clang-tidy', k): v for k, v in show('clang-tidy', tidy_found).items()})
    with phase('cppcheck', tus=len(srcs), workers=1, invocations=1):
        cppcheck_error = None
        try:
            cppcheck_found = cppcheck_counts(srcs)
        except ValueError as e:
            cppcheck_found, cppcheck_error = {}, str(e)
    now.update({('cppcheck', k): v for k, v in show('cppcheck', cppcheck_found).items()})
    # The ledger is grouped by instrument: an "instrument <sha>" line starts a
    # group and every row after it belongs to that group until the next such
    # line. The fingerprint hashes the machines' absolute paths and tool
    # versions, so two dev boxes can never share one group — and a single
    # shared table made the second box's first recorded row break the first
    # box's gate on INSTRUMENT mismatch alone. Each instrument is judged only
    # by its own group; the others' rows are not this run's business.
    groups = {}
    current = None
    if os.path.exists(BASELINE):
        for line in open(BASELINE, encoding='utf-8'):
            if line.strip() and not line.startswith('#'):
                parts = line.split()
                if parts[0] == 'instrument':
                    current = parts[1]
                    groups.setdefault(current, {})
                    continue
                tool, check, count = parts[0], parts[1], int(parts[2])
                groups.setdefault(current, {})[(tool, check)] = count
    base = selected_findings(groups.get(fp, {}))

    problems = [f'UNFINISHED cppcheck: {cppcheck_error}'] if cppcheck_error else []
    # A crashed tool produced no verdicts for that TU, so its counts are a
    # silence, not a pass. Reported before the count comparison: a crash
    # explains why a family may have shrunk, and a shrunk number is otherwise
    # reported as STALE with no hint that the measurement never happened.
    for tool, crash_list in clang_crashes:
        for path, status, first in sorted(crash_list):
            rel = rel_to_root(path)
            problems.append(f'UNFINISHED {tool}: {rel} exited {status}, '
                            f'so it produced no verdict — {first}')
    if not GATE:
        if problems:
            print('\nanalysis incomplete:')
            for problem in problems:
                print('  ', problem)
            sys.exit(1)
        print('\n(local feedback only; selected sources cannot certify a profile baseline)' if SELECTED else
              '\n(report only; --gate compares this profile against scripts/lint-baseline.txt)')
        return

    for key, n in sorted(now.items()):
        old = base.get(key)
        if n == 0 and old is None:
            continue
        if old is None:
            problems.append(f'NEW     {key[0]} {key[1]}: {n}')
        elif n > old:
            problems.append(f'GREW    {key[0]} {key[1]}: {old} -> {n}')
        elif n < old:
            problems.append(f'STALE   {key[0]} {key[1]}: {old} -> {n}, and a shrunk number is a deliberate edit')
        elif old == 0:
            problems.append(f'ZERO    {key[0]} {key[1]}: delete the line, it pins nothing')
    for key, old in sorted(base.items()):
        if key not in now:
            problems.append(f'GONE    {key[0]} {key[1]}: baseline says {old}, tool reports nothing')

    if not groups:
        problems.append('the baseline records no instrument fingerprint — measure once and '
                        'add "instrument <sha>" deliberately, so count drift can never ride in '
                        'silently on an unnamed instrument change')
    elif None in groups:
        # Every finding must belong to an instrument fingerprint group.
        problems.append('baseline rows sit above any "instrument" line, outside every group '
                        f'— re-verify them and pin them under "instrument {fp}"')
    elif fp not in groups and any(selected_findings(rows) for rows in groups.values()):
        # An instrument whose group is absent runs unprotected when every
        # group is empty (every finding fails as NEW on its own, and a moved
        # TU set is not a gate event) — but with rows elsewhere, "no ledger
        # for me" is itself a gate event: the rows in this file were measured
        # by another instrument, so this run has never been verified against
        # anything. Recording a group is one deliberate line, not a
        # re-baseline.
        problems.append(f'this instrument ({fp}) has no group in the baseline while other '
                        'instruments carry rows — measure once and add "instrument ' + fp +
                        '" deliberately, so an unjudged instrument can never pass by default')
    if problems:
        print('\nbaseline differs:')
        for p in problems:
            print('  ', p)
        sys.exit(1)
    print(f'\nlint baseline holds (profile={ARGS.profile})')

if __name__ == '__main__':
    report_path = os.path.join(BUILD, 'analysis', 'full-report.json' if GATE and ARGS.profile == 'full'
                               else 'feedback-report.json')
    os.makedirs(os.path.dirname(report_path), exist_ok=True)
    def save_report():
        temporary = report_path + '.tmp'
        with open(temporary, 'w', encoding='utf-8') as stream:
            json.dump(REPORT, stream, indent=2)
        os.replace(temporary, report_path)
    save_report()  # Replace any old success before the first tool runs.
    started = time.monotonic()
    try:
        main()
        REPORT['status'] = 'passed'
    except BaseException as error:
        REPORT['status'] = 'interrupted' if isinstance(error, KeyboardInterrupt) else 'failed'
        REPORT['error'] = str(error)
        raise
    finally:
        REPORT['wall_seconds'] = round(time.monotonic() - started, 3)
        save_report()
        print('lint report: ' + report_path, file=sys.stderr, flush=True)
