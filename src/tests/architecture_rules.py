#!/usr/bin/env python3
# Executable architecture rules — the C++ answer to Java's ArchUnit.
# Each rule pins a structural property of the codebase that is true today
# and must stay true. A violation fails the test, so architecture drift
# surfaces in the same ctest run as everything else.
#
# Every rule reports how many files it actually scanned: a rule whose filter
# matches nothing is indistinguishable from a passing rule, and that is exactly
# how R1 slept for its whole life (it filtered by file NAME, so no gui/ file was
# ever looked at).
import os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SRC = os.path.join(ROOT, 'src')
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import tree_scope  # noqa: E402  (needs the path above first)

def sources():
    # The roots come from tree_scope, the same module the format rule and the
    # pre-commit hook ask: each gate used to name the main root itself, and
    # each therefore missed plugins/ — nine of these rules never saw plugin code.
    # root-relative, which is what every rule below was written against
    # ('gui/overlays/x.cpp', 'core.h', 'tests/...'). The plugin files arrive
    # as 'player_mpv/src/x.cpp' — no rule's prefix matches them, so they are
    # scanned (R2, R3, R10, R11, R14) without any rule changing meaning.
    for path, rel in tree_scope.sources(repo_relative=False):
        yield path, rel

def text_of(path):
    return open(path, encoding='utf-8', errors='replace').read()

failures = []
scanned = {}

# Rule 1: the widget tree never speaks to the engine. The gui layer talks to
# Core / DirectoryModel only; engine access lives behind the components layer.
# The filter is on the path, not the file name — gui/ files are named
# mainwindow.cpp, viewerwidget.cpp and friends.
# Matched by header, not by the substring "engine": QPaintEngine and friends are
# ordinary Qt includes and the loose version of this rule flagged them.
ENGINE_ENTRY_POINTS = re.compile(r'(?:^|/)(?:qimgv_engine|enginebridge)\.h$')
for path, rel in sources():
    if not rel.startswith('gui/'):
        continue
    scanned['R1'] = scanned.get('R1', 0) + 1
    for inc in re.findall(r'#include\s+[<"]([^">]+)[">]', text_of(path)):
        if ENGINE_ENTRY_POINTS.search(inc):
            failures.append(f"R1 gui must not touch the engine: {rel} includes {inc}")

# Rule 2: the FFI header has a fixed set of authorized callers. Anything else
# including qimgv_engine.h must join this list consciously — that review is
# the point of the rule.
#
# The rule used to look ONLY at #include lines, which is a check on one door
# and not on the room: the FFI type reached other files through a PUBLIC
# HEADER instead, as a parameter and a member of EngineHandle. R2 saw nothing,
# because nothing included qimgv_engine.h. Two changes close that:
#
#   (a) the type is erased from enginebridge.h (the handle stores void* and
#       adopts through void*, so the header names no FFI symbol and no FFI
#       type), and
#   (b) this rule now refuses any mention of the FFI vocabulary outside the
#       allowlist — a qimgv_engine_* call, a qimgv_engine* type, an
#       #include — in ANY file, header or source. A future leak through a
#       header fails here by name instead of passing unseen.
#
# Comments count as mentions on purpose: a header that documents "takes a
# qimgv_engine*" is teaching the next reader to write one.
ALLOWED_FFI_CALLERS = {
    'main.cpp',
    'components/directorymanager/enginebridge.cpp',
    'components/directorymanager/directorymanager.cpp',
    'components/thumbnailer/thumbnailerrunnable.cpp',
}
# the FFI vocabulary as it appears in code or prose: the type name in any form,
# its functions, and the header
FFI_VOCABULARY = re.compile(r'qimgv_engine')
for path, rel in sources():
    if rel.startswith('tests/'):
        continue # the tests audit the C ABI and must include its header
    scanned['R2'] = scanned.get('R2', 0) + 1
    text = text_of(path)
    if FFI_VOCABULARY.search(text):
        if rel not in ALLOWED_FFI_CALLERS:
            hits = [i + 1 for i, line in enumerate(text.splitlines()) if 'qimgv_engine' in line]
            failures.append(f"R2 unauthorized FFI mention: {rel}:{hits[0]} names the engine's C ABI "
                            "(add to ALLOWED_FFI_CALLERS only after review; prefer hiding it "
                            "behind an owner type)")

# Rule 3: Rust internals are invisible to C++. The engine is reachable only
# through its C ABI header; no source file may reach into the crate sources.
for path, rel in sources():
    scanned['R3'] = scanned.get('R3', 0) + 1
    if re.search(r'#include\s+.*(qimgv-engine/src|engine/qimgv-engine/src)', text_of(path)):
        failures.append(f"R3 Rust internals leaked: {rel}")

# Rule 4: code that runs off the UI thread never dereferences the settings
# global. One shared QSettings instance touched from several threads is a data
# race, and ambient reads cannot be pinned to the moment a request was made:
# the value travels in the request instead — ScalerRequest::smoothUpscaling,
# LoadPolicy for the decode/classification chain, explicit quality for saves.
# The DEBT list that used to live here retired at zero on 2026-11-05
# (thumbnailerrunnable, documentinfo, imagestatic, video); the rule is a pure
# assertion now.
OFFTHREAD = {
    'components/fullpixelsjob.cpp',
    'components/editjob.cpp',
    'components/savejob.cpp',
    'components/loader/loaderrunnable.cpp',
    'components/scaler/scalerrunnable.cpp',
    'components/thumbnailer/thumbnailerrunnable.cpp',
    'sourcecontainers/documentinfo.cpp',
    'sourcecontainers/imagestatic.cpp',
    'sourcecontainers/video.cpp',
}
for path, rel in sources():
    if rel not in OFFTHREAD:
        continue
    scanned['R4'] = scanned.get('R4', 0) + 1
    lines = text_of(path).splitlines()
    hits = [i + 1 for i, l in enumerate(lines) if re.search(r'\bsettings\s*->', l)]
    if hits:
        failures.append(f"R4 off-thread settings deref: {rel}:{hits[0]} — carry the "
                        f"value in the request (see ScalerRequest::smoothUpscaling / LoadPolicy)")

# Rule 5: both sides of the ABI assert the same layout. qimgv_engine.h pins the
# by-value structs with QIMGV_PIN, lib.rs mirrors the numbers with size_of/
# offset_of. This has to be a rule because neither compiler can see the other: a
# layout mismatch still links (the symbol names are unchanged), so the only thing
# that can catch a field reordered on one side is comparing the two sets of
# literals — and sizes alone would miss exactly that case, since reordering keeps
# the size identical.
HEADER = os.path.join(ROOT, 'engine/qimgv-engine-ffi/include/qimgv_engine.h')
RUST = os.path.join(ROOT, 'engine/qimgv-engine-ffi/src/lib.rs')
for side, path in (('header', HEADER), ('rust', RUST)):
    if not os.path.exists(path):
        failures.append(f"R5 cannot run: the {side} moved ({path}) — update this rule, do not let it scan nothing")
if not any(f.startswith('R5 cannot run') for f in failures):
    scanned['R5'] = 2

    def pascal_to_snake(name):
        return re.sub(r'(?<!^)(?=[A-Z])', '_', name).lower()

    def c_layout(text):
        out = {}
        for struct, n in re.findall(r'QIMGV_PIN\("(qimgv_[a-z_]+)", sizeof\(qimgv_[a-z_]+\) == (\d+)\)', text):
            out[(struct, '')] = int(n)
        for field, struct, n in re.findall(
                r'QIMGV_PIN\("qimgv_[a-z_]+\.([a-z_]+)", offsetof\((qimgv_[a-z_]+), \w+\) == (\d+)\)', text):
            out[(struct, field)] = int(n)
        return out

    def rust_layout(text):
        out = {}
        for struct, n in re.findall(r'size_of::<(Qimgv\w+)\>\(\) == (\d+)', text):
            out[('qimgv_' + pascal_to_snake(struct.removeprefix('Qimgv')), '')] = int(n)
        for struct, field, n in re.findall(r'offset_of!\((Qimgv\w+), (\w+)\) == (\d+)', text):
            out[('qimgv_' + pascal_to_snake(struct.removeprefix('Qimgv')), field)] = int(n)
        return out

    c, r = c_layout(text_of(HEADER)), rust_layout(text_of(RUST))
    for key in sorted(set(c) | set(r)):
        struct, field = key
        where = f"{struct}.{field}" if field else struct
        if key not in c:
            failures.append(f"R5 unpinned in the C header: {where}")
        elif key not in r:
            failures.append(f"R5 unpinned in Rust: {where}")
        elif c[key] != r[key]:
            failures.append(f"R5 ABI layout disagrees: {where} is {c[key]} in qimgv_engine.h, {r[key]} in lib.rs")

# Rule 6: no class re-declares a signal an ancestor already declares. Qt gives the
# derived class its OWN signal when the name is re-declared, so a consumer that
# connects through &Base::sig silently receives nothing — measured, not theorised:
# a base-pointer connection to a re-declared signal got 0 deliveries while the
# derived one got 1. That is how "video finished, advance" was dead: the proxy
# re-declared playbackFinished while ViewerWidget connects via
# &VideoPlayer::playbackFinished (viewerwidget.cpp:53).
BASE_RE = re.compile(r'^\s*class\s+(\w+)\b[^;{]*?:\s*((?:\w+\s*:\s*)?public\s+\w+(?:\s*,\s*public\s+\w+)*)')
SIG_RE = re.compile(r'^\s*(?:void|[A-Za-z_]\w*<[^>]*>)\s+(\w+)\s*\([^;]*\)\s*;')
MODE_END = re.compile(r'^\s*(public|protected|private|signals|Q_SIGNALS|slots)\b')
signals_of, parents = {}, {}
for root in (SRC, os.path.join(ROOT, 'plugins')):  # R6's own walk: plugins carry signals too
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames if d not in ('3rdparty', 'res', 'translations')]
        for f in filenames:
            if not f.endswith('.h'):
                continue
            path = os.path.join(dirpath, f)
            rel = os.path.relpath(path, ROOT).replace(os.sep, '/')
            scanned['R6'] = scanned.get('R6', 0) + 1
            current, in_signals = None, False
            for line in text_of(path).splitlines():
                m = BASE_RE.match(line)
                if m:
                    current = m.group(1)
                    signals_of.setdefault(current, set())
                    parents.setdefault(current, set())
                    parents[current] |= {b.strip().split()[-1] for b in m.group(2).split(',')}
                    in_signals = False
                    continue
                if not current:
                    continue
                e = MODE_END.match(line)
                if e:
                    in_signals = e.group(1) in ('signals', 'Q_SIGNALS')
                    continue
                if in_signals:
                    s = SIG_RE.match(line)
                    if s:
                        signals_of[current].add(s.group(1))

def ancestors(name, seen=()):
    for parent in parents.get(name, ()):
        if parent in seen:
            continue
        yield parent
        yield from ancestors(parent, seen + (parent,))

for name, sigs in sorted(signals_of.items()):
    for parent in sorted(set(ancestors(name))):
        for sig in sorted(sigs & signals_of.get(parent, set())):
            failures.append(f"R6 signal re-declared: {name}::{sig}() also exists in {parent} — "
                            f"connections made through &{parent}::{sig} will never fire")

# Rule 7: only applySnapshot can access the mirror vectors mutably.
MIRROR_ROWS = re.compile(r'\bm_(?:file|dir)EntryVec\b')
DM_METHOD = re.compile(r'^\w.*\bDirectoryManager::(\w+)\([^;]*\)\s*(const)?\s*\{')
dm_path = os.path.join(SRC, 'components', 'directorymanager', 'directorymanager.cpp')
if os.path.exists(dm_path):
    scanned['R7'] = scanned.get('R7', 0) + 1
    method = '?'
    read_only = False
    for lineno, line in enumerate(text_of(dm_path).splitlines(), 1):
        match = DM_METHOD.match(line)
        if match:
            method, qualifier = match.groups()
            read_only = qualifier == 'const'
        elif line.startswith('}'):
            method, read_only = '?', False
        if MIRROR_ROWS.search(line.split('//', 1)[0]) and not read_only and method != 'applySnapshot':
            failures.append(f"R7 mirror writer: directorymanager.cpp:{lineno} accesses rows "
                            f"in {method}() — use a const reader or replace the snapshot")
else:
    failures.append("R7 cannot run: directorymanager.cpp missing — scanned 0 files is not a pass")

# Rule 8: the settings table is the only description of a setting's bounds.
# A raw QSettings read of a key the table declares bypasses the row's junk and
# range policy — which is how JPEGSaveQuality ended up saving at quality 0 on a
# corrupt config (QSettings applies its second argument only to a MISSING key,
# junk converts to 0, and 0 was inside the declared range). Keys whose accessor
# maps the stored value to something the row cannot express are listed here
# deliberately, the way R2 lists authorized FFI callers: adding a name to this
# set is the review, and the review has to be read.
TABLE_KEYS = set()
table_path = os.path.join(SRC, 'settings_table.h')
if os.path.exists(table_path):
    # The factory NAME is not part of the contract: a row is
    # `<anything>("key", ...)` assigned into a SettingDesc. Matching a fixed
    # name list made this rule go blind without saying so when the factories
    # were renamed off the Win32 BOOL/INT typedef collision (2026-11-18):
    # twelve of the nineteen rows still parsed (REAL/STR kept their names),
    # so the "parsed to zero" guard below stayed quiet while 56 keys dropped
    # out of the set — and an injected raw read of confirmTrash/JPEGSaveQuality
    # passed green. Match the shape, and hold a floor so the next rename is a
    # red by name instead of a silent half-scan.
    TABLE_KEYS = set(re.findall(r'=\s*[A-Za-z_]\w*\(\s*"([^"]+)"', text_of(table_path)))
R8_KEY_FLOOR = 50  # 63 rows today; the floor is the blindness alarm, not a count
RAW_BYPASS = re.compile(r'(?:settingsConf|stateConf|themeConf)->(?:value|setValue)\(\s*"([^"]+)"')
MAPPING_EXEMPT = {
    'mpvBinary',      # resolves to a fallback binary by file existence
    'panelPosition',  # maps a string to an enum member, else-branch is the default
}
settings_path = os.path.join(SRC, 'settings.cpp')
if len(TABLE_KEYS) < R8_KEY_FLOOR:
    failures.append(f"R8 cannot run: settings_table.h parsed to {len(TABLE_KEYS)} keys "
                    f"(floor {R8_KEY_FLOOR}) — the row shape changed, fix this rule's parse "
                    "before trusting the tree; a half-scanned table passes raw reads")
elif os.path.exists(settings_path):
    scanned['R8'] = scanned.get('R8', 0) + 1
    for lineno, line in enumerate(text_of(settings_path).splitlines(), 1):
        for key in RAW_BYPASS.findall(line):
            if key in TABLE_KEYS and key not in MAPPING_EXEMPT:
                failures.append(f"R8 table key read raw: settings.cpp:{lineno} uses \"{key}\" "
                                "through QSettings directly — go through load/store and its row")

# Rule 9: the Thumbnailer has exactly one owner — Core. The grid and the strip
# each constructing their own made every broadcast EngineBridge::thumbNext run
# the same decode twice (the engine dedups requests, but the event fans out to
# every listener with no ownership guard), hand two mpv writers one frame file,
# and double every report path. Ownership is the value member: a reference
# member (`Thumbnailer &name;`) is the shared form and stays legal anywhere.
THUMB_VALUE_OWNER = re.compile(r'\bThumbnailer\s+\w+\s*(?:;|=)')
for path, rel in sources():
    if rel.startswith('tests'):
        continue
    scanned['R9'] = scanned.get('R9', 0) + 1
    for lineno, line in enumerate(text_of(path).splitlines(), 1):
        if THUMB_VALUE_OWNER.search(line) and rel != 'core.h':
            failures.append(f"R9 second Thumbnailer owner: {rel}:{lineno} declares a Thumbnailer "
                            "value member — the process has exactly one, owned by Core; "
                            "take it by reference")

# Rule 10: fd.rs is the watcher's syscall shell, and its function inventory is
# frozen. The watcher's decision logic — classification, the cookie pairing,
# what a record stream means — lives in watcher/pair.rs and watcher/apply.rs,
# the surfaces Miri runs. fd.rs is excluded from the hook's Miri trigger
# (real syscalls), so a decision that sneaks back into this file escapes every
# instrument silently: native cargo test would pass it, Miri never sees it,
# and nothing else would notice. A new fn here fails the rule; adding a name
# to the set is the review, the way R2's caller set and R7's writer set are.
FD_FNS = {'spawn', 'send', 'shutdown', 'drop', 'new_eventfd', 'watcher_loop'}
fd_path = os.path.join(ROOT, 'engine', 'qimgv-engine', 'src', 'watcher', 'fd.rs')
if not os.path.exists(fd_path):
    failures.append("R10 cannot run: watcher/fd.rs missing — scanned 0 files is not a pass")
else:
    scanned['R10'] = scanned.get('R10', 0) + 1
    fd_text = open(fd_path, encoding='utf-8', errors='replace').read()
    for m in re.finditer(r'\bfn\s+([a-z_][a-z0-9_]*)', fd_text):
        if m.group(1) not in FD_FNS:
            line = fd_text[:m.start()].count('\n') + 1
            failures.append(f"R10 decision logic in the syscall shell: watcher/fd.rs:{line} defines "
                            f"fn {m.group(1)} — the watcher's decisions live in pair.rs/apply.rs "
                            "(the surfaces Miri runs); extend FD_FNS only after reading the purity seam")
    if re.search(r'#\[cfg\(test\)\]|#\[test\]', fd_text):
        failures.append("R10 uninstrumented tests: watcher/fd.rs carries test code — it is excluded "
                        "from the hook's Miri trigger, so its tests never run under the interpreter "
                        "and fake their coverage; tests for fd behavior live in watcher_tests.rs "
                        "(the real-machinery pins) or in pair.rs/apply.rs (the pure layer)")

# The same rule over the Windows shell: fd_windows.rs is the ReadDirectoryChangesW
# twin of fd.rs (same WatchCmd/WatcherHandle contract, same purity seam), and its
# inventory is frozen for the same reason — decisions live in pair.rs/apply.rs.
FD_WIN_FNS = {'new', 'set', 'reset', 'raw', 'drop', 'spawn', 'send', 'shutdown',
              'watcher_loop', 'retire_watch', 'retire_gone', 'arm_read', 'open_dir', 'drain_records',
              'u32_at',
              # drain_aborted is retire machinery, not a decision: CancelIoEx
              # plus a bounded wait for the abort completion (a delete-pending
              # directory can hold the notify IRP past the cancel, and the
              # unbounded wait it replaces hung Engine::drop — 2026-11-17). It
              # classifies nothing and yields nothing to the stream.
              'drain_aborted'}
fdw_path = os.path.join(ROOT, 'engine', 'qimgv-engine', 'src', 'watcher', 'fd_windows.rs')
if not os.path.exists(fdw_path):
    failures.append("R10 cannot run: watcher/fd_windows.rs missing — scanned 0 files is not a pass")
else:
    scanned['R10'] = scanned.get('R10', 0) + 1
    fdw_text = open(fdw_path, encoding='utf-8', errors='replace').read()
    for m in re.finditer(r'\bfn\s+([a-z_][a-z0-9_]*)', fdw_text):
        if m.group(1) not in FD_WIN_FNS:
            line = fdw_text[:m.start()].count('\n') + 1
            failures.append(f"R10 decision logic in the syscall shell: watcher/fd_windows.rs:{line} defines "
                            f"fn {m.group(1)} — the watcher's decisions live in pair.rs/apply.rs "
                            "(the surfaces Miri runs); extend FD_WIN_FNS only after reading the purity seam")
    if re.search(r'#\[cfg\(test\)\]|#\[test\]', fdw_text):
        failures.append("R10 uninstrumented tests: watcher/fd_windows.rs carries test code — it is excluded "
                        "from the hook's Miri trigger, so its tests never run under the interpreter "
                        "and fake their coverage; tests for fd behavior live in watcher_tests.rs "
                        "(the real-machinery pins) or in pair.rs/apply.rs (the pure layer)")

# The glue both shells share — the WatchCmd vocabulary, the stream dispatch,
# the baseline enumeration — is the contract, not the shell: it lives in
# watcher.rs and is not frozen by this rule.

# Rule 11: keyboard policy is a closed list of doors. Every keyPressEvent
# override must live in ALLOWED_KEY_DOORS — a new door outside the list is
# exactly how the up-arrow fit-width easter egg stayed invisible for years:
# it intercepted keys before the action system, in a door no reader suspected.
ALLOWED_KEY_DOORS = {
    'gui/contextmenu.cpp',                   # popup: item navigation, no forwarding
    'gui/folderview/foldergridview.cpp',     # widget-standard grid navigation
    'gui/customwidgets/thumbnailview.cpp',   # shift state for range selection
    'gui/folderview/treeviewcustom.cpp',     # widget-standard tree navigation
    'gui/folderview/fvoptionspopup.cpp',     # Esc-only popup
    'gui/crop/croppanel.cpp',    # modal editing surface: crop workflow keys
    'gui/crop/cropoverlay.cpp',          # crop workflow keys; save chords commit the pending crop
    'gui/overlays/renameoverlay.cpp',        # modal input with a curated passthrough
    'gui/overlays/copyoverlay.cpp',          # modal surface with its own per-destination hotkeys
    'gui/overlays/saveconfirmoverlay.cpp',   # modal prompt: its three answers + Esc, rest to the action system
    'gui/dialogs/resizedialog.cpp',          # modal dialog: Enter applies, Esc rejects
    'gui/overlays/changelogwindow.cpp',      # Esc-only window
    'gui/customwidgets/styledcombobox.cpp',  # input routing (ignore-all)
    'gui/customwidgets/spinboxinputfix.cpp', # numeric input guard
    'gui/customwidgets/keysequenceedit.cpp', # the keymap's capture device
}
for path, rel in sources():
    if rel.startswith('tests/'):
        continue
    scanned['R11'] = scanned.get('R11', 0) + 1
    if '::keyPressEvent(' in text_of(path) and rel not in ALLOWED_KEY_DOORS:
        failures.append(f"R11 unauthorized key door: {rel} (add to ALLOWED_KEY_DOORS only after review)")

# Rule 11b: the ShortcutOverride veto is the same door, new hinges. A surface
# that handles QEvent::ShortcutOverride decides which keys reach QShortcutMap —
# a claim outside this list is a second easter-egg hatch: it can silently
# suppress every binding in the table, from a door no reader suspected.
ALLOWED_OVERRIDE_DOORS = {
    'gui/overlays/saveconfirmoverlay.cpp',   # the walk/view/exit keys are the prompt's to consume
    'gui/overlays/copyoverlay.cpp',          # digits 1-9 are its per-destination hotkeys
    'gui/crop/cropoverlay.cpp',              # the save chord commits the pending crop first
    'gui/customwidgets/spinboxinputfix.cpp', # the spin box owns its editing keys (arrows included)
    'gui/overlays/changelogwindow.cpp',      # Esc-local what's-new popup (filter on the focused button)
    'gui/contextmenu.cpp',                   # popup: owns its keyboard outright
    'gui/folderview/fvoptionspopup.cpp',     # popup: owns its keyboard outright
    'gui/customwidgets/keysequenceedit.cpp', # the capture device takes every raw key
    'gui/overlays/renameoverlay.cpp',        # filter on the focused line edit; exit chords pass through
    'gui/folderview/treeviewcustom.cpp',     # the tree owns its keys (navigation + search)
    'gui/customwidgets/styledcombobox.cpp',  # ignore-all routing: every key must be delivered to be ignored
}
for path, rel in sources():
    if rel.startswith('tests/'):
        continue
    scanned['R11b'] = scanned.get('R11b', 0) + 1
    if 'QEvent::ShortcutOverride' in text_of(path) and rel not in ALLOWED_OVERRIDE_DOORS:
        failures.append(f"R11b unauthorized ShortcutOverride claim: {rel} (add to ALLOWED_OVERRIDE_DOORS "
                        "only after review)")

# Rule 12: every registered action must be connected. invokeAction resolves
# ACTION_NORMAL by triggering the registered QAction — a registration without
# a connectAction is an action that shows in the keymap, is invokable, and
# does absolutely nothing. Registration lives in actionmanager.cpp
# (initActions/addAction), connection in core.cpp (connectAction); the two
# files must agree in both directions. A connectAction naming an unknown
# action is also caught at runtime by the qFatal in connectAction; this scan
# reports it earlier and by name. runScript is a plain signal carrier for the
# dynamic script actions (no QAction exists for "s:<name>"), connects by the
# signal idiom instead of connectAction, and is expected here.
am_text = text_of(os.path.join(SRC, 'components', 'actionmanager', 'actionmanager.cpp'))
connected_actions = set(re.findall(r'connectAction\("([^"]+)"', text_of(os.path.join(SRC, 'core.cpp'))))

# The action census lives in actions_table.h now (actions_table.h's own
# census test proves it equal to the live registry at runtime). R12 reads
# the TABLE, and — while the registry is still written out by hand — also
# the old `addAction("...")` list, asserting the two agree. That two-source
# window is deliberate: this rule once caught real drift, and a rule whose
# input silently changes identity is indistinguishable from a passing one.
# When the registry loop replaces the hand-written list, the old list parse
# goes away WITH its assertion, and the floor below keeps the rule from
# passing on an empty parse.
actions_table_text = text_of(os.path.join(SRC, 'actions_table.h'))
table_actions = set(re.findall(r'MAKE\("([^"]+)"', actions_table_text))
registered_actions = table_actions
R12_ACTION_FLOOR = 75  # 81 today; the floor is the "rule went blind" alarm
if len(table_actions) < R12_ACTION_FLOOR:
    failures.append(f"R12 cannot run: actions_table.h parsed to {len(table_actions)} actions "
                    f"(floor {R12_ACTION_FLOOR}) — the row shape changed, fix this rule's parse "
                    "before trusting the tree")
# initActions is a loop over the table now, so a hand-written list here would
# be a second registry — the exact shape this rule exists to prevent. Assert
# the loop is what the file has, not only that some list agrees with the table.
if not re.search(r'void ActionManager::initActions\(\) \{\s*for\(const ActionDesc &row : ActionTable::kActions\)',
                 am_text):
    failures.append("R12 initActions is no longer the table loop — a second registry has "
                    "appeared; the table is the only place an action may be declared")
for name in sorted(registered_actions - connected_actions):
    failures.append(f"R12 registered action is never connected: {name} — add the connectAction "
                    "in core.cpp or remove the registration")
for name in sorted(connected_actions - registered_actions):
    failures.append(f"R12 connectAction names an unregistered action: {name} — fix the name or "
                    "register it in ActionManager::initActions")
scanned['R12'] = scanned.get('R12', 0) + 1

# Rule 12b: the hardcoded default keymaps must name registered actions.
# validateShortcuts validates only the config entries, never the defaults —
# a typo in initDefaults was a binding the settings table shows and that
# does nothing, silently. This partially restores the compile-time check the
# old &ActionManager::signal connects gave for free.
# The bindings are rows now. Read them from the table, and while initDefaults
# still spells them out, assert the two agree — the same two-source window as
# R12, for the same reason (a typo'd default was a binding the editor showed
# and that did nothing, silently).
table_bindings = re.findall(r'\{"([^"]+)",\s*Scope::\w+,\s*"([^"]+)"\}', actions_table_text)
default_actions = {m[0] for m in table_bindings}
R12B_BINDING_FLOOR = 70  # 83 today
if len(table_bindings) < R12B_BINDING_FLOOR:
    failures.append(f"R12b cannot run: actions_table.h parsed to {len(table_bindings)} bindings "
                    f"(floor {R12B_BINDING_FLOOR}) — fix the parse before trusting the tree")
for name in sorted(default_actions - registered_actions):
    failures.append(f"R12b default keymap names an unregistered action: {name} — fix the "
                    "row in actions_table.h")
# same for the bindings: initDefaults is the table loop, or it is a second
# keymap. The floor above already proved the table parses; this proves the
# code reads it.
if not re.search(r'void ActionManager::initDefaults\(\) \{[^}]*for\(const DefaultBinding &binding : '
                 r'ActionTable::kDefaultBindings\)',
                 am_text, re.S):
    failures.append("R12b initDefaults is no longer the bindings loop — a second default keymap "
                    "has appeared; the table is the only place a default may be declared")
scanned['R12b'] = scanned.get('R12b', 0) + 1

# Rule 12c: the global default table shares no live claim with any scope
# table. QShortcutMap has no context precedence — two live claims of one key
# are ambiguous and NEITHER fires (dispatch_probe_tests pins this) — and the
# global table's claims are always live (ApplicationShortcut), so a token it
# shares with the document/grid/inspect tables is a dead key in that scope.
# 7b20e6e6 retired the central de-claim believing one key lived in exactly
# one table by construction; Enter and Backspace still lived in two, and
# gridOpen/goUp went silent under a green suite. Scope-vs-scope pairs are
# exempt: the grid's and the document's claims are focus-exclusive (their
# subtrees cannot hold focus at once), and inspect is a variant OF the
# document table (rebuildDocumentShortcuts folds it in as a replacement, it
# never competes). Pointer tokens are exempt: they never ride QShortcutMap.
# "Enter" is the one token claiming two sequences (Return + keypad Enter),
# so tokens are compared through the sequences they expand to.
POINTER_TOKENS = {'WheelUp', 'WheelDown', 'LMB', 'RMB', 'MiddleButton',
                  'XButton1', 'XButton2'}  # + *_DoubleClick — mirrors isPointerToken


def _sequences_of(token):
    if token in ('Enter', 'Return'):
        return {'Enter', 'Return'}
    return {token}


# The bindings are read from actions_table.h — the declarative source both the
# projection and the config load will use — instead of scraping initDefaults'
# call expressions. While initDefaults still spells them out, R12b asserts the
# two agree, so this rule is not alone in trusting the new source.
table_tokens = {}
for _action, _scope, _token in re.findall(r'\{"([^"]+)",\s*Scope::(\w+),\s*"([^"]+)"\}', actions_table_text):
    if _token in POINTER_TOKENS or _token.endswith('_DoubleClick'):
        continue
    table_tokens.setdefault(_scope, {})[_token] = _sequences_of(_token)
if 'Global' not in table_tokens:
    failures.append("R12c the global bindings were not found in actions_table.h — the rule is "
                    "blind, fix the parse before trusting the tree")
else:
    for scope in ('Document', 'Grid', 'Inspect'):
        for g_tok, g_seqs in sorted(table_tokens.get('Global', {}).items()):
            for s_tok, s_seqs in sorted(table_tokens.get(scope, {}).items()):
                if g_seqs & s_seqs:
                    failures.append(f"R12c global table shares a live claim with {scope}: "
                                    f"'{g_tok}' vs '{s_tok}' — two live claims of one key are "
                                    "ambiguous and fire nothing (dispatch_probe_tests); move the "
                                    "binding into the scope that owns it")
scanned['R12c'] = scanned.get('R12c', 0) + 1

# Rule 13: no suite spawns itself. The per-unit process isolation the hand-
# written slot_harness used to provide (QProcess re-launching the suite once per
# unit, plus a re-entry guard against the 2026-11-16 fork bomb) is now the test
# framework's: gtest_discover_tests registers every TEST_F as its own ctest
# entry, so each test function already gets a private process — and with it a
# private TSan thread registry, the reason the harness existed at all.
#
# The failure mode the old harness guarded against is not gone, it changed
# owner: a suite that relaunches its own executable from inside a test re-enters
# that test and spawns again, unbounded. GoogleTest never does that on its own,
# so the rule is a plain absence check on the one thing that can re-enter a
# test — QCoreApplication::applicationFilePath, the suite's own binary.
# QProcess itself stays legal: thumbnailer_tests starts `sleep`/`ping` to pin
# waitForProcess against a real child.
for path, rel in sources():
    if not rel.startswith('tests/'):
        continue
    text = text_of(path)
    if 'applicationFilePath' not in text:
        continue
    scanned['R13'] = scanned.get('R13', 0) + 1
    failures.append(f"R13 self-spawn: {rel} launches its own executable "
                    "(QCoreApplication::applicationFilePath) — a test that re-runs the "
                    "suite re-enters itself and spawns again (the 2026-11-16 fork bomb). "
                    "Per-test process isolation is gtest_discover_tests' job now")

# Rule 14: no QTest assertion macro in a GoogleTest translation unit, in ANY
# preprocessor branch. gtest_qt.h undefs and #pragma-GCC-poison's them, which
# is the primary guard — but poison is a preprocessor-time check on code that
# is actually preprocessed, and the branches that matter most are the ones
# THIS platform does not compile: a `#ifdef Q_OS_WIN` block reached for QSKIP
# and the Linux-green build never saw it (2026-11-20, thumbnail_store_tests).
# The same blindness would hit a Windows-only QVERIFY. So the rule is textual:
# the macro names may appear in a comment, never as code.
POISONED_MACROS = re.compile(r'\b(QVERIFY2?|QCOMPARE|QFAIL|QSKIP|QEXPECT_FAIL|QTRY_VERIFY2?|QTRY_COMPARE'
                             r'|QTRY_VERIFY_WITH_TIMEOUT|QTRY_VERIFY2_WITH_TIMEOUT|QTRY_COMPARE_WITH_TIMEOUT)\b')
for path, rel in sources():
    if not rel.startswith('tests/') or rel == 'tests/gtest_qt.h':
        continue
    for lineno, line in enumerate(text_of(path).splitlines(), 1):
        code = line.split('//')[0]
        hit = POISONED_MACROS.search(code)
        if hit:
            failures.append(f"R14 QTest macro in a gtest TU: {rel}:{lineno} uses '{hit.group(1)}' — "
                            "it reports to a result object that only exists inside QTest::qExec, so "
                            "it is silently green here. Use EXPECT_*/ASSERT_*, ASSERT_TRY_*, or "
                            "GTEST_SKIP(); the compile-time poison cannot see a branch this "
                            "platform does not preprocess")
            break
    scanned['R14'] = scanned.get('R14', 0) + 1

# Rule 15: the materialized thumbnail window has one owner, ThumbnailWindow.
# A QGraphicsWidget lives outside the QObject parent tree: the scene owns it
# after addItem and deletes what is left at its own death, so a second
# deleter is a double free and a forgotten removeItem is a ghost in the scene.
# The window used to be a bare QHash with seven delete sites across three
# files, each relying on the same unwritten rule; the rule is code now, and
# this keeps it the only code. Every file that names ThumbnailWidget (matched
# case-insensitively: rule 9 of AGENTS.md) may not `delete`, `addItem` or
# `removeItem` — those verbs belong to thumbnailwindow.cpp alone. A deleted
# special member (`= delete`) is a declaration, not a deletion, and passes.
THUMB_WIDGET_NAME = re.compile(r'thumbnailwidget', re.IGNORECASE)
OWNERSHIP_VERB = re.compile(r'\bdelete\b|\b(?:addItem|removeItem)\s*\(')
DELETED_MEMBER = re.compile(r'=\s*delete\b')
WINDOW_OWNER = 'gui/customwidgets/thumbnailwindow.cpp'
for path, rel in sources():
    if rel.startswith('tests'):
        continue
    text = text_of(path)
    if not THUMB_WIDGET_NAME.search(text):
        continue
    scanned['R15'] = scanned.get('R15', 0) + 1
    if rel == WINDOW_OWNER:
        continue
    for lineno, line in enumerate(text.splitlines(), 1):
        stripped = line.lstrip()
        if stripped.startswith(('*', '/*')):
            continue
        code = DELETED_MEMBER.sub('', line.split('//')[0])
        hit = OWNERSHIP_VERB.search(code)
        if hit:
            failures.append(f"R15 second window owner: {rel}:{lineno} uses '{hit.group(0).rstrip('( ')}' in a "
                            "file that handles ThumbnailWidgets — the scene membership and lifetime of "
                            "every window widget belong to ThumbnailWindow; go through adopt/destroy/"
                            "destroyOutside/clear/rekey")

# Rule 16: the widget tree does not include the composition root. core.h
# includes the window (gui/mainwindow.h) to hold it, so a gui/ file that
# includes core.h makes the two headers depend on each other: every edit to
# Core recompiles the window, and nothing stops a widget from reaching back
# into Core's commands. The window and the crop controller only ever wanted
# State and the title assembly; those live in appstate.h, which includes no
# component and no gui header. Matched on the include line itself.
CORE_INCLUDE = re.compile(r'^\s*#\s*include\s*"core\.h"')
for path, rel in sources():
    if not rel.startswith('gui/'):
        continue
    scanned['R16'] = scanned.get('R16', 0) + 1
    for lineno, line in enumerate(text_of(path).splitlines(), 1):
        if CORE_INCLUDE.search(line):
            failures.append(f"R16 gui includes the composition root: {rel}:{lineno} includes core.h \u2014 "
                            "core.h includes the window, so this closes an include cycle; State and the "
                            "title assembly are in appstate.h")


# R17 controller boundary: the controllers Core composes, and the selection
# query they share, see the coordinator only through the seams it hands them.
# None may reach core.h or gui/mainwindow.h through ANY chain of quoted
# includes, and none may name MW or Core in code. Transitive on purpose: the
# direct form would have missed the case that motivated the rule —
# navigationcontroller.cpp still carried gui/crop/cropcontroller.h from its
# days as part of Core, and that header includes the window. The set is every
# src/*controller.{h,cpp} plus selectionquery.*, globbed so a new controller
# is covered the day it lands; the floor is the "rule went blind" alarm.
import glob as _glob
_R17_INC = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.M)
_R17_FORBIDDEN = {os.path.join(SRC, 'core.h'), os.path.join(SRC, 'gui', 'mainwindow.h')}


def _r17_resolve(name, frm):
    for base in (os.path.dirname(frm), SRC):
        candidate = os.path.normpath(os.path.join(base, name))
        if os.path.isfile(candidate):
            return candidate
    return None


def _r17_chain(start):
    parent = {start: None}
    stack = [start]
    while stack:
        here = stack.pop()
        if here in _R17_FORBIDDEN:
            hops = [here]
            while parent[hops[-1]]:
                hops.append(parent[hops[-1]])
            return ' -> '.join(os.path.relpath(h, SRC) for h in reversed(hops))
        for name in _R17_INC.findall(text_of(here)):
            found = _r17_resolve(name, here)
            if found and found not in parent:
                parent[found] = here
                stack.append(found)
    return None


def _r17_code(text):
    # comments and string literals are prose, not a dependency; newlines are
    # kept so the line numbers stay the file's own
    blank = lambda m: re.sub(r'[^\n]', ' ', m.group(0))
    text = re.sub(r'/\*.*?\*/', blank, text, flags=re.S)
    text = re.sub(r'"(?:\\.|[^"\\\n])*"', '""', text)
    return re.sub(r'//[^\n]*', '', text)


R17_FLOOR = 10  # 10 today: four controllers and the selection query, .h and .cpp
r17_files = sorted(set(_glob.glob(os.path.join(SRC, '*controller.h')) + _glob.glob(os.path.join(SRC, '*controller.cpp')) +
                       _glob.glob(os.path.join(SRC, 'selectionquery.*'))))
if len(r17_files) < R17_FLOOR:
    failures.append(f"R17 cannot run: {len(r17_files)} controller files found (floor {R17_FLOOR}) — a controller "
                    "was renamed or moved; fix the glob before trusting the tree")
for path in r17_files:
    scanned['R17'] = scanned.get('R17', 0) + 1
    rel = os.path.relpath(path, SRC)
    via = _r17_chain(path)
    if via:
        failures.append(f"R17 a controller reaches the composition root: {via} — a controller sees the "
                        "coordinator through the seams it is handed (INavigationHost, ICoreView, IOverlayHost, "
                        "...), never through core.h or the window")
    for lineno, line in enumerate(_r17_code(text_of(path)).splitlines(), 1):
        named = re.search(r'\b(MW|Core)\b', line)
        if named:
            failures.append(f"R17 a controller names {named.group(1)}: {rel}:{lineno} — ask through a seam instead")

# R18 static decode consumes captured bytes. Classification, EXIF, pixels and
# ICO must not quietly regain independent source-file opens. EditJob hashes
# that same input before a fresh decode; its separate source-change recheck
# uses readShared, never a path decoder. Thumbnail source decoding and animation
# have the same boundary. Saving consumes captured metadata and assembles its
# output in memory before commit; only a video's temporary frame stays by path.
R18_ANIMATION_FILES = {'sourcecontainers/imageanimated.h', 'sourcecontainers/imageanimated.cpp'}
R18_FILES = R18_ANIMATION_FILES | {
    'sourcecontainers/documentinfo.h', 'sourcecontainers/documentinfo.cpp',
    'sourcecontainers/imagestatic.h', 'sourcecontainers/imagestatic.cpp',
    'utils/imagefactory.h', 'utils/imagefactory.cpp',
    'components/editjob.h', 'components/editjob.cpp',
}
_R18_PATH_DOORS = re.compile(
    r'\b(?:QFile|QIcon|QMovie|QPixmap|CreateFile[AW]?|fopen|_wfopen)\b|'
    r'\bstd::(?:ifstream|fstream)\b|'
    r'\b(?:setFileName|mimeTypeForFile)\s*\(')
_R18_READER = re.compile(r'\bQImageReader\s+(?:\*\s*)?\w+\s*[({]\s*(\S)|'
                         r'\bQImageReader\s*[({]\s*(\S)|'
                         r'\bstd::make_unique\s*<\s*QImageReader\s*>\s*\(\s*(\S)')
_R18_MOVIE = re.compile(r'\bQMovie\s+(?:\*\s*)?\w+\s*[({]\s*(\S)|'
                        r'\bQMovie\s*[({]\s*(\S)|'
                        r'\bstd::make_(?:unique|shared)\s*<\s*QMovie\s*>\s*\(\s*(\S)')
_R18_EXIV_OPEN = re.compile(r'\bExiv2::ImageFactory::open\s*\(\s*')
_R18_MEMORY = re.compile(r'reinterpret_cast\s*<\s*const\s+Exiv2::byte\s*\*\s*>')
_R18_IMAGE_PATH = re.compile(r'\bQImage\s+(?:\*\s*)?\w+\s*[({]\s*(?:m_path|path|fileName|filePath)\b|'
                             r'\bQImage\s*[({]\s*(?:m_path|path|fileName|filePath)\b', re.I)
_R18_FACTORY_PATH = re.compile(r'\bImageFactory::createImage\s*\(\s*(?:m_path|path|fileName|filePath)\b', re.I)


def _r18_opens(text, animation=False):
    code = _r17_code(text)
    hits = [(hit.start(), 'path-based content reader') for hit in _R18_PATH_DOORS.finditer(code)
            if not (animation and hit.group(0) == 'QMovie')]
    if animation:
        for hit in _R18_MOVIE.finditer(code):
            if (hit.group(1) or hit.group(2) or hit.group(3)) not in {'&', ')', '}'}:
                hits.append((hit.start(), 'QMovie must not reopen the source'))
    for hit in _R18_READER.finditer(code):
        if (hit.group(1) or hit.group(2) or hit.group(3)) != '&':
            hits.append((hit.start(), 'QImageReader must receive a buffer device'))
    for hit in _R18_EXIV_OPEN.finditer(code):
        if not _R18_MEMORY.match(code, hit.end()):
            hits.append((hit.start(), 'Exiv2 must receive encoded bytes'))
    hits.extend((hit.start(), 'QImage must not reopen the source') for hit in _R18_IMAGE_PATH.finditer(code))
    hits.extend((hit.start(), 'ImageFactory must receive the captured source')
                for hit in _R18_FACTORY_PATH.finditer(code))
    return [(code.count('\n', 0, pos) + 1, reason) for pos, reason in sorted(hits)]


def _r18_recaptures(text, static_save=False):
    code = _r17_code(text)
    if static_save:
        save = re.search(r'\bImageStatic::save\s*\(.*?^}', code, re.S | re.M)
        if save:
            # The synchronous save captures its metadata before encoding. This
            # exception must not admit a second capture in the static decoder.
            allowed = re.sub(r'\bFileOperations::readShared\s*\(\s*m_path\s*,', '', save.group(0))
            code = code[:save.start()] + allowed + code[save.end():]
    return bool(re.search(r'\bFileOperations::readShared\s*\(', code))


# Pin both sides of the scanner: the old doors must be heard, while the
# replacement and harmless metadata/output calls must not be mistaken for I/O.
for snippet in ('QFile file(path);', 'QIcon icon(path);', 'QImageReader reader(path, format);',
                'auto reader = new QImageReader(path);', 'std::make_unique<QImageReader>(path);',
                'reader.setFileName(path);',
                'db.mimeTypeForFile(path);', 'Exiv2::ImageFactory::open(path.toStdString());',
                'Exiv2::ImageFactory::open(dest.toStdString());',
                'QImage pixels(path, format);', 'ImageFactory::createImage(path, false, policy);'):
    if not _r18_opens(snippet):
        failures.append(f'R18 scanner missed a source-open fixture: {snippet}')
for snippet in ('QBuffer buffer; QImageReader reader(&buffer, format);',
                'std::make_unique<QImageReader>(&buffer, format);',
                'db.mimeTypeForFileNameAndData(name, bytes);',
                'Exiv2::ImageFactory::open(reinterpret_cast<const Exiv2::byte *>(bytes.constData()), bytes.size());',
                'QFileInfo file(path); FileOperations::saveWithBackup(image, path, quality);',
                'QSaveFile output(dest); output.write(bytes); output.commit();',
                'ImageFactory::createImage(std::move(*source), false, policy);'):
    if _r18_opens(snippet):
        failures.append(f'R18 scanner rejected an in-memory/metadata/output fixture: {snippet}')
for snippet in ('QMovie movie(path);', 'QMovie(path);', 'new QMovie(path);',
                'std::make_shared<QMovie>(path);', 'std::make_unique<QMovie>(path);',
                'movie.setFileName(path);', 'QImage image(path);', 'QImageReader reader(path);'):
    if not _r18_opens(snippet, animation=True):
        failures.append(f'R18 scanner missed an animation source-open fixture: {snippet}')
for snippet in ('#include <QMovie>\nstd::shared_ptr<QMovie> getMovie();',
                'QMovie movie; QMovie other(&buffer);', 'new QMovie();',
                'std::make_shared<QMovie>(); movie->setDevice(buffer);',
                'QBuffer buffer; QImageReader reader(&buffer, format);'):
    if _r18_opens(snippet, animation=True):
        failures.append(f'R18 scanner rejected a buffer-backed animation fixture: {snippet}')
for snippet, rejected in (
        ('bool ImageStatic::save() { FileOperations::readShared(m_path, result);\n}', False),
        ('void ImageStatic::load() { FileOperations::readShared(m_path, result);\n}', True),
        ('bool ImageStatic::save() { FileOperations::readShared(otherPath, result);\n}', True),
        ('bool ImageStatic::save() { FileOperations::readShared(m_path, result);\n}\n'
         'void ImageStatic::load() { FileOperations::readShared(m_path, result);\n}', True)):
    if _r18_recaptures(snippet, static_save=True) != rejected:
        failures.append(f'R18 scanner misplaced a synchronous save capture: {snippet}')
for rel in sorted(R18_FILES):
    path = os.path.join(SRC, rel)
    if not os.path.isfile(path):
        failures.append(f'R18 cannot run: {rel} moved — update the decode boundary before trusting the rule')
        continue
    scanned['R18'] = scanned.get('R18', 0) + 1
    text = text_of(path)
    for lineno, reason in _r18_opens(text, animation=rel in R18_ANIMATION_FILES):
        failures.append(f'R18 {rel}:{lineno}: {reason} — consume the captured bytes instead')
    if rel not in {'sourcecontainers/documentinfo.cpp', 'components/editjob.cpp'} and _r18_recaptures(
            text, static_save=rel == 'sourcecontainers/imagestatic.cpp'):
        failures.append(f'R18 {rel}: source capture belongs to DocumentInfo::capture, not another decode read')

# Only the source decoder belongs to this boundary. The video helper reads an
# mpv-created temporary PNG and must not be mistaken for a source path reader.
thumb_rel = 'components/thumbnailer/thumbnailerrunnable.cpp'
thumb_code = _r17_code(text_of(os.path.join(SRC, thumb_rel)))
thumb_decode = re.search(r'\bThumbnailerRunnable::createThumbnail\s*\([^)]*\)\s*\{.*?^}',
                         thumb_code, re.S | re.M)
if not thumb_decode:
    failures.append(f'R18 {thumb_rel}: source decoder moved — update its boundary before trusting the rule')
else:
    scanned['R18'] += 1
    line_offset = thumb_code.count('\n', 0, thumb_decode.start())
    for lineno, reason in _r18_opens(thumb_decode.group(0)):
        failures.append(f'R18 {thumb_rel}:{line_offset + lineno}: {reason} — consume the captured bytes instead')

# The save pipeline may write QSaveFile, but Exiv2 only sees captured source
# and encoded output bytes. Do not scan unrelated file operations or grant an
# output-path exception to Exiv2: there is no post-commit metadata writer.
save_rel = 'utils/fileoperations.cpp'
save_code = _r17_code(text_of(os.path.join(SRC, save_rel)))
for name in ('saveWithBackup', 'carryMetadata'):
    save_function = re.search(r'\bFileOperations::' + name + r'\s*\(.*?^}', save_code, re.S | re.M)
    if not save_function:
        failures.append(f'R18 {save_rel}: {name} moved — update the save input boundary before trusting the rule')
        continue
    line_offset = save_code.count('\n', 0, save_function.start())
    for lineno, reason in _r18_opens(save_function.group(0)):
        failures.append(f'R18 {save_rel}:{line_offset + lineno}: {reason} — prepare captured input before commit')
    if _r18_recaptures(save_function.group(0)):
        failures.append(f'R18 {save_rel}: {name} must receive an already captured metadata input')
scanned['R18'] += 1

# R19 one gtest main. Every GoogleTest binary enters through
# tests/qt_gtest_main.cpp, linked via QIMGV_GTEST_TARGETS. Fifteen hand-copied
# mains meant test-wide setup (a logging rule, a watchdog) had no single place
# to live, and a copy that drifted (another application type, a pre-run step)
# was invisible beside fourteen that did not. A binary's own pre-run step is a
# ::testing::Environment, not a second main. Programs that are not gtest
# binaries (flipbench, the C-ABI contract test) keep their own main and are
# recognized by not touching RUN_ALL_TESTS/InitGoogleTest.
R19_MAIN = re.compile(r'^\s*int\s+main\s*\(', re.M)
R19_GTEST = re.compile(r'\b(RUN_ALL_TESTS|InitGoogleTest)\b')
R19_OWNER = 'tests/qt_gtest_main.cpp'
r19_owner_seen = False
for path, rel in sources():
    if not rel.startswith('tests/'):
        continue
    code = _r17_code(text_of(path))
    if not R19_MAIN.search(code):
        continue
    scanned['R19'] = scanned.get('R19', 0) + 1
    if rel.replace('\\', '/') == R19_OWNER:
        # the owner must carry BOTH calls: matching either one let a main that
        # lost RUN_ALL_TESTS (and so runs nothing) pass as the entry point
        r19_owner_seen = all(re.search(rf'\b{w}\b', code) for w in ('RUN_ALL_TESTS', 'InitGoogleTest'))
        continue
    if R19_GTEST.search(code):
        failures.append(f"R19 a second gtest main: {rel} — every gtest binary enters through {R19_OWNER}; "
                        "put a binary's pre-run step in a ::testing::Environment")
if not r19_owner_seen:
    failures.append(f"R19 cannot run: {R19_OWNER} defines no gtest main — the shared entry point moved or "
                    "changed shape; fix the rule before trusting the tree")

if failures:
    print("architecture violations:")
    for f in failures:
        print("  ", f)
    sys.exit(1)
print("architecture rules OK — " + ", ".join(f"{k} ({scanned.get(k, 0)} files)" for k in sorted(scanned)))
