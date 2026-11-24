#!/usr/bin/env python3
# Every text-mode I/O boundary in the tree's Python names its encoding.
#
# Python's default text encoding is the locale's: UTF-8 on the Linux box,
# cp936 (GBK) on the zh-CN Windows box. The tree's own files are UTF-8 and
# carry non-ASCII punctuation, so a bare open() reads fine on one dev platform
# and dies on the other. It happened twice. 49eabba7 fixed eight opens in
# lint.py after the gate died on its baseline and wrote the rule into a
# comment at the top of that file; two days later 4a11e02b added
# lint_jobs_test.py with a bare open(LINT_PY), and it went red on the next
# Windows run and nowhere else. A comment in one file does not reach the next.
#
# Two layers. This one is static: it reads the AST, so a branch that never
# runs on Linux (a /proc read, an os.name == 'nt' arm) is checked anyway. The
# ctest environment adds the runtime one (PEP 597): PYTHONWARNDEFAULTENCODING=1
# with EncodingWarning raised as an error, inherited by child interpreters,
# which catches what an AST cannot name - a mode or a kwarg passed in a
# variable, a **kwargs splat, a library call made on our behalf.
#
# Text mode, for this rule:
#   open() / io.open() whose mode has no 'b' (no mode at all is 'r', text)
#   .read_text() / .write_text() on any receiver
#   subprocess run/Popen/check_output/call/check_call with text= or
#     universal_newlines= set
#   io.TextIOWrapper(), and the tempfile constructors given a text mode
# Each must pass encoding=. A mode that is not a literal counts as text: the
# rule cannot prove it binary, and a needless encoding= costs nothing.
import ast, os, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

# Not the tree's own Python: VCS state, every build tree (build, build-asan,
# build-clazy, build-release all start with "build"), cargo output, vendored
# code, hidden directories.
SKIP_DIRS = {'.git', 'target', '3rdparty', '__pycache__'}

SUBPROCESS = {'subprocess.run', 'subprocess.Popen', 'subprocess.check_output', 'subprocess.call',
              'subprocess.check_call'}
TEMPFILES = {'tempfile.TemporaryFile', 'tempfile.NamedTemporaryFile', 'tempfile.SpooledTemporaryFile'}


def owned_python():
    for dirpath, dirnames, filenames in os.walk(ROOT):
        dirnames[:] = sorted(d for d in dirnames
                             if d not in SKIP_DIRS and not d.startswith('build') and not d.startswith('.'))
        for f in sorted(filenames):
            if f.endswith('.py'):
                path = os.path.join(dirpath, f)
                yield path, os.path.relpath(path, ROOT).replace(os.sep, '/')


def dotted(node):
    if isinstance(node, ast.Name):
        return node.id
    if isinstance(node, ast.Attribute):
        base = dotted(node.value)
        return f'{base}.{node.attr}' if base else None
    return None


def keyword(call, name):
    for k in call.keywords:
        if k.arg == name:
            return k.value
    return None


def names_encoding(call, positional_index=None):
    if keyword(call, 'encoding') is not None:
        return True
    if positional_index is not None and len(call.args) > positional_index:
        return True
    # a **kwargs splat may carry it; the runtime layer answers for that case
    return any(k.arg is None for k in call.keywords)


def text_mode(mode, default_text):
    if mode is None:
        return default_text
    if isinstance(mode, ast.Constant) and isinstance(mode.value, str):
        return 'b' not in mode.value
    return True  # not a literal: cannot be proved binary


def set_true(node):
    if node is None:
        return False
    if isinstance(node, ast.Constant):
        return bool(node.value)
    return True  # a variable: may be true


def violations(tree):
    for call in ast.walk(tree):
        if not isinstance(call, ast.Call):
            continue
        name = dotted(call.func)
        attr = call.func.attr if isinstance(call.func, ast.Attribute) else None
        what = None
        if name in ('open', 'io.open'):
            mode = keyword(call, 'mode') or (call.args[1] if len(call.args) > 1 else None)
            if text_mode(mode, True) and not names_encoding(call, positional_index=3):
                what = f'{name}() in text mode'
        elif attr in ('read_text', 'write_text'):
            if not names_encoding(call):
                what = f'.{attr}()'
        elif name in SUBPROCESS:
            if (set_true(keyword(call, 'text')) or set_true(keyword(call, 'universal_newlines'))) \
                    and not names_encoding(call):
                what = f'{name}(text=True)'
        elif name == 'io.TextIOWrapper':
            if not names_encoding(call, positional_index=1):
                what = 'io.TextIOWrapper()'
        elif name in TEMPFILES:
            mode = keyword(call, 'mode') or (call.args[0] if call.args else None)
            if text_mode(mode, False) and not names_encoding(call):
                what = f'{name}() in text mode'
        if what:
            yield call.lineno, what


# The matcher proves itself first: a rule whose patterns rotted would pass
# every file, and look exactly like a clean tree.
SELF_CHECK = {
    "open(p)": 1,
    "open(p, 'w')": 1,
    "open(p, mode)": 1,
    "open(p, 'rb')": 0,
    "open(p, encoding='utf-8')": 0,
    "open(p, 'r', -1, 'utf-8')": 0,
    "io.open(p, 'a')": 1,
    "os.open(p, 0)": 0,
    "json.load(open(p))": 1,
    "Path(p).read_text()": 1,
    "Path(p).write_text(s, encoding='utf-8')": 0,
    "subprocess.run(c, text=True)": 1,
    "subprocess.run(c, capture_output=True)": 0,
    "subprocess.run(c, text=True, encoding='utf-8')": 0,
    "subprocess.Popen(c, universal_newlines=True)": 1,
    "io.TextIOWrapper(b)": 1,
    "tempfile.NamedTemporaryFile()": 0,
    "tempfile.NamedTemporaryFile('w')": 1,
}

failures = []
for snippet, want in SELF_CHECK.items():
    got = len(list(violations(ast.parse(snippet))))
    if got != want:
        failures.append(f'self-check: {snippet!r} gave {got} finding(s), want {want} (the matcher rotted)')

scanned = 0
for path, rel in owned_python():
    scanned += 1
    with open(path, encoding='utf-8') as f:
        source = f.read()
    try:
        tree = ast.parse(source, filename=rel)
    except SyntaxError as e:
        failures.append(f'{rel}:{e.lineno}: does not parse: {e.msg}')
        continue
    for line, what in violations(tree):
        failures.append(f'{rel}:{line}: {what} without encoding= '
                        '(the default is the locale codepage: cp936 on the Windows box)')
if scanned == 0:
    failures.append('no Python file found: the walk rotted')

for f in failures:
    print('FAIL', f)
print(f'encoding rules: {scanned} files, {len(failures)} failure(s)')
sys.exit(1 if failures else 0)
