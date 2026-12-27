#!/usr/bin/env python3
# Check the actual production compiler's include search, not a reconstructed -I
# list. CMAKE_INCLUDE_CURRENT_DIR, for example, adds roots which do not appear
# in TARGET_PROPERTY INCLUDE_DIRECTORIES (the separate layer_roots.py check).
#
# Usage: layer_compile.py <build dir> [configuration]
# Run after configuring/building that tree, with the configured toolchain on
# PATH (the same TEST_ENV as the other tests). No fixture is configured here.
# One handwritten TU per production target/configuration supplies its complete
# compile flags. Only input, output and dependency-writing options are changed.
# The temporary TU lives outside the source/build trees so quoted lookup cannot
# borrow the original source's neighbours. __has_include rejects visibility even
# when an accidentally visible forbidden header would itself fail to compile.
import json
import os
import shlex
import subprocess
import sys
import tempfile

from layer_roots import ALLOWED, FFI, ROOT, key, under


# Light, self-contained headers. No link or moc is needed for syntax checking.
# The animation implementation is cpp-only; the roots manifest guards that
# private directory. If it acquires a header, give it a representative here.
HEADERS = {
    'src/engine_seam': (),
    'src/engine_seam_api': ('engineoperations.h',),
    'src/engine_seam_api/types': ('fileoperationtypes.h',),
    'src/codec_adapter': ('codecimplementation.h',),
    'src/codec_adapter_api': ('codecadapter.h',),
    'src/image_backend': ('components/imageexportjob.h',),
    'src/base': ('scalingfilter.h',),
    'src/engine_access': ('components/directorymanager/enginebridge.h',),
    'src/engine_adapters': ('utils/fileprimitivevalue.h',),
    'src/model': ('sourcecontainers/fsentry.h',),
    'src/widgets_api': ('gui/icropsurface.h',),
    'src/widgets': ('gui/ipendingsurface.h',),
    'src/controllers': ('selectioncontext.h',),
    'src/app': ('proxystyle.h',),
    FFI: ('qimgv_engine.h',),
    'src/animation_decode_api': ('animationdecoder.h',),
    'src/animation_decode': (),
}
SHELL_TOKENS = {'&&', '||', '|', ';', '>', '>>', '<'}
OUTPUT_PAIRS = {'-o', '-MF', '-MT', '-MQ', '-MJ', '--serialize-diagnostics',
                '-serialize-diagnostics', '--dependency-file'}
OUTPUT_FLAGS = {'-c', '-MD', '-MMD', '-MP', '-MG', '-M', '-MM', '-save-temps'}


def absolute(path, directory):
    return os.path.realpath(os.path.join(directory, path))


def split_windows(text):
    """CRT quoting: keep native backslashes, including escaped quoted -D values."""
    out, i = [], 0
    while i < len(text):
        while i < len(text) and text[i] in ' \t\r\n':
            i += 1
        if i == len(text):
            break
        value, quoted = [], False
        while i < len(text) and (quoted or text[i] not in ' \t\r\n'):
            if text[i] == '\\':
                start = i
                while i < len(text) and text[i] == '\\':
                    i += 1
                count = i - start
                if i == len(text) or text[i] != '"':
                    value.extend('\\' * count)
                    continue
                value.extend('\\' * (count // 2))
                if count % 2:
                    value.append('"')
                    i += 1
                    continue
            if text[i] == '"':
                if quoted and i + 1 < len(text) and text[i + 1] == '"':
                    value.append('"')
                    i += 2
                    continue
                quoted = not quoted
            else:
                value.append(text[i])
            i += 1
        if quoted:
            raise ValueError('unclosed quote in Windows compile command')
        out.append(''.join(value))
    return out


def expand_response(argv, directory, windows_rsp=False, stack=()):
    out = []
    for arg in argv:
        if not arg.startswith('@'):
            out.append(arg)
            continue
        path = absolute(arg[1:], directory)
        if path in stack or len(stack) >= 8:
            raise ValueError(f'recursive response file: {path}')
        with open(path, 'rb') as stream:
            raw = stream.read()
        text = raw.decode('utf-16' if raw.startswith((b'\xff\xfe', b'\xfe\xff')) else 'utf-8-sig')
        # GCC-compatible clang/g++ response files use GNU quoting, including on
        # Windows. clang's explicit --rsp-quoting=windows overrides that default.
        words = split_windows(text) if windows_rsp else shlex.split(text, posix=True)
        out.extend(expand_response(words, directory, windows_rsp, stack + (path,)))
    return out


def command_argv(entry, directory):
    if 'arguments' in entry:
        argv = entry['arguments']
        if not isinstance(argv, list) or not all(isinstance(arg, str) for arg in argv):
            raise ValueError('compile database arguments must be a string array')
    else:
        text = entry['command']
        argv = split_windows(text) if os.name == 'nt' else shlex.split(text, posix=True)
    if not argv or any(arg in SHELL_TOKENS for arg in argv):
        raise ValueError('empty command or shell command in compile database')
    if any(os.path.basename(arg).lower() in {'cl', 'cl.exe', 'clang-cl', 'clang-cl.exe'} or
           arg == '--driver-mode=cl' for arg in argv):
        raise ValueError('cl/clang-cl is unsupported; use the supported msys2 clang64 toolchain')
    return expand_response(argv, directory, '--rsp-quoting=windows' in argv)


def syntax_command(argv, source, directory):
    kept, inputs, i = [], 0, 0
    while i < len(argv):
        arg = argv[i]
        if arg in OUTPUT_PAIRS:
            if i + 1 == len(argv):
                raise ValueError(f'missing argument after {arg}')
            i += 2
            continue
        if arg in OUTPUT_FLAGS or arg.startswith(('-save-temps=', '-Wp,-MD,', '-Wp,-MMD,')):
            i += 1
            continue
        if any(arg.startswith(flag) and arg != flag for flag in ('-o', '-MF', '-MT', '-MQ', '-MJ')):
            i += 1
            continue
        if arg.startswith(('--serialize-diagnostics=', '--dependency-file=')):
            i += 1
            continue
        if arg == '--' or arg in {'-E', '-S', '-emit-llvm', '-cc1'}:
            raise ValueError(f'unsupported compile mode {arg}')
        if i and not arg.startswith('-') and key(absolute(arg, directory)) == key(source):
            inputs += 1
        else:
            kept.append(arg)
        i += 1
    if inputs != 1 or '-c' not in argv:
        raise ValueError(f'expected one -c input matching {source}, found {inputs}')
    return kept + ['-fsyntax-only', '-x', 'c++']


def object_output(entry, argv, directory):
    output = entry.get('output')
    if output is None:
        outputs = [argv[i + 1] for i, arg in enumerate(argv[:-1]) if arg == '-o']
        outputs += [arg[2:] for arg in argv if arg.startswith('-o') and len(arg) > 2]
        if len(outputs) != 1:
            raise ValueError('compile database entry needs one object output')
        output = outputs[0]
    return absolute(output, directory)


def representatives(database, build, configuration):
    """Accept only this checkout's handwritten source and this build's object."""
    found = {layer: {} for layer in ALLOWED}
    providers = {}
    imports = []
    for entry in database:
        directory = absolute(entry['directory'], build)
        source = absolute(entry['file'], directory)
        layer = next((name for name in ALLOWED
                      if (name == 'exe' and key(source) == key(os.path.join(ROOT, 'src/main.cpp'))) or
                      (name != 'exe' and under(source, os.path.join(ROOT, 'src', name)) is not None)), None)
        if layer is None or not source.lower().endswith(('.cpp', '.cc', '.cxx')):
            continue
        if key(directory) != key(build) and under(directory, build) is None:
            continue
        argv = command_argv(entry, directory)
        target = 'qimgv' if layer == 'exe' else 'qimgv_' + layer
        output = object_output(entry, argv, directory)
        relative = under(output, os.path.join(build, 'src', 'CMakeFiles', target + '.dir'))
        source_relative = under(source, os.path.join(ROOT, 'src'))
        if relative is None:
            continue
        suffixes = (source_relative + '.o', source_relative + '.obj')
        config = None
        for suffix in suffixes:
            if relative == suffix:
                config = ''
            elif relative.endswith('/' + suffix):
                prefix = relative[:-(len(suffix) + 1)]
                if '/' not in prefix:
                    config = prefix
        # A single-config generator has no configuration component in its
        # object paths even when CTest passes $<CONFIG> as e.g. RelWithDebInfo.
        if config is None or (configuration and config and key(config) != key(configuration)):
            continue
        # Include roots cannot constrain named imports. Read the compiler's
        # P1689 records for active module maps, including implicit imports
        # from implementation units. Ignore stale files from earlier builds.
        if '.modmap' in entry.get('command', '') or any(
                arg.endswith('.modmap') for arg in entry.get('arguments', [])):
            with open(output + '.ddi', encoding='utf-8') as stream:
                for rule in json.load(stream)['rules']:
                    for item in rule.get('provides', []):
                        providers[item['logical-name']] = 'src/' + layer
                    for item in rule.get('requires', []):
                        imports.append((layer, source_relative, item['logical-name'], bool(rule.get('provides'))))
        candidate = (source, directory, syntax_command(argv, source, directory))
        previous = found[layer].get(config)
        if previous is None or key(source) < key(previous[0]):
            found[layer][config] = candidate
    configs = {config for candidates in found.values() for config in candidates}
    if not configs:
        raise ValueError('no production commands for this checkout/configuration; reconfigure with '
                         'Ninja/Makefiles and CMAKE_EXPORT_COMPILE_COMMANDS=ON (unity is unsupported)')
    missing = [f'{layer}/{config or "single-config"}' for layer, candidates in found.items()
               for config in sorted(configs) if config not in candidates]
    if missing:
        raise ValueError('missing production target/configuration commands: ' + ', '.join(missing))
    if not imports:
        raise ValueError('no production module imports in the configured build')
    for layer, source, name, interface in imports:
        if providers.get(name) not in ALLOWED[layer]:
            raise ValueError(f'{source} imports {name} from forbidden or missing layer: {providers.get(name)}')
        # P1689 records a dependency but does not distinguish export import.
        # A public interface can only depend on layers visible to every client.
        # Private implementation units keep the owning target's full access.
        if interface:
            for client, roots in ALLOWED.items():
                if 'src/' + layer in roots and providers[name] not in roots:
                    raise ValueError(f'{source} could re-export {name} to forbidden layer {client}')
    print(f'module direction OK: {len(providers)} modules, {len(imports)} production imports')
    return [(layer, config, *found[layer][config]) for layer in sorted(found) for config in sorted(configs)]


def probe_headers():
    roots = set().union(*ALLOWED.values())
    missing = roots - HEADERS.keys()
    if missing:
        raise ValueError('new include roots need representative headers: ' + ', '.join(sorted(missing)))
    headers = {root: list(HEADERS[root]) for root in roots}
    headers['src/base'].append('settings.h')
    headers['src/model'].append('components/loadpolicycapture.h')
    animation_types = 'animation/animationtypes.h'
    if os.path.isfile(os.path.join(ROOT, 'src/base', animation_types)):
        headers['src/base'].append(animation_types)
    for root, names in headers.items():
        if not names:
            for _, _, files in os.walk(os.path.join(ROOT, root)):
                if any(name.endswith(('.h', '.hpp', '.hh', '.hxx')) for name in files):
                    raise ValueError(f'{root} acquired a header; add a representative to HEADERS')
        for name in names:
            if not os.path.isfile(os.path.join(ROOT, root, name)):
                raise ValueError(f'missing representative header {root}/{name}')
    return headers


def probe_text(layer, headers):
    positive, negative = set(), set()
    for root, names in headers.items():
        for name in names:
            if root in ALLOWED[layer]:
                positive.add(name)
            else:
                negative.add(name)
            # Even an allowed bare name must not become reachable through src/
            # or the repository root. This catches shared -I src in app/exe too.
            negative.add(root + '/' + name)
            if root.startswith('src/'):
                negative.add(root[4:] + '/' + name)
    if positive & negative:
        raise ValueError(f'ambiguous representative header names for {layer}: {positive & negative}')
    # Use the production language mode too, not a separately supplied -std flag.
    lines = ['static_assert(__cplusplus >= 202002L, "QIMGV_REQUIRES_CXX20");',
             '#if !defined(__has_include)', '#error QIMGV_LAYER_NEEDS_HAS_INCLUDE', '#endif']
    if layer == 'image_backend':
        negative.update(('QWidget', 'QApplication'))
    if layer == 'engine_adapters':
        negative.update(('QWidget', 'QApplication', 'settings.h', 'components/directorymanager/enginebridge.h'))
    for name in sorted(positive):
        lines.append(f'#include <{name}>')
    for name in sorted(negative):
        lines.extend((f'#if __has_include("{name}")',
                      f'#error QIMGV_LAYER_FORBIDDEN {name}', '#endif'))
    return '\n'.join(lines) + '\n'


def self_check():
    # Exercise Windows escaping on Linux too: spaces, native slashes, embedded
    # definition quotes and trailing slashes must survive subprocess round trips.
    words = ['C:\\Program Files\\LLVM\\bin\\clang++.exe', '-DNAME="a b"',
             '-IC:\\Qt\\include', 'C:\\with space\\', '', 'a\\\\"b']
    if split_windows(subprocess.list2cmdline(words)) != words:
        raise ValueError('self-check: Windows command quoting changed arguments')
    directory = os.path.realpath(os.getcwd())
    source = os.path.join(directory, 'layer-self-check.cpp')
    include = os.path.join(directory, 'base')
    argv = ['c++', '-std=c++20', '-DFLAG="value"', '-I', include, '-MD', '-MF', 'a.d',
            '-o', 'a.o', '-c', source]
    expected = ['c++', '-std=c++20', '-DFLAG="value"', '-I', include, '-fsyntax-only', '-x', 'c++']
    if syntax_command(argv, source, directory) != expected:
        raise ValueError('self-check: syntax command changed semantic flags or kept output flags')


def compile_probe(argv, directory, path):
    try:
        return subprocess.run(argv + [path], cwd=directory, capture_output=True, text=True,
                              encoding='utf-8', errors='replace', timeout=60)
    except (OSError, subprocess.TimeoutExpired) as error:
        raise ValueError(f'cannot run production compiler: {error}') from error


def main():
    if len(sys.argv) not in (2, 3):
        print('usage: layer_compile.py <build dir> [configuration]')
        return 2
    build = os.path.realpath(sys.argv[1])
    configuration = sys.argv[2] if len(sys.argv) == 3 else ''
    try:
        self_check()
        with open(os.path.join(build, 'CMakeCache.txt'), encoding='utf-8') as stream:
            homes = [line.rstrip('\r\n').split('=', 1)[1] for line in stream
                     if line.startswith('CMAKE_HOME_DIRECTORY:INTERNAL=')]
        if len(homes) != 1 or key(absolute(homes[0], build)) != key(os.path.realpath(ROOT)):
            raise ValueError('build cache does not belong to this checkout; external fixtures are invalid')
        with open(os.path.join(build, 'compile_commands.json'), encoding='utf-8') as stream:
            database = json.load(stream)
        if not isinstance(database, list):
            raise ValueError('compile database must be a JSON array')
        selected = representatives(database, build, configuration)
        headers = probe_headers()
        failures = []
        with tempfile.TemporaryDirectory(prefix='qimgv-layer-') as temporary:
            path = os.path.join(temporary, 'probe.cpp')
            for layer, config, source, directory, argv in selected:
                label = f'{layer}/{config or "single-config"}'
                with open(path, 'w', encoding='utf-8') as stream:
                    stream.write('#error QIMGV_LAYER_COMPILER_MUST_FAIL\n')
                control = compile_probe(argv, directory, path)
                if control.returncode == 0 or 'QIMGV_LAYER_COMPILER_MUST_FAIL' not in control.stderr:
                    failures.append(f'{label}: compiler did not reject the control TU\n{control.stderr}')
                    continue
                with open(path, 'w', encoding='utf-8') as stream:
                    stream.write(probe_text(layer, headers))
                result = compile_probe(argv, directory, path)
                if result.returncode:
                    failures.append(f'{label} (flags from {source}):\n{result.stderr}')
        if failures:
            print('layer compile violations:\n' + '\n'.join(failures))
            return 1
        print(f'layer compile OK: {len(selected)} production target/configuration probes')
        return 0
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(f'layer compile: cannot run: {error}')
        return 1


if __name__ == '__main__':
    sys.exit(main())
