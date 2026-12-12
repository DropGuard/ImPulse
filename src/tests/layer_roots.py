#!/usr/bin/env python3
# Include direction between the layers, checked as a table.
#
# Each layer is a directory under src/ and each directory is an include root
# (src/CMakeLists.txt). A file finds a project header only through the roots
# its layer compiles with, or next to itself (the quoted-include lookup, which
# stays inside the file's own layer). So which headers a layer can see is
# decided by its effective include search. CMake's target properties record the
# explicit/transitive roots at generate time; src/tests/CMakeLists.txt writes
# $<TARGET_PROPERTY:...,INCLUDE_DIRECTORIES>, and this script compares it with
# ALLOWED below. Generator-injected roots such as CMAKE_INCLUDE_CURRENT_DIR do
# not appear in that property: layer_compile.py also checks the real production
# compile commands with legal includes and forbidden-header visibility probes.
#
# Together they guard the roots through which the compiler enforces direction
# on every include chain. This table is what a reviewer reads and what a new
# link has to change. The ways around the roots are spellings: "../", an
# absolute path, a macro. architecture_rules.py (R20) refuses those.
#
# Directories under the build dir (each target's autogen include dir) and
# outside the repository (Qt, system) are not the project's layering and are
# ignored. Every other directory in the repository must be in the table.
#
# Usage: layer_roots.py <roots file> <build dir>
import os, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

FFI = 'engine/qimgv-engine-ffi/include'
# Layer -> the repository directories it compiles against. The stack, plus the
# narrowings src/CMakeLists.txt explains: the widget tree does not see
# engine_access (R1), the controllers see widgets_api but neither widgets nor
# app (R17), and only the engine bridge/adapter targets see the FFI header.
ALLOWED = {
    'codec_adapter': {'src/codec_adapter', 'src/codec_adapter_api'},
    'image_backend': {'src/image_backend'},
    'base':          {'src/base'},
    'engine_access': {'src/engine_access', 'src/base', FFI},
    'engine_adapters': {'src/engine_adapters', 'src/engine_seam_api', 'src/engine_seam_api/types', FFI},
    'engine_seam': {'src/engine_seam', 'src/engine_seam_api', 'src/engine_seam_api/types', FFI},
    'animation_decode': {'src/animation_decode', 'src/animation_decode_api', 'src/base'},
    'model':         {'src/image_backend', 'src/model', 'src/engine_access', 'src/engine_adapters', 'src/engine_seam_api/types',
                      'src/animation_decode_api', 'src/codec_adapter_api', 'src/base'},
    'widgets':       {'src/image_backend', 'src/widgets', 'src/widgets_api', 'src/model', 'src/base'},
    'controllers':   {'src/image_backend', 'src/controllers', 'src/widgets_api', 'src/model', 'src/engine_access', 'src/base'},
    'app':           {'src/image_backend', 'src/app', 'src/controllers', 'src/widgets', 'src/widgets_api', 'src/model',
                      'src/engine_access', 'src/base'},
    'exe':           {'src/app', 'src/controllers', 'src/widgets', 'src/widgets_api', 'src/model',
                      'src/engine_access', 'src/base', 'src/image_backend'},
}


def key(path):
    path = os.path.normpath(path).replace('\\', '/')
    return path.lower() if os.name == 'nt' else path


def under(path, root):
    path, root = key(path), key(root)
    return path[len(root) + 1:] if path.startswith(root + '/') else None


def observed_roots(text, build):
    """layer -> set of repository-relative include directories"""
    seen = {}
    for line in text.splitlines():
        if not line.strip():
            continue
        layer, *dirs = line.split('\t')
        roots = set()
        for d in dirs:
            if not d or under(d, build) is not None or key(d) == key(build):
                continue
            r = under(d, ROOT)
            if r is not None:
                roots.add(r)
        seen[layer] = roots
    return seen


def violations(seen, allowed):
    out = []
    for layer in sorted(set(allowed) - set(seen)):
        out.append(f'cannot run: no include directories recorded for {layer}; the roots file and this '
                   'table name different layers')
    for layer in sorted(set(seen) - set(allowed)):
        out.append(f'{layer} is not in ALLOWED: a new layer needs its row before anything can build on it')
    for layer in sorted(set(seen) & set(allowed)):
        for extra in sorted(seen[layer] - allowed[layer]):
            out.append(f'{layer} compiles against {extra}, which ALLOWED does not give it: every header '
                       'there is now visible to it. If the dependency is meant, add it to the table '
                       '(that is the review); if not, find the link that carries it')
        for missing in sorted(allowed[layer] - seen[layer]):
            out.append(f'{layer} no longer compiles against {missing}: the table allows more than the '
                       'build gives, so remove it from ALLOWED')
    return out


def self_check():
    # the rule must see an extra root, a missing one and an unknown layer, or a
    # green run says nothing
    seen = {layer: set(dirs) for layer, dirs in ALLOWED.items()}
    seen['widgets'].add('src/engine_access')
    seen['model'].discard('src/base')
    seen['plugins'] = set()
    got = violations(seen, ALLOWED)
    want = ['widgets compiles against src/engine_access', 'model no longer compiles against src/base',
            'plugins is not in ALLOWED']
    return [f'self-check: the rule did not report "{w}"' for w in want if not any(g.startswith(w) for g in got)]


def main():
    if len(sys.argv) != 3:
        print('usage: layer_roots.py <roots file> <build dir>')
        return 2
    # absolute: the build dir usually sits inside the repository, and a
    # relative one would let the autogen directories read as project roots
    path, build = sys.argv[1], os.path.abspath(sys.argv[2])
    try:
        text = open(path, encoding='utf-8').read()
    except OSError as e:
        print(f'layer roots: cannot read {path} ({e}); reconfigure')
        return 1
    seen = observed_roots(text, build)
    failures = self_check() + violations(seen, ALLOWED)
    if failures:
        print('layer root violations:')
        for f in failures:
            print('  ', f)
        return 1
    print('layer roots OK: ' + '; '.join(f'{l} sees {len(seen[l])}' for l in ALLOWED))
    return 0


if __name__ == '__main__':
    sys.exit(main())
