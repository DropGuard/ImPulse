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
    # Share source roots with the format rule and yield paths relative to src.
    # Plugin paths remain available to vocabulary checks without matching the
    # layer-specific prefixes below.
    for path, rel in tree_scope.sources(repo_relative=False):
        yield path, rel

def text_of(path):
    return open(path, encoding='utf-8', errors='replace').read()

failures = []
scanned = {}

# R1, R3, R16 and the include half of R17 are enforced by layer include roots
# and compile checks (LAYER_ROOTS / LAYER_COMPILE). R20 rejects include
# spellings that bypass those roots.

# Rule 2 limits engine C ABI references to its bridge and utility adapters.
# Header-root checks catch direct includes; this vocabulary scan also catches
# exposed FFI types and transitive references in public headers and comments.
ALLOWED_FFI_CALLERS = {
    'engine_access/components/directorymanager/enginebridge.cpp',
    'engine_seam/engineoperations.cpp',
    'engine_adapters/utils/metaprobe.cpp',
    'engine_adapters/utils/resample.cpp',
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

# R4 is enforced at runtime by Settings' UI-thread guard on every accessor.

# Rule 22 is a file-level discipline, not thread/call-graph analysis:
# capture ambient settings/display state at the UI dispatch boundary; worker
# files consume values, even in constructors that happen to run on the UI thread.
# The value header has no capture API. The model still has a shared include
# root, so a compiler boundary cannot keep jobs from including the new dispatch
# header. Restrict capture vocabulary/includes to dispatch .cpp files plus the
# API itself, across ALL production sources (including shared headers). This
# also prevents transitive re-export through the value/backend headers.
# The runtime guard still checks the actual thread of captureLoadPolicy callers.
# Keep Qt's process-global allocation-limit setter in main.cpp, before workers
# start. Scan ALL production files for that setter, not just the worker scope.
# Tests can inspect the setter; comments and literals are not API use.
_R22_NON_CODE = re.compile(
    r'(?P<header>^[ \t]*#[ \t]*include[ \t]*"[^"\n]*")'
    r'|R"(?P<delimiter>[^ ()\\\t\r\n]{0,16})\(.*?\)(?P=delimiter)"'
    r'|"(?:\\[\s\S]|[^"\\])*"'
    r"|(?<![\w])(?:u8|[uUL])?'(?:\\[\s\S]|[^'\\\n])*'"
    r'|/\*.*?\*/|//(?:\\\n|[^\n])*(?:\n|$)', re.S | re.M)


def _r22_code(text):
    # One lexical pass: comment markers inside literals are not comments.
    # Spaces preserve token boundaries and newlines preserve diagnostics.
    return _R22_NON_CODE.sub(
        lambda m: m.group(0) if m.group('header') else re.sub(r'[^\n]', ' ', m.group(0)), text)


# The inventory is a reviewable minimum, not an allowlist: convention-matching
# new jobs/workers are scanned automatically and printed too. Missing inventory
# entries fail, so a move/rename cannot silently shrink the existing coverage.
R22_WORKER_STEMS = (
    'model/components/animationruntime',
    'model/components/editjob',
    'model/components/fullpixelsjob',
    'image_backend/components/imageexportjob',
    'model/components/savejob',
    'model/components/loader/loaderrunnable',
    'model/components/scaler/scalerrunnable',
    'model/components/thumbnailer/thumbnailerrunnable',
    'image_backend/components/workerpool/workerpool',
)
R22_REQUIRED_WORKERS = {stem + ext for stem in R22_WORKER_STEMS for ext in ('.cpp', '.h')}
R22_REQUIRED_WORKERS.update({'model/components/thumbnailer/thumbnailworker.cpp',
                             'model/components/thumbnailer/thumbnails_module.cpp',
                             'model/components/animationjob.cpp',
                             'model/components/playback_module.cpp',
                             'animation_decode/animationdecoder.cpp',
                             'engine_adapters/utils/fileprimitives.cpp',
                             'engine_adapters/utils/fileprimitives_module.cpp',
                             'image_backend/components/editdraftpersistence.cpp',
                             'image_backend/utils/imageartifact.h',
                             'image_backend/utils/pngencoding.cpp',
                             'image_backend/utils/pngoutput.cpp',
                             'image_backend/utils/pngoutput_module.cpp',
                             'model/components/fileops/fileoperationpaths.cpp',
                             'model/components/fileops/fileoperationrunner.cpp',
                             'model/sourcecontainers/imagestatic.cpp',
                             'model/utils/fileoperations.cpp',
                             'model/utils/files_module.cpp',
                             'model/components/cache/thumbnailcache.cpp',
                             'model/sourcecontainers/stilldecode.cpp',
                             'model/sourcecontainers/imageanimated.cpp',
                             'model/sourcecontainers/documentinfo.cpp',
                             'model/components/documentcapture.cpp',
                             'model/components/documentidentity.cpp',
                             'model/components/documents_module.cpp',
                             'model/utils/imagefactory.cpp',
                             'model/utils/imagelib.cpp',
                             'model/utils/pixels_module.cpp',
                             'model/utils/images_module.cpp'})
WORKER_CAPTURE_FILES = re.compile(r'(?:runnable|job|worker|workerpool)\.(?:cpp|h|hpp)$')
R22_CAPTURE_OWNERS = {
    'model/components/loadpolicycapture.h',
    'model/components/loadpolicycapture.cpp',
    'model/components/directorymodel.cpp',
    'model/components/documentoperations.cpp',
    'model/components/thumbnailer/thumbnailer.cpp',
    'model/components/fullpixelscoordinator.cpp',
}
_R22_CAPTURE = re.compile(r'\bcaptureLoadPolicy\b|\bloadpolicycapture\.h\b')
_R22_GUI = re.compile(r'\b(?:qGuiApp|qApp|QScreen|QGuiApplication|QPointer|QPixmap|QSettings|Settings|settings)\b')
_R22_SETTER = re.compile(r'\bsetAllocationLimit\s*\(')

# Exercise the lexer and predicates together: prose must not trip the rule,
# while real calls after literals/comments and in inactive branches still do.
for snippet, expected in (
    ('captureLoadPolicy(); QScreen *s; reader.setAllocationLimit(1);', (True, True, True)),
    ('#include "components/loadpolicycapture.h"', (True, False, False)),
    ('auto capture = &captureLoadPolicy;', (True, False, False)),
    ('// captureLoadPolicy() QScreen setAllocationLimit(1)\n', (False, False, False)),
    ('/* QScreen */ "captureLoadPolicy()"; R"tag(setAllocationLimit(1))tag";', (False, False, False)),
    ('"https://host/\\\"QScreen"; QGuiApplication::primaryScreen();', (False, True, False)),
    ("'\\\"'; captureLoadPolicy();", (True, False, False)),
    ('#if 0\nreader.setAllocationLimit(1);\n#endif', (False, False, True)),
    ('#include "QScreen"', (False, True, False)),
    ('QPointer<QObject> receiver; settings->value();', (False, True, False)),
    ('#include "settings.h"', (False, True, False)),
    ('/*\n#include "QScreen"\n*/', (False, False, False)),
    ("L'QScreen';", (False, False, False)),
):
    code = _r22_code(snippet)
    actual = tuple(bool(rule.search(code)) for rule in (_R22_CAPTURE, _R22_GUI, _R22_SETTER))
    if actual != expected:
        failures.append(f'R22 scanner self-check failed: {snippet!r}: {actual} != {expected}')

r22_workers = set()
r22_capture_owners = set()
for key in ('R22.capture', 'R22.gui', 'R22.allocation'):
    scanned[key] = 0
for path, rel in sources():
    if rel.startswith('tests/'):
        continue
    code = _r22_code(text_of(path))
    if rel in R22_CAPTURE_OWNERS:
        r22_capture_owners.add(rel)
    scanned['R22.allocation'] += 1
    scanned['R22.capture'] += 1
    worker = rel in R22_REQUIRED_WORKERS or WORKER_CAPTURE_FILES.search(rel)
    if worker:
        r22_workers.add(rel)
        scanned['R22.gui'] += 1
    for rule, enabled, reason in (
        (_R22_CAPTURE, rel not in R22_CAPTURE_OWNERS, 'capture API outside request dispatch — backend/shared headers expose only LoadPolicy values'),
        (_R22_GUI, worker, 'worker borrows GUI/settings/weak QObject state — carry immutable request values'),
        (_R22_SETTER, rel != 'main.cpp', 'allocation limit write outside startup owner — keep the process-global setter in main.cpp'),
    ):
        hit = rule.search(code) if enabled else None
        if hit:
            line = code.count('\n', 0, hit.start()) + 1
            failures.append(f'R22 {rel}:{line}: {reason}')
for missing in sorted(R22_CAPTURE_OWNERS - r22_capture_owners):
    failures.append(f'R22 capture owner missing: {missing} — update the dispatch boundary after a move/rename')
if not r22_workers:
    failures.append('R22 cannot run: worker scope is empty')
for missing in sorted(R22_REQUIRED_WORKERS - r22_workers):
    failures.append(f'R22 worker inventory missing: {missing} — update the scope after a move/rename')
print('R22 worker scope (' + str(len(r22_workers)) + ' files): ' + ', '.join(sorted(r22_workers)))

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

# The C header and Rust FFI constants are maintained in different languages.
# Rust compile-time assertions below the FFI constants already pin them to the
# backend values, so this check covers only the remaining header/FFI seam.
FILE_RESULT_HEADER = HEADER
FILE_RESULT_FFI = os.path.join(ROOT, 'engine/qimgv-engine-ffi/src/lib.rs')
FILE_RESULT_NAMES = (
    'SUCCESS', 'DESTINATION_FILE_EXISTS', 'DESTINATION_DIR_EXISTS',
    'SOURCE_NOT_WRITABLE', 'DESTINATION_NOT_WRITABLE', 'SOURCE_DOES_NOT_EXIST',
    'DESTINATION_DOES_NOT_EXIST', 'DIRECTORY_NOT_EMPTY', 'NOTHING_TO_DO',
    'SOURCE_NOT_REMOVED', 'OTHER_ERROR',
)
try:
    result_header = text_of(FILE_RESULT_HEADER)
    result_ffi = text_of(FILE_RESULT_FFI)
    header_table = {
        name: int(value) for name, value in re.findall(
            r'QIMGV_FILE_RESULT_(\w+)\s*=\s*(\d+)', result_header)
    }
    ffi_table = {
        name: int(value) for name, value in re.findall(
            r'QIMGV_FILE_RESULT_(\w+):\s*c_int\s*=\s*(\d+)', result_ffi)
    }
    scanned['R23'] = 2
    for name in FILE_RESULT_NAMES:
        values = (header_table.get(name), ffi_table.get(name))
        if any(value is None for value in values):
            failures.append(f'R23 file result code missing from header/FFI: {name}')
        elif len(set(values)) != 1:
            failures.append(f'R23 file result code disagrees for {name}: header/FFI={values}')
except OSError as error:
    failures.append(f'R23 cannot read the header/FFI file result code contract: {error}')

# Operation selectors cross the same boundary as result codes. The Rust FFI
# constants are compile-time pinned to the backend repr(i32) enums; compare the
# C header to those constants here, and the C++ adapter enum to the header with
# static_asserts in engineoperations.cpp.
FILE_OPERATION_FFI = os.path.join(ROOT, 'engine/qimgv-engine-ffi/src/file_ops.rs')
FILE_OPERATION_NAMES = (
    'DISPLACE_RENAME_NO_REPLACE', 'DISPLACE_BACKUP', 'DISPLACE_RESTORE',
    'TRANSFER_COPY', 'TRANSFER_MOVE', 'TRANSFER_RENAME',
)
try:
    operation_header = text_of(HEADER)
    operation_ffi = text_of(FILE_OPERATION_FFI)
    # Keep category in the key, matching the C constants without a second
    # string table that could accidentally conflate names across enum families.
    header_table = {
        f'{category}_{name}': int(value) for category, name, value in re.findall(
            r'QIMGV_FILE_(DISPLACE|TRANSFER)_(\w+)\s*=\s*(\d+)', operation_header)
    }
    ffi_table = {f'{category}_{name}': int(value) for category, name, value in re.findall(
        r'pub const QIMGV_FILE_(DISPLACE|TRANSFER)_(\w+): c_int\s*=\s*(\d+)', operation_ffi)}
    scanned['R24'] = 2
    for name in FILE_OPERATION_NAMES:
        values = (header_table.get(name), ffi_table.get(name))
        if any(value is None for value in values):
            failures.append(f'R24 file operation code missing from header/FFI: {name}')
        elif len(set(values)) != 1:
            failures.append(f'R24 file operation code disagrees for {name}: header/FFI={values}')
except OSError as error:
    failures.append(f'R24 cannot read the file operation code contract: {error}')

# Rule 6 is covered by Clazy's AST-based overridden-signal check in the full
# lint profile. A re-declared signal is distinct from its base member.

# R7 is enforced by DirectoryManager's private snapshot vectors: mutation is
# confined to its snapshot application path.

# Rule 8: the settings table is the only description of a setting's bounds.
# A raw QSettings read of a key the table declares bypasses the row's junk and
# range policy — which is how JPEGSaveQuality ended up saving at quality 0 on a
# corrupt config (QSettings applies its second argument only to a MISSING key,
# junk converts to 0, and 0 was inside the declared range). Keys whose accessor
# maps the stored value to something the row cannot express are listed here
# deliberately, the way R2 lists authorized FFI callers: adding a name to this
# set is the review, and the review has to be read.
TABLE_KEYS = set()
table_valid = False
table_path = os.path.join(SRC, 'base/preferences_module.cpp')
if os.path.exists(table_path):
    table = text_of(table_path)
    # Independently count declarations, parsed factory rows and the runtime
    # audit's list. A partial parse or an unlisted row must fail by name; a
    # numerical floor can stay green while several settings disappear.
    declaration = r'^\s*inline\s+constexpr\s+SettingDesc\s+(K_\w+)\s*='
    declared = re.findall(declaration, table, re.M)
    rows = re.findall(declaration + r'\s*[A-Za-z_]\w*\(\s*"([^"]+)"', table, re.M)
    row_names = [name for name, _ in rows]
    keys = [key for _, key in rows]
    audit = re.search(r'\bkAllSettings\s*\[\s*\]\s*=\s*\{(.*?)\};', table, re.S)
    listed = re.findall(r'&\s*(K_\w+)', audit.group(1)) if audit else []
    parsed_all = (bool(declared) and len(declared) == len(set(declared))
                  and len(row_names) == len(declared) and set(row_names) == set(declared))
    listed_all = len(listed) == len(declared) and set(listed) == set(declared)
    unique_keys = len(keys) == len(set(keys))
    if not parsed_all:
        failures.append('R8 cannot run: SettingDesc declarations and parsed rows differ; '
                        f'unparsed={sorted(set(declared) - set(row_names))}')
    if not listed_all:
        failures.append('R8 settings audit list differs from declarations: '
                        f'missing={sorted(set(declared) - set(listed))}, '
                        f'extra={sorted(set(listed) - set(declared))}, '
                        f'entries={len(listed)}, declarations={len(declared)}')
    if not unique_keys:
        failures.append('R8 duplicate SettingDesc keys')
    table_valid = parsed_all and listed_all and unique_keys
    TABLE_KEYS = set(keys)
else:
    failures.append('R8 cannot run: preferences_module.cpp is missing')
RAW_BYPASS = re.compile(r'(?:settingsConf|stateConf|themeConf)->(?:value|setValue)\(\s*"([^"]+)"')
MAPPING_EXEMPT = {
    'panelPosition',  # maps a string to an enum member, else-branch is the default
}
settings_path = os.path.join(SRC, 'base/settings.cpp')
if table_valid and os.path.exists(settings_path):
    scanned['R8'] = scanned.get('R8', 0) + 1
    for lineno, line in enumerate(text_of(settings_path).splitlines(), 1):
        for key in RAW_BYPASS.findall(line):
            if key in TABLE_KEYS and key not in MAPPING_EXEMPT:
                failures.append(f"R8 table key read raw: settings.cpp:{lineno} uses \"{key}\" "
                                "through QSettings directly — go through load/store and its row")

# R9's single-Thumbnailer invariant is enforced by the runtime constructor guard.

# R10's function-name inventory was replaced by watcher behavior tests; helper
# names are not a stable architecture boundary.

# Rule 11 keeps key handling within the reviewed keyboard-policy entry points.
ALLOWED_KEY_DOORS = {
    'widgets/gui/contextmenu.cpp',                   # popup: item navigation, no forwarding
    'widgets/gui/folderview/foldergridview.cpp',     # widget-standard grid navigation
    'widgets/gui/folderview/treeviewcustom.cpp',     # widget-standard tree navigation
    'widgets/gui/folderview/fvoptionspopup.cpp',     # Esc-only popup
    'widgets/gui/crop/croppanel.cpp',    # modal editing surface: crop workflow keys
    'widgets/gui/crop/cropoverlay.cpp',          # crop workflow keys
    'widgets/gui/overlays/renameoverlay.cpp',        # modal input with a curated passthrough
    'widgets/gui/overlays/copyoverlay.cpp',          # modal surface with its own per-destination hotkeys
    'widgets/gui/overlays/saveconfirmoverlay.cpp',   # modal prompt: its three answers + Esc, rest to the action system
    'widgets/gui/dialogs/resizedialog.cpp',          # modal dialog: Enter applies, Esc rejects
    'widgets/gui/customwidgets/styledcombobox.cpp',  # input routing (ignore-all)
    'widgets/gui/customwidgets/spinboxinputfix.cpp', # numeric input guard
    'widgets/gui/customwidgets/keysequenceedit.cpp', # the keymap's capture device
}
for path, rel in sources():
    if rel.startswith('tests/'):
        continue
    scanned['R11'] = scanned.get('R11', 0) + 1
    if '::keyPressEvent(' in text_of(path) and rel not in ALLOWED_KEY_DOORS:
        failures.append(f"R11 unauthorized key door: {rel} (add to ALLOWED_KEY_DOORS only after review)")

# Rule 11b keeps ShortcutOverride claims within the same reviewed policy
# boundary as keyPressEvent handlers.
ALLOWED_OVERRIDE_DOORS = {
    'widgets/gui/overlays/saveconfirmoverlay.cpp',   # the walk/view/exit keys are the prompt's to consume
    'widgets/gui/overlays/copyoverlay.cpp',          # digits 1-9 are its per-destination hotkeys
    'widgets/gui/crop/cropoverlay.cpp',              # protect the selection from navigation and exit
    'widgets/gui/crop/croppanel.cpp',                # Enter/Esc belong to crop even with focus in the side panel
    'widgets/gui/customwidgets/spinboxinputfix.cpp', # the spin box owns its editing keys (arrows included)
    'widgets/gui/contextmenu.cpp',                   # popup: owns its keyboard outright
    'widgets/gui/folderview/fvoptionspopup.cpp',     # popup: owns its keyboard outright
    'widgets/gui/customwidgets/keysequenceedit.cpp', # the capture device takes every raw key
    'widgets/gui/overlays/renameoverlay.cpp',        # filter on the focused line edit; exit chords pass through
    'widgets/gui/folderview/treeviewcustom.cpp',     # the tree owns its keys (navigation + search)
    'widgets/gui/customwidgets/styledcombobox.cpp',  # ignore-all routing: every key must be delivered to be ignored
}
for path, rel in sources():
    if rel.startswith('tests/'):
        continue
    scanned['R11b'] = scanned.get('R11b', 0) + 1
    if 'QEvent::ShortcutOverride' in text_of(path) and rel not in ALLOWED_OVERRIDE_DOORS:
        failures.append(f"R11b unauthorized ShortcutOverride claim: {rel} (add to ALLOWED_OVERRIDE_DOORS "
                        "only after review)")

# R12 action registration is checked by Core tests and connectAction's runtime
# guard. Default binding names and scope collisions are compile-time assertions
# beside the tables in actions_table.cpp.

# Rule 13 rejects tests that spawn their own executable and recursively
# re-enter the suite. gtest_discover_tests gives each case a private process;
# QProcess remains valid for launching helper processes.
for path, rel in sources():
    if not rel.startswith('tests/'):
        continue
    text = text_of(path)
    if 'applicationFilePath' not in text:
        continue
    scanned['R13'] = scanned.get('R13', 0) + 1
    failures.append(f"R13 self-spawn: {rel} launches its own executable "
                    "(QCoreApplication::applicationFilePath) — a test that re-runs the "
                    "suite re-enters itself and spawns again. "
                    "Per-test process isolation is gtest_discover_tests' job now")

# Rule 14 rejects QTest assertions in GoogleTest sources in every preprocessor
# branch; header poison only sees code enabled on the current platform.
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

# Thumbnail views are QListViews over a model; rows are data, not scene items.

# R17 controller boundary, the name half: the controllers Core composes, and
# the selection query they share, name neither MW nor Core in code; they see
# the coordinator through the seams it hands them. The include half (no chain
# of includes reaches core.h or gui/mainwindow.h) is the build's: the
# controllers compile against widgets_api and no root above it. The
# set is every src/*controller.{h,cpp} plus selection*, globbed so a new
# controller is covered the day it lands; the floor is the "rule went blind"
# alarm.
import glob as _glob


def _r17_code(text):
    # comments and string literals are prose, not a dependency; newlines are
    # kept so the line numbers stay the file's own
    blank = lambda m: re.sub(r'[^\n]', ' ', m.group(0))
    text = re.sub(r'/\*.*?\*/', blank, text, flags=re.S)
    text = re.sub(r'"(?:\\.|[^"\\\n])*"', '""', text)
    return re.sub(r'//[^\n]*', '', text)


R17_FLOOR = 11  # Four controllers plus the selection context, module and implementation
r17_files = sorted(set(_glob.glob(os.path.join(SRC, 'controllers', '*controller.h')) + _glob.glob(os.path.join(SRC, 'controllers', '*controller.cpp')) +
                       _glob.glob(os.path.join(SRC, 'controllers', 'selection*'))))
if len(r17_files) < R17_FLOOR:
    failures.append(f"R17 cannot run: {len(r17_files)} controller files found (floor {R17_FLOOR}) — a controller "
                    "was renamed or moved; fix the glob before trusting the tree")
for path in r17_files:
    scanned['R17'] = scanned.get('R17', 0) + 1
    rel = os.path.relpath(path, SRC)
    for lineno, line in enumerate(_r17_code(text_of(path)).splitlines(), 1):
        named = re.search(r'\b(MW|Core)\b', line)
        if named:
            failures.append(f"R17 a controller names {named.group(1)}: {rel}:{lineno} — ask through a seam instead")

# R19 is enforced by the shared OBJECT-library test main and the discovery and
# environment checks in TEST_ENV_REACHES_EVERY_CASE.

# R20 rejects relative traversal, absolute and macro includes that bypass the
# project include roots. Tests are not production layers and link the stack.
R20_INCLUDE = re.compile(r'^\s*#\s*include\b\s*(?:"([^"]*)"|<([^>]*)>|(\S.*))')


def _r20_reason(line):
    m = R20_INCLUDE.match(line)
    if not m:
        return None
    if m.group(3) is not None:
        return 'a macro include hides the header name'
    name = (m.group(1) if m.group(1) is not None else m.group(2)).replace('\\', '/')
    if '..' in name.split('/'):
        return "a '../' segment walks out of the file's directory, past the include roots"
    if name.startswith('/') or re.match(r'^[A-Za-z]:', name):
        return 'an absolute path bypasses the include roots'
    return None


for snippet, bad in (('#include "gui/x.h"', False), ('#include <QWidget>', False),
                     ('#include "dir..name/x.h"', False), ('#include_next <x.h>', False),
                     ('#include "../app/core.h"', True), ('#  include "a/../b.h"', True),
                     ('#include <../x.h>', True), ('#include "/abs/x.h"', True),
                     ('#include "C:/x.h"', True), ('#include HEADER', True)):
    if (_r20_reason(snippet) is not None) != bad:
        failures.append(f'R20 scanner misjudged: {snippet}')
for path, rel in sources():
    if rel.startswith('tests/'):
        continue
    scanned['R20'] = scanned.get('R20', 0) + 1
    for lineno, line in enumerate(text_of(path).splitlines(), 1):
        why = _r20_reason(line)
        if why:
            failures.append(f"R20 {rel}:{lineno}: {why}; name the header from its layer's include root")

# R21: animation decoding is private to the model's worker-side backend. GUI
# layers receive immutable images and an AnimationSession; a forward declaration
# must not smuggle a live codec or a GUI-only pixmap into the frame-value API.
# Include isolation enforces the decoder API root, while this vocabulary check
# also catches Qt's globally visible codec headers and forward declarations.
_r21_codec = re.compile(r'\b(?:QMovie|QImageReader|QBuffer|AnimationDecoder)\b')
_r21_value = re.compile(r'\b(?:QMovie|QImageReader|QBuffer|QPixmap|QObject)\b')
for path, rel in sources():
    if rel.startswith(('widgets/', 'widgets_api/')):
        forbidden = _r21_codec
    elif rel == 'base/animation/animationtypes.h':
        forbidden = _r21_value
    else:
        continue
    scanned['R21'] = scanned.get('R21', 0) + 1
    text = text_of(path)
    code = _r17_code(text)
    for lineno, line in enumerate(code.splitlines(), 1):
        if forbidden.search(line):
            failures.append(f'R21 {rel}:{lineno}: animation codecs stay in the worker-side backend')
    for lineno, line in enumerate(text.splitlines(), 1):
        include = R20_INCLUDE.match(line)
        header = (include.group(1) or include.group(2) or '') if include else ''
        if forbidden.search(header):
            failures.append(f'R21 {rel}:{lineno}: forbidden live-codec header in animation value/GUI layer')
if scanned.get('R21', 0) < 10:
    failures.append('R21: GUI/value scope unexpectedly empty')

if failures:
    print("architecture violations:")
    for f in failures:
        print("  ", f)
    sys.exit(1)
print("architecture rules OK — " + ", ".join(f"{k} ({scanned.get(k, 0)} files)" for k in sorted(scanned)))

# Codec adapter is the only production owner of third-party C++ codec types.
CODEC_VOCABULARY = re.compile(r'\b(?:Exiv2|cv|QtOcv)::|^\s*#\s*include\s*[<"](?:exiv2/|opencv2/)', re.M)
def codec_bypass(text):
    return CODEC_VOCABULARY.search(_r22_code(text)) is not None

for snippet, forbidden in [('#include <exiv2/exiv2.hpp>', True), ('cv::Mat image;', True),
                           ('Exiv2::Image image;', True), ('// cv::Mat image;', False),
                           ('CodecAdapter::exifTags(bytes);', False)]:
    if codec_bypass(snippet) != forbidden:
        print('codec boundary scanner self-check failed:', snippet)
        sys.exit(1)
codec_failures = []
for path, rel in sources():
    if not rel.startswith(('tests/', 'codec_adapter/')) and codec_bypass(text_of(path)):
        codec_failures.append(rel)
if codec_failures:
    print('third-party codec vocabulary outside adapter:', ', '.join(codec_failures))
    sys.exit(1)
print('codec adapter vocabulary boundary holds')

# The no-EH target's closed API is allocation-free. Include-root compilation
# prevents project-layer bypass; this small vocabulary rule also prevents a
# caller already authorized for the probe ABI from bypassing file/PNG delivery.
SEAM_ABI = re.compile(r'\bqimgv_(?:file_|png_)\w*')
for snippet, forbidden in [('qimgv_file_transfer();', True), ('qimgv_png_text_keys();', True),
                           ('// qimgv_file_transfer();', False), ('EngineSeam::transfer();', False)]:
    if bool(SEAM_ABI.search(_r22_code(snippet))) != forbidden:
        print('seam ABI scanner self-check failed:', snippet)
        sys.exit(1)
for path, rel in sources():
    if not rel.startswith(('tests/', 'engine_seam/')) and SEAM_ABI.search(_r22_code(text_of(path))):
        print('file/PNG ABI bypasses no-EH protocol:', rel)
        sys.exit(1)
print('file/PNG ABI belongs to the no-EH seam')

# Scaling's worker may not regain access to the Image model via a declaration
# or include. Other jobs decode their own Image values, so this is deliberately
# scoped to the scaler rather than a whole-application type ban.
SCALER_MODEL = re.compile(r'\b(?:Image|ScalerRequest)\b|sourcecontainers/image\.h|scalerrequest\.h')
for snippet, forbidden in [('std::shared_ptr<Image> source;', True),
                           ('#include "scalerrequest.h"', True),
                           ('std::shared_ptr<const QImage> source;', False)]:
    if bool(SCALER_MODEL.search(_r22_code(snippet))) != forbidden:
        print('scaler snapshot scanner self-check failed:', snippet)
        sys.exit(1)
for suffix in ('.cpp', '.h'):
    rel = 'model/components/scaler/scalerrunnable' + suffix
    if SCALER_MODEL.search(_r22_code(text_of(os.path.join(SRC, rel)))):
        print('scaler worker borrows model state:', rel)
        sys.exit(1)
print('scaler worker consumes pixel snapshots')
