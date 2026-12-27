#!/usr/bin/env python3
"""Exercise production flags: lock diagnostics and Qt assert macro recognition."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
from layer_compile import ROOT, absolute, command_argv, syntax_command, compile_probe
from assert_contract import analyze, check

build = os.path.realpath(sys.argv[1])
with open(os.path.join(build, 'compile_commands.json'), encoding='utf-8') as stream:
    database = json.load(stream)


def command(ending):
    for entry in database:
        directory = absolute(entry['directory'], build)
        source = absolute(entry['file'], directory)
        if source.replace('\\', '/').endswith(ending):
            argv = syntax_command(command_argv(entry, directory), source, directory)
            return argv, directory
    raise RuntimeError('missing production command: ' + ending)


def require(condition, message, output=''):
    if not condition:
        raise RuntimeError(message + '\n' + output)


with tempfile.TemporaryDirectory(prefix='impulse-boundary-') as temporary:
    path = os.path.join(temporary, 'probe.cpp')
    # A legal base dependency must still hide the input implementations'
    # shared vocabulary. Compile both lookups with a real widget's module map.
    argv, directory = command('/widgets/gui/customwidgets/keysequenceedit.cpp')
    for name, public in [('nativeKeyNames', True), ('modifierNames', False)]:
        with open(path, 'w', encoding='utf-8') as stream:
            stream.write(f'import impulse.input;\nauto lookup = &{name};\n')
        result = compile_probe(argv, directory, path)
        output = result.stdout + result.stderr
        require((result.returncode == 0) == public and (public or name in output),
                'input module visibility: ' + name, output)

    argv, directory = command('/image_backend/components/workerpool/workerpool.cpp')
    version = subprocess.run([argv[0], '--version'], capture_output=True, text=True, encoding='utf-8', errors='replace', check=True).stdout
    if 'clang' in version.lower():
        argv += ['-Wthread-safety', '-Werror=thread-safety']
        worker_source = next(absolute(entry['file'], absolute(entry['directory'], build))
                             for entry in database if entry['file'].replace('\\', '/').endswith(
                                 '/image_backend/components/workerpool/workerpool.cpp'))
        result = compile_probe(argv, directory, worker_source)
        require(result.returncode == 0, 'real WorkerPool thread-safety diagnostics',
                result.stdout + result.stderr)
        preamble = '''#include "components/workerpool/poolmutex.h"
struct State {
    PoolMutex mutex;
    int value POOL_GUARDED_BY(mutex) = 0;
    void increment() POOL_REQUIRES(mutex) { ++value; }
'''
        cases = [
            ('held', 'void access() { PoolLock lock(mutex); increment(); lock.unlock(); lock.lock(); ++value; }', True),
            ('missing', 'void access() { ++value; }', False),
            ('required', 'void access() { increment(); }', False),
            ('released', 'void access() { PoolLock lock(mutex); lock.unlock(); ++value; lock.lock(); }', False),
            ('wait', 'void access(std::condition_variable_any &cv) { PoolLock lock(mutex); lock.wait(cv); ++value; }', True),
        ]
        for name, body, passes in cases:
            with open(path, 'w', encoding='utf-8') as stream:
                stream.write(preamble + body + '\n};\n')
            result = compile_probe(argv, directory, path)
            output = result.stdout + result.stderr
            require((result.returncode == 0) == passes, 'lock probe: ' + name, output)
            if not passes:
                require('-Wthread-safety' in output, 'missing capability diagnostic: ' + name, output)
        # Inspect the real registry annotations as well as the lock wrapper.
        # Access-control relaxation is confined to this negative compile probe.
        for held in (True, False):
            with open(path, 'w', encoding='utf-8') as stream:
                stream.write('#include "components/workerpool/workerpool.h"\n'
                             'void probe(WorkerPool &pool) {\n' +
                             ('PoolLock lock(pool.m_mutex);\n' if held else '') +
                             'pool.m_tasks.clear(); pool.m_retiring.clear(); '
                             'pool.m_unobserved.clear(); pool.m_stopping = true;\n}\n')
            result = compile_probe(argv + ['-fno-access-control'], directory, path)
            output = result.stdout + result.stderr
            require((result.returncode == 0) == held, 'real WorkerPool field contract', output)
            if not held:
                for field in ('m_tasks', 'm_retiring', 'm_unobserved', 'm_stopping'):
                    require(field in output, 'unguarded real field was not diagnosed: ' + field, output)
        print('capability positive/negative/wait/unlock probes passed')
    else:
        print('capability probes not applicable to GCC; Clang CI runs the diagnostic contract')

    seam_argv, seam_directory = command('/engine_seam/engineoperations.cpp')
    require('-fno-exceptions' in seam_argv, 'production seam lost -fno-exceptions')
    seam_preamble = '#include "engineoperations.h"\n'
    seam_cases = [
        ('values', 'void probe() { const auto status = EngineSeam::pngText("missing", '
         '{+[](void *, EngineSeam::Bytes, EngineSeam::Bytes) noexcept {}, nullptr}); (void)status; }', True),
        ('qt-bypass', '#include <QString>\n', False),
        ('removed-copy-selector', 'auto operation = EngineSeam::TransferOperation::LegacyCopyToDirectory;', False),
        ('removed-move-selector', 'auto operation = EngineSeam::TransferOperation::LegacyCopyRemoveMove;', False),
        ('throw', 'void probe() { throw 1; }', False),
        ('catch', 'void probe() { try {} catch(...) {} }', False),
        ('throwing-sink', 'void probe() { (void)EngineSeam::pngText("missing", '
         '{+[](void *, EngineSeam::Bytes, EngineSeam::Bytes) {}, nullptr}); }', False),
        ('split-sink-context', 'void probe() { (void)EngineSeam::pngText("missing", '
         '+[](void *, EngineSeam::Bytes, EngineSeam::Bytes) noexcept {}, nullptr); }', False),
    ]
    for name, body, passes in seam_cases:
        with open(path, 'w', encoding='utf-8') as stream:
            stream.write(seam_preamble + body + '\n')
        result = compile_probe(seam_argv, seam_directory, path)
        require((result.returncode == 0) == passes, 'no-EH seam probe: ' + name,
                result.stdout + result.stderr)
    # The actual target must compile too; probes alone would miss a regression
    # in the production implementation or its active dependencies.
    source = os.path.join(ROOT, 'src/engine_seam/engineoperations.cpp')
    result = compile_probe(seam_argv, seam_directory, source)
    require(result.returncode == 0, 'real no-EH seam', result.stdout + result.stderr)
    print('production no-EH flag, real source, values, throw/catch and callback type contracts passed')

    tidy = shutil.which('clang-tidy')
    require(tidy is not None, 'clang-tidy required for assert contract')
    argv, directory = command('/base/settings.cpp')
    flags = argv[1:-3]
    # Same adapter as the production pass. The header is selected through a
    # macro include, so compiler preprocessing (not a handwritten walk) owns it.
    # Use the owned-header shape matched by the real tidy HeaderFilterRegex;
    # otherwise tidy suppresses the very header diagnostic this probe tests.
    header_directory = os.path.join(temporary, 'src')
    os.mkdir(header_directory)
    header = os.path.join(header_directory, 'assertions.h')
    flags += ['-I' + header_directory, '-DASSERT_HEADER="assertions.h"']
    for expression, passes in [('value != 0', True), ('++value', False)]:
        with open(header, 'w', encoding='utf-8') as stream:
            stream.write('#include <QtGlobal>\n'
                         '#if ASSERT_CONTEXT\n'
                         f'inline void probe(int value) {{ Q_ASSERT({expression}); }}\n'
                         '#else\n'
                         f'inline void probe(int value) {{ Q_ASSERT_X({expression}, "context", "reason"); }}\n'
                         '#endif\n')
        with open(path, 'w', encoding='utf-8') as stream:
            stream.write('#include ASSERT_HEADER\n')
        for context in (0, 1):
            result = analyze(tidy, path, flags + ['-DASSERT_CONTEXT=' + str(context)], directory)
            output = result.stdout + result.stderr
            require((result.returncode == 0) == passes, 'Qt assertion header/configuration probe', output)
            if not passes:
                require('[bugprone-assert-side-effect' in output, 'missing standard tidy diagnostic', output)
    with open(path, 'w', encoding='utf-8') as stream:
        stream.write('void noAssertions() {}\n')
    result = analyze(tidy, path, flags, directory)
    require(result.returncode == 0, 'assertion-free TU rejected', result.stdout + result.stderr)
    print('Qt macros: pure conditions pass, mutations fail in both header configurations; '
          'macro include and assertion-free TU pass')

# The standard rule ignores Qt's disabled Release assertions: enable them for
# this analysis pass on every production entry, with Clang resolving headers.
check(build)

# Exercise the optional metadata adapter with Exiv2 disabled.
ending = '/codec_adapter/metadata.cpp'
argv, directory = command(ending)
source = next(absolute(entry['file'], absolute(entry['directory'], build))
              for entry in database if entry['file'].replace('\\', '/').endswith(ending))
result = compile_probe(argv + ['-UUSE_EXIV2'], directory, source)
require(result.returncode == 0, 'disabled codec configuration failed', result.stdout + result.stderr)
print('disabled Exiv2 branch compiles with production flags')
