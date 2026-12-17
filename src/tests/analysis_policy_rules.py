#!/usr/bin/env python3
# Cheap contracts for full CI analysis and native local incremental feedback.
# Workflow checks intentionally read the few fixed mappings this policy owns;
# a general YAML parser is not a prerequisite for the normal Python rule suite.
import json, os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
failures = []


def check(condition, message):
    if not condition:
        failures.append(message)


def read(relative):
    with open(os.path.join(ROOT, relative), encoding='utf-8') as source:
        return source.read()


def block(text, key, indent):
    lines = text.splitlines()
    prefix = ' ' * indent + key + ':'
    for start, line in enumerate(lines):
        if line.startswith(prefix):
            end = start + 1
            while end < len(lines):
                candidate = lines[end]
                if candidate.strip() and not candidate.lstrip().startswith('#') and len(candidate) - len(candidate.lstrip()) <= indent:
                    break
                end += 1
            return '\n'.join(lines[start:end])
    check(False, f'missing policy mapping: {key}')
    return ''


def step(text, name):
    match = re.search(rf'^      - name: {re.escape(name)}\n(.*?)(?=^      - |\Z)', text, re.M | re.S)
    check(match is not None, f'missing CI step: {name}')
    return match[1] if match else ''


presets = json.loads(read('CMakePresets.json'))
configure = {preset['name']: preset for preset in presets['configurePresets']}


def settings(name):
    preset = configure[name]
    parents = preset.get('inherits', [])
    if isinstance(parents, str):
        parents = [parents]
    result = {}
    # CMake gives the first parent precedence over later parents.
    for parent in reversed(parents):
        result.update(settings(parent))
    result.update(preset.get('cacheVariables', {}))
    return result


for name in ('linux', 'windows-clang64', 'dev-linux', 'dev-windows-clang64',
             'asan', 'coverage', 'appimage', 'miri', 'fuzz', 'windows-asan'):
    selected = settings(name)
    check(selected.get('LINT_TESTS') == 'OFF', f'{name}: local checks must not scan the whole tree')
    check(selected.get('LINT_PROFILE') == 'full', f'{name}: opting in must select the full analysis profile')
    tidy = selected.get('CMAKE_CXX_CLANG_TIDY', '')
    if name.startswith('dev-'):
        check(selected.get('QIMGV_INCREMENTAL_ANALYSIS') == 'ON'
              and configure[name].get('cacheVariables', {}).get('CMAKE_CXX_CLANG_TIDY') == '',
              f'{name}: CMake must own complete incremental checks and clear obsolete cached tidy commands')
        check(configure[name].get('binaryDir', configure['project']['binaryDir'])
              == '${sourceDir}/build/${presetName}',
              f'{name}: incremental analysis needs its own build tree')
    else:
        check(not tidy and selected.get('QIMGV_INCREMENTAL_ANALYSIS', 'OFF') == 'OFF',
              f'{name}: normal and diagnostic builds must not run incremental tidy')
builds = {preset['name']: preset for preset in presets['buildPresets']}
for platform in ('linux', 'windows-clang64'):
    gate = builds['check-' + platform]
    check(gate.get('configurePreset') == platform and gate.get('targets') == ['check'],
          f'{platform}: the shared gate must retain the complete check target')
    tests = next(preset for preset in presets['testPresets'] if preset['name'] == platform)
    check('filter' not in tests, f'{platform}: the shared test preset must not filter functional suites')

cmake = read('CMakeLists.txt')
check('-Werror;-Wold-style-cast;-Wsuggest-override' in cmake,
      'the normal C++ build must enforce the compiler warnings retired from lint')
check('scripts/analysis_full.py' in cmake and 'LINT_TESTS AND NOT LINT_PROFILE STREQUAL "full"' in cmake,
      'CTest must use the fixed full entry and reject review gates')
check('NOT LINT_PROFILE MATCHES "^(review|full)$"' in cmake,
      'unknown CMake analyzer profiles must fail during configuration')
check('set(LINT_PROFILE "full" CACHE STRING' in cmake,
      'explicit whole-tree opt-in must default to every configured analysis rule')
check('include(cmake/StaticAnalysis.cmake)' in cmake
      and cmake.index('include(cmake/StaticAnalysis.cmake)') < cmake.index('add_subdirectory(src)'),
      'incremental analysis must be configured before production targets are created')
analysis = read('cmake/StaticAnalysis.cmake')
check('option(QIMGV_INCREMENTAL_ANALYSIS ' in analysis and re.search(
    r'option\(QIMGV_INCREMENTAL_ANALYSIS\s+"[^"]*"\s+OFF\)', analysis) is not None,
      'native incremental analysis must be an explicit local opt-in')
check('scripts/clang_bundle.py' in analysis and 'execute_process(' in analysis
      and '--clazy "${QIMGV_CLAZY_STANDALONE}"' in analysis
      and '--tidy "${QIMGV_CLANG_TIDY}" --plugin "${QIMGV_CLAZY_TIDY_PLUGIN}"' in analysis
      and 'if(_bundle_status EQUAL 0)' in analysis and 'message(FATAL_ERROR' in analysis,
      'native analysis must verify the canonical Clazy level0/1 checks before combining frontends')
check('CMAKE_CXX_COMPILER_ID STREQUAL "Clang"' in analysis
      and 'NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC"' in analysis
      and '-Xclang -plugin-arg-clazy -Xclang level0,level1' in analysis
      and 'NOT _plugin_error MATCHES "clazy-overridden-signal"' in analysis
      and 'Compiler plugin probe failed:' in analysis,
      'the compiler-plugin fallback must require compatible Clang and a real Qt finding, never drop Clazy')
check('CLAZY_NO_WERROR=1' in analysis and 'CMAKE_CXX_COMPILER_LAUNCHER' in analysis
      and 'TARGET_DIRECTORY "${_target}" SKIP_LINTING' in analysis
      and 'TARGET_DIRECTORY "${_target}" GENERATED' in analysis
      and 'cmake_language(DEFER CALL _qimgv_enable_clazy_sources' in analysis
      and 'NOT _skip AND NOT _generated AND NOT _enabled' in analysis,
      'compiler-plugin feedback must preserve compiler errors and exclude skipped/generated sources without duplicate flags')
check(re.search(r'set\(CMAKE_CXX_CLANG_TIDY\s+"\$\{QIMGV_CLANG_TIDY\};'
                r'--load=\$\{QIMGV_CLAZY_TIDY_PLUGIN\};'
                r'--config-file=\$\{CMAKE_SOURCE_DIR\}/\.clang-tidy;'
                r'--checks=\$\{_clazy_checks\};--extra-arg=-Wno-error;--quiet"\)', analysis) is not None
      and '-*,readability-identifier-naming' not in analysis,
      'native incremental tidy must append all Clazy checks to the complete shared configuration')
check('file(SHA256 "${_real_input}" _hash)' in analysis
      and 'CMAKE_CONFIGURE_DEPENDS' in analysis and 'CMAKE_CXX_CLANG_TIDY_EXPORT_FIXES_DIR' in analysis,
      'native dependency commands and reports must follow changes in policy, tools and module contents')
functional = re.search(r'add_custom_target\(check\s+(.*?)\n\s*USES_TERMINAL VERBATIM\)',
                       read('src/tests/CMakeLists.txt'), re.S)
check(functional is not None and 'DEPENDS ${CPP_TEST_TARGETS} qimgv' in functional[1]
      and 'scripts/run_ctest.py' in functional[1]
      and '--no-tests=error' in read('scripts/run_ctest.py')
      and not re.search(r'(?:^|\s)-(?:R|E|L|LE)(?:\s|$)', functional[1]),
      'check must build and execute ordinary functional suites without analyzer-only filters')

ci = read('.github/workflows/ci.yml')
windows_ci = read('.github/workflows/windows-ci.yml')
trigger = block(ci, 'on', 0)
for event in ('pull_request', 'workflow_dispatch', 'schedule'):
    check(re.search(rf'^  {event}:', trigger, re.M) is not None, f'CI must retain its {event} trigger')
check('tags: ["v*"]' in trigger and re.search(r'^\s+- cron:', trigger, re.M) is not None,
      'release tags and a scheduled run must reach the full gate')
linux = block(ci, 'build-test', 2)
caller = block(ci, 'windows', 2)
windows = block(windows_ci, 'windows-clang64', 2)
check('uses: ./.github/workflows/windows-ci.yml' in caller
      and not re.search(r'^    if:', caller, re.M),
      'every main CI trigger must reach the reusable Windows gate')
check('full-analysis' not in caller + windows_ci,
      'Windows must not expose or receive an input that weakens full CI analysis')
for trigger_name in ('workflow_call', 'workflow_dispatch'):
    selected = block(windows_ci, trigger_name, 2)
    check(not re.search(r'^\s+inputs:', selected, re.M),
          f'Windows {trigger_name} must use the same unconditional full gate')
for platform, job in (('linux', linux), ('windows-clang64', windows)):
    check(re.search(r'^      LINT_PROFILE:\s*full\s*$', block(job, 'env', 4), re.M) is not None,
          f'{platform}: every CI trigger must use the fixed full analysis profile')
    configure_step = step(job, 'configure')
    gate = step(job, 'build, suites and gates')
    check('cmake --preset ' + platform in configure_step and '-DLINT_TESTS=ON' in configure_step
          and '"-DLINT_PROFILE=$LINT_PROFILE"' in configure_step,
          f'{platform}: CI must explicitly enable the selected whole-tree analyzer gate')
    check(gate.strip() == 'run: python3 scripts/checks.py check ' + platform and not re.search(r'^\s*if:', gate, re.M)
          and not re.search(r'^    if:', job, re.M),
          f'{platform}: every PR must retain the unconditional complete functional gate')
release = block(ci, 'release', 2)
needs = re.search(r'^    needs: \[(.*?)\]', release, re.M)
check(needs is not None and {'build-test', 'windows'} <= {name.strip() for name in needs[1].split(',')},
      'release publication must wait for both platforms full analysis and functional gates')

entry = read('scripts/analysis_full.py')
check("'--profile', 'full', '--gate', '--no-cache', '--show-sites'" in entry
      and "parser.add_argument('build_dir')" in entry
      and 'Path(os.path.abspath(args.build_dir))' in entry
      and 'Path(args.build_dir).resolve()' not in entry
      and '--files' not in entry and "parser.add_argument('--" not in entry,
      'formal entry must preserve build path aliases and fix full/no-cache/all-source semantics')
resources = read('cmake/CheckResources.cmake')
check('scripts/check_resources.py' in resources and 'CMAKE_JOB_POOL_COMPILE' in resources
      and 'CMAKE_AUTOGEN_PARALLEL 1' in resources,
      'native feedback must share the process budget, including autogen')
check('RUN_SERIAL TRUE RESOURCE_LOCK qimgv_heavy' in cmake
      and 'set(_heavy_checks ENGINE_RUST RUST_CLIPPY)' in cmake
      and 'set_tests_properties(LAYER_COMPILE ANALYSIS_DRIVER ANALYSIS_CLANG_BUNDLE ANALYSIS_CPPCHECK_CACHE' in read('src/tests/CMakeLists.txt')
      and 'list(APPEND _heavy_checks LINT)' in cmake
      and 'list(APPEND _heavy_checks MIRI)' in cmake,
      'all analyzer/Cargo heavy tests must retain the exclusive boundary')
check('scripts/native_analysis.py' in analysis and 'list(PREPEND CMAKE_CXX_CLANG_TIDY' in analysis,
      'native analysis must record its actual invocation scope')
check('if(QIMGV_INCREMENTAL_ANALYSIS)\n    add_custom_target(feedback' in cmake
      and "'feedback' if args.mode == 'feedback' else 'check'" in read('scripts/checks.py'),
      'feedback must fail if the preset does not actually enable native analysis')
check('corrosion_set_env_vars(qimgv_engine_ffi CARGO_BUILD_JOBS=1)' in cmake,
      'nested Cargo builds must not take the native build budget again')

for failure in failures:
    print('FAIL', failure)
print(f'analysis policy rules: {len(failures)} failure(s)')
sys.exit(bool(failures))
