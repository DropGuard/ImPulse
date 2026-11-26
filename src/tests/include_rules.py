#!/usr/bin/env python3
# Include direction, read from what the compiler saw.
#
# The layer libraries (src/CMakeLists.txt) make link direction a build fact,
# and the FFI header a compile fact. Include direction they cannot pin: every
# layer shares the one include root src/, so "components/..." resolves from
# any file. This check closes that from the compiler's own record instead of
# guessing #include lines with a regex: ninja keeps, per object file, every
# header the preprocessor opened (`ninja -t deps`), transitively, with macros,
# comments and include paths already applied.
#
# A header belongs to the layer that compiles its same-stem .cpp. A header with
# no .cpp is named in HEADER_ONLY below, a closed list: a new one fails until
# someone decides which layer it belongs to. Then, for every production object:
#   LAYER   no header owned by a higher layer (the old R16, the widget tree
#           does not see core.h, is one instance of this)
#   R1      the widget tree sees no engine_access header: it reaches the engine
#           through the model, never past it, although engine_access is below it
#   R17     a controller, or the selection query, sees neither core.h nor
#           gui/mainwindow.h through any chain (the name half of R17, that a
#           controller does not say MW or Core, stays in architecture_rules.py)
#   ENGINE  no file under engine/ is opened, except the C ABI header by the
#           engine_access layer (the old R3, and R2's include half)
#
# The record is trusted only when it is current: an object whose record ninja
# marks stale, or whose recorded sources are newer than it, fails the check
# instead of speaking for a tree it was not built from.
#
# Usage: include_rules.py <ninja> <build dir>. Exit 77 (skip) when the build
# dir is not a Ninja build: the record this reads is Ninja's.
import collections, os, re, subprocess, sys

ORDER = ['base', 'engine_access', 'model', 'widgets', 'controllers', 'app', 'exe']

# Header-only headers and the layer each belongs to. Measured on 2026-11-27 as
# the lowest layer that includes it; a header placed above its lowest includer
# would be an upward include by construction.
HEADER_ONLY = {
    'base/settings_table.h': 'base',
    'model/actions_table.h': 'model',
    'model/components/scaler/scalerrequest.h': 'model',
    'model/sourcecontainers/loadpolicy.h': 'model',
    'widgets_api/appstate.h': 'widgets',                  # State and the title assembly: the window reads them
    'widgets_api/gui/dialogs/dialogresult.h': 'widgets',
    'widgets_api/gui/icoreview.h': 'widgets',
    'widgets_api/gui/icropsurface.h': 'widgets',
    'widgets/gui/ipendingsurface.h': 'widgets',
    'widgets_api/gui/iuserinteractions.h': 'widgets',
    'widgets/gui/overlays/cropanswer.h': 'widgets',
    'controllers/utils/scheduler.h': 'controllers',       # only Core and the controllers schedule
    'widgets_api/gui/dialoghost.h': 'widgets',   # its .cpp is widgets/gui/dialoghost.cpp
}

R17_FORBIDDEN = ('app/core.h', 'widgets/gui/mainwindow.h')
R17_SOURCE = re.compile(r'^controllers/(?:[a-z]*controller|selectionquery)\.cpp$')
R17_FLOOR = 5       # four controllers and the selection query
OBJECT_FLOOR = 100  # 135 production objects today
FFI_HEADER = 'engine/qimgv-engine-ffi/include/qimgv_engine.h'

OBJ = re.compile(r'^src/CMakeFiles/qimgv(?:_(base|engine_access|model|widgets|controllers|app))?\.dir/(.+)\.(?:o|obj)$')
HEAD = re.compile(r'^(\S.*\.(?:o|obj)): #deps \d+, deps mtime \d+ \((\w+)\)')


def key(path):
    # how a path is compared: forward slashes, and on Windows without case,
    # since the compiler records whatever case the include line spelled
    path = path.replace('\\', '/')
    return path.lower() if os.name == 'nt' else path


def main():
    if len(sys.argv) != 3:
        print('usage: include_rules.py <ninja> <build dir>')
        return 2
    ninja, build = sys.argv[1], sys.argv[2]
    if not os.path.isfile(os.path.join(build, 'build.ninja')):
        print(f'include rules: {build} is not a Ninja build, nothing to read')
        return 77
    repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    repo_root = key(os.path.join(repo, ''))
    src_root = repo_root + 'src/'

    def run(*args):
        return subprocess.run([ninja, '-C', build, '-t', *args], capture_output=True, text=True,
                              encoding='utf-8', errors='replace', check=True).stdout

    # objects the current graph builds: a deleted source leaves its record in
    # the deps log, and that record must not speak for the tree
    live = {line.split(': ')[0].replace('\\', '/') for line in run('targets', 'all').splitlines()}

    layer_of, state, seen, engine, files, obj = {}, {}, collections.defaultdict(set), \
        collections.defaultdict(set), collections.defaultdict(list), None
    for line in run('deps').splitlines():
        if line and not line[0].isspace():
            # every unindented line opens a record, whatever its output is: the
            # log also keeps records for autogen timestamps and other non-object
            # outputs, and their dependencies must not be read as the previous
            # object's (measured: they were, and read as stale)
            head = HEAD.match(line)
            name = head.group(1).replace('\\', '/') if head else None
            m = OBJ.match(name) if name else None
            obj = name if (m and name in live) else None
            if obj:
                layer_of[obj] = m.group(1) or 'exe'
                state[obj] = head.group(2)
            continue
        raw = line.strip()
        path = key(raw)
        if not obj or not path.startswith(repo_root):
            continue
        files[obj].append(raw)
        if path.startswith(src_root):
            seen[obj].add(path[len(src_root):])
        elif path.startswith(repo_root + 'engine/'):
            engine[obj].add(path[len(repo_root):])

    def source(o):
        return OBJ.match(o).group(2)

    failures = []
    if len(layer_of) < OBJECT_FLOOR or set(layer_of.values()) != set(ORDER):
        failures.append(f'cannot run: {len(layer_of)} production objects in the deps log (floor {OBJECT_FLOOR}), '
                        f'layers {sorted(set(layer_of.values()))}; build the tree first')

    # ninja's VALID only compares the record with the object file: a source
    # edited since the last build still reads VALID (measured). So the record
    # is trusted only when no in-tree file it names is newer than the object.
    def outdated(o):
        # the reason a record is not current, or None
        if state[o] != 'VALID':
            return f'ninja marks the record {state[o]}'
        try:
            built = os.stat(os.path.join(build, o)).st_mtime_ns
        except OSError:
            return 'the object file is missing'
        for raw in files[o]:
            try:
                if os.stat(raw).st_mtime_ns > built:
                    return f'{raw} is newer than the object'
            except OSError:
                return f'{raw} is gone'
        return None
    stale = sorted((source(o), why) for o in layer_of if (why := outdated(o)))
    if stale:
        failures.append(f'cannot run: {len(stale)} objects have a stale dependency record; rebuild before '
                        'trusting this check. ' + '; '.join(f'{s}: {why}' for s, why in stale[:5]))

    owner = {key(h): layer for h, layer in HEADER_ONLY.items()}
    for o, layer in layer_of.items():
        s = source(o)
        if s.endswith('.cpp') and '_autogen/' not in s:
            owner[key(s[:-4] + '.h')] = layer

    for h in sorted({h for o in layer_of for h in seen[o] if h.endswith('.h')}):
        if h not in owner:
            failures.append(f'unowned header: {h} has no .cpp in any layer and is not in HEADER_ONLY; '
                            'add it with the layer it belongs to (the lowest layer that may include it)')

    controllers = 0
    for o, layer in sorted(layer_of.items()):
        s, here = source(o), ORDER.index(layer)
        for h in sorted(seen[o]):
            up = owner.get(h)
            if up and ORDER.index(up) > here:
                failures.append(f'LAYER {s} ({layer}) sees {h} ({up}): a lower layer depending on a higher one; '
                                'compile it with -H to see the chain')
            if layer == 'widgets' and up == 'engine_access':
                failures.append(f'R1 the widget tree sees the engine bridge: {s} sees {h}; '
                                'the widget tree reaches the engine through the model')
        for e in sorted(engine[o]):
            if not (layer == 'engine_access' and e == key(FFI_HEADER)):
                failures.append(f'ENGINE {s} ({layer}) opens {e}: C++ reaches the engine only through its C ABI '
                                'header, and only EngineBridge includes that')
        if layer == 'controllers' and R17_SOURCE.match(s):
            controllers += 1
            for h in R17_FORBIDDEN:
                if key(h) in seen[o]:
                    failures.append(f'R17 a controller reaches the composition root: {s} sees {h}; a controller '
                                    'sees the coordinator through the seams it is handed (INavigationHost, '
                                    'ICoreView, IOverlayHost, ...)')
    if controllers < R17_FLOOR:
        failures.append(f'R17 cannot run: {controllers} controller objects (floor {R17_FLOOR}); '
                        'a controller was renamed or moved')
    bridge = sum(1 for o, l in layer_of.items() if l == 'engine_access' and key(FFI_HEADER) in engine[o])
    if bridge != 1:
        failures.append(f'ENGINE cannot run: {bridge} engine_access objects open {FFI_HEADER} (expected 1, '
                        'EngineBridge); the record or the path is not what this check reads')

    if failures:
        print('include violations:')
        for f in failures:
            print('  ', f)
        return 1
    counts = collections.Counter(layer_of.values())
    print('include rules OK: ' + ', '.join(f'{l} {counts[l]}' for l in ORDER)
          + f' objects; {len(owner)} owned headers; {controllers} controllers; the C ABI opened by EngineBridge only')
    return 0


if __name__ == '__main__':
    sys.exit(main())
