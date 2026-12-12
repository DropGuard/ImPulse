#!/usr/bin/env python3
"""Build and verify the x64 Windows installer from an existing clang64 build.

The windows-package CMake target is the shared local/CI release entry. The
ordinary project gate runs separately; packaging never repeats it.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import uuid

from release_version import release_version
from release_notices import write_rust_notices
from windows_native_smoke import check_native_window

ROOT = Path(__file__).resolve().parents[1]
APP_ID = '{DDBE22B8-6761-45B0-BE73-D27A2D778580}'


def run(*args, env=None, cwd=None, timeout=180) -> str:
    result = subprocess.run([str(arg) for arg in args], check=False, text=True, encoding='utf-8',
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            env=env, cwd=cwd, timeout=timeout)
    if result.returncode:
        raise RuntimeError(f'Command failed ({result.returncode}): {args}\n'
                           f'{result.stdout}\n{result.stderr}')
    return result.stdout.strip()


def tool(*names: str) -> Path:
    for name in names:
        executable = shutil.which(name)
        if executable:
            return Path(executable).resolve()
    raise RuntimeError(f'Required packaging tool is missing: {names}')


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(block)
    return digest.hexdigest()


def dependency_closure(binary_dir: Path, prefix: Path, readobj: Path) -> dict:
    providers = {path.name.lower(): path for path in (prefix / 'bin').iterdir()
                 if path.is_file() and path.suffix.lower() == '.dll'}
    system = Path(os.environ['SystemRoot']) / 'System32'
    pending = [path for path in binary_dir.rglob('*')
               if path.suffix.lower() in ('.dll', '.exe')]
    visited = set()
    imports = {}
    external = set()
    # Windows components stay external; compiler runtimes must be deployed.
    system_names = set(('advapi32 authz avicap32 avrt bcrypt bcryptprimitives cabinet cfgmgr32 '
                        'combase comctl32 comdlg32 crypt32 cryptbase cryptsp d2d1 '
                        'd3d9 d3d11 d3d12 dbghelp dinput8 dnsapi dsound dwmapi '
                        'dwrite dxgi dxva2 gdi32 gdiplus glu32 hid imm32 iphlpapi kernel32 '
                        'kernelbase mf mfplat mfreadwrite mfuuid mmdevapi mpr '
                        'msacm32 mscms msimg32 msvcrt mswsock ncrypt netapi32 normaliz ntdll '
                        'ole32 oleacc oleaut32 opengl32 powrprof propsys psapi '
                        'rasapi32 rpcrt4 secur32 setupapi shell32 shcore shlwapi '
                        'srvcli sspicli ucrtbase urlmon user32 userenv usp10 '
                        'uxtheme version vfw32 wer win32u windowscodecs winhttp '
                        'wininet winmm winspool wintrust wldap32 ws2_32 wsock32 wtsapi32 xmllite').split())
    while pending:
        binary = pending.pop()
        if binary in visited:
            continue
        visited.add(binary)
        info = run(readobj, '--coff-imports', binary)
        if 'Arch: x86_64' not in info:
            raise RuntimeError(f'Expected an x86_64 PE binary: {binary.name}')
        names = sorted(set(re.findall(r'^\s*Name: (\S+)\s*$', info, flags=re.MULTILINE)))
        imports[binary.relative_to(binary_dir).as_posix()] = names
        for name in names:
            deployed = binary_dir / name
            if deployed.is_file():
                pending.append(deployed)
                continue
            provider = providers.get(name.lower())
            if provider:
                shutil.copy2(provider, deployed)
                pending.append(deployed)
            elif name.lower().startswith(('api-ms-', 'ext-ms-')):
                external.add(name.lower())
            elif Path(name.lower()).stem in system_names and (system / name).is_file():
                external.add(name.lower())
            else:
                raise RuntimeError(f'Unresolved or non-system import {name} from {binary.name}')
    return {'peImports': imports, 'externalSystemImports': sorted(external)}


def license_inventory(binary_dir: Path, prefix: Path, destination: Path) -> dict:
    """Copy installed package notices, using checked-in supplements when absent.

    Query pacman in batches, rather than spawning it for every DLL and license.
    This step copies local text; it neither downloads nor interprets licenses.
    """
    pacman = prefix.parent / 'usr/bin/pacman.exe'
    env = {**os.environ, 'LC_ALL': 'C'}
    providers, relative_paths = [], []
    for path in sorted(binary_dir.rglob('*')):
        if path.suffix.lower() not in ('.dll', '.exe') or path.name == 'impulse.exe':
            continue
        relative = path.relative_to(binary_dir)
        if relative.as_posix() == 'plugins/player_mpv.dll':
            continue  # Our own GPL plugin.
        candidates = [prefix / 'bin' / path.name, prefix / 'share/qt6/plugins' / relative,
                      prefix / 'lib/qt6/plugins' / relative]
        provider = next((candidate for candidate in candidates if candidate.is_file()), None)
        if provider is None:
            raise RuntimeError(f'Cannot identify installed package for {relative}')
        providers.append('/' + provider.relative_to(prefix.parent).as_posix())
        relative_paths.append(relative.as_posix())
    names = run(pacman, '-Qoq', *providers, env=env).splitlines()
    if len(names) != len(relative_paths):
        raise RuntimeError('pacman returned an incomplete DLL owner list')
    owners = dict(zip(relative_paths, names))
    packages = sorted(set(names))
    versions = dict(line.split(' ', 1) for line in run(pacman, '-Q', *packages, env=env).splitlines())
    inventory = {name: {'version': versions[name], 'licenses': [],
                       'packageAndSource': f'https://packages.msys2.org/packages/{name}'} for name in packages}
    for line in run(pacman, '-Ql', *packages, env=env).splitlines():
        name, path = line.split(' ', 1)
        if '/share/licenses/' not in path:
            continue
        source = prefix.parent / path.lstrip('/')
        if source.is_file():
            relative = path.split('/share/licenses/', 1)[1]
            target = destination / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, target)
            inventory[name]['licenses'].append(relative)
    supplements = ROOT / 'packaging/windows/notices'
    additional = json.loads((supplements / 'packages.json').read_text(encoding='utf-8'))
    for name, entry in inventory.items():
        if entry['licenses']:
            continue
        key = name.removeprefix('mingw-w64-clang-x86_64-')
        if key not in additional:
            raise RuntimeError(f'Package {name} has no notice files; add its texts under {supplements}')
        for relative in additional[key]['files']:
            target = destination / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(supplements / relative, target)
            entry['licenses'].append(relative)
    return {'packages': inventory, 'owners': owners}


def verify_runtime(binary_dir: Path, probe: Path, version: str, video: bool,
                   native_window: bool = False) -> dict:
    with tempfile.TemporaryDirectory(prefix='ImPulse runtime ') as temporary:
        relocated = Path(temporary)
        env = os.environ.copy()
        for variable in ('QT_PLUGIN_PATH', 'QT_QPA_PLATFORM_PLUGIN_PATH', 'QML2_IMPORT_PATH',
                         'QML_IMPORT_PATH', 'QT_CONF_PATH', 'QT_LOGGING_RULES', 'QT_LOGGING_CONF',
                         'QIMGV_TEST_WATCH_ROOT', 'QIMGV_TEST_EXIV2_WORKER', 'QIMGV_STALL_MS',
                         'QIMGV_CONF_DIR', 'QIMGV_CACHE_DIR', 'QIMGV_DRAFT_DIR', 'QIMGV_DEBUG'):
            env.pop(variable, None)
        # os.environ handles Windows key casing; its copied dict does not.
        system = Path(os.environ['SystemRoot'])
        env['PATH'] = os.pathsep.join(str(path) for path in (binary_dir, system / 'System32', system))
        env.update(QT_QPA_PLATFORM='offscreen', QT_FATAL_WARNINGS='1',
                   QT_FORCE_STDERR_LOGGING='1', USERPROFILE=str(relocated), HOME=str(relocated),
                   APPDATA=str(relocated / 'roaming'), LOCALAPPDATA=str(relocated / 'local'))
        result = run(binary_dir / 'impulse.exe', '--version', env=env, cwd=relocated)
        if result != f'impulse {version}':
            raise RuntimeError(f'Unexpected packaged application version: {result!r}')
        deployed_probe = binary_dir / 'package-probe.exe'
        if deployed_probe.exists():
            raise RuntimeError(f'Unexpected file in installation: {deployed_probe}')
        shutil.copy2(probe, deployed_probe)
        fixture = relocated / 'fixture.png'
        probe_args = ['--fixture', fixture]
        if video:
            probe_args.append('--video')
        try:
            runtime = json.loads(run(deployed_probe, *probe_args, env=env, cwd=relocated))
            runtime['nativeWindow'] = (check_native_window(binary_dir / 'impulse.exe', fixture, env, relocated)
                                       if native_window else {'checked': False, 'reason': 'headless package build'})
        finally:
            deployed_probe.unlink()
        if video:
            runtime['mpvVersion'] = run(binary_dir / 'mpv.exe', '--version', env=env, cwd=relocated).splitlines()[0]
            movie = relocated / 'fixture.y4m'
            frame = bytes([100]) * 256 + bytes([128]) * 128
            movie.write_bytes(b'YUV4MPEG2 W16 H16 F25:1 Ip A1:1 C420jpeg\n'
                              + (b'FRAME\n' + frame) * 3)
            thumbnail = relocated / 'video-frame.png'
            run(binary_dir / 'mpv.exe', '--start=30%', '--frames=1', '--aid=no', '--sid=no',
                '--no-config', '--load-scripts=no', '--no-terminal', f'--o={thumbnail}',
                movie, env=env, cwd=relocated)
            encoded = thumbnail.read_bytes()
            if encoded[:8] != b'\x89PNG\r\n\x1a\n' or encoded[16:24] != b'\0\0\0\x10' * 2:
                raise RuntimeError('The packaged mpv did not extract the expected 16x16 PNG')
            runtime['videoFrameExtraction'] = {'size': [16, 16], 'sha256': sha256(thumbnail)}
        library = binary_dir / 'Qt6Core.dll'
        hidden = library.with_suffix('.dll.unavailable')
        if not library.is_file() or hidden.exists():
            raise RuntimeError('Cannot establish the missing-Qt negative control')
        library.rename(hidden)
        try:
            control = subprocess.run([str(binary_dir / 'impulse.exe'), '--version'], env=env,
                                     cwd=relocated, capture_output=True, timeout=20, check=False)
            if control.returncode == 0:
                raise RuntimeError('The application still starts without its bundled Qt6Core.dll')
            runtime['missingQtControl'] = control.returncode
        finally:
            hidden.rename(library)
        return {**runtime, 'applicationVersion': result, 'cleanPath': True}


def installed_entry() -> dict | None:
    import winreg
    key = rf'Software\Microsoft\Windows\CurrentVersion\Uninstall\{APP_ID}_is1'
    try:
        handle = winreg.OpenKey(winreg.HKEY_CURRENT_USER, key, 0, winreg.KEY_READ | winreg.KEY_WOW64_64KEY)
    except FileNotFoundError:
        return None
    with handle:
        # An incomplete registration still belongs to an existing installation.
        # Missing values must fail the verification, never bypass its guard.
        return {name: winreg.QueryValueEx(handle, name)[0]
                for name in ('DisplayVersion', 'InstallLocation', 'UninstallString')}


def uninstall(installation: Path, log: Path | None = None) -> None:
    # Inno's first phase launches a temporary uninstaller. Start-Process -Wait
    # waits for its descendants too; waiting on the initial EXE alone races it.
    uninstaller = str(installation / 'unins000.exe').replace("'", "''")
    arguments = ['/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART']
    if log is not None:
        arguments.append(f'/LOG="{log}"')
    quoted = ', '.join("'" + argument.replace("'", "''") + "'" for argument in arguments)
    command = (f"$ErrorActionPreference = 'Stop'; $p = Start-Process -FilePath '{uninstaller}' "
               f"-ArgumentList {quoted} -Wait -PassThru; exit $p.ExitCode")
    powershell = Path(os.environ['SystemRoot']) / 'System32/WindowsPowerShell/v1.0/powershell.exe'
    run(powershell, '-NoLogo', '-NoProfile', '-NonInteractive', '-Command', command)


def verify_installer(installer: Path, probe: Path, version: str, video: bool,
                     native_window: bool = False) -> dict:
    # Test the delivered EXE in a disposable install, never an existing user's
    # registered application. CI has a fresh profile; local users get a guard.
    if installed_entry() is not None:
        raise RuntimeError('ImPulse is already registered for this user; verify in a fresh Windows profile')
    with tempfile.TemporaryDirectory(prefix='ImPulse install test ') as temporary:
        root = Path(temporary)
        install = root / 'Program Files with spaces' / 'ImPulse'
        group = f'ImPulse package test {uuid.uuid4()}'
        arguments = ['/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART',
                     f'/DIR={install}', f'/GROUP={group}']
        try:
            run(installer, *arguments, f'/LOG={root / "install.log"}')
            entry = installed_entry()
            if (entry is None or entry['DisplayVersion'] != version
                    or Path(entry['InstallLocation']).resolve() != install.resolve()):
                raise RuntimeError(f'Incorrect per-user uninstall registration: {entry}')
            manifest = json.loads((install / 'manifest.json').read_text(encoding='utf-8'))
            for relative, expected in manifest['files'].items():
                if sha256(install / relative) != expected:
                    raise RuntimeError(f'Installed file differs from staged release: {relative}')
            programs = Path(os.environ['APPDATA']) / 'Microsoft/Windows/Start Menu/Programs'
            shortcut = programs / group / 'ImPulse.lnk'
            if not shortcut.is_file():
                raise RuntimeError('The installer did not create its Start menu shortcut')
            settings = install / 'bin/conf/installer-verification.txt'
            settings.write_text('preserve settings through upgrade and uninstall\n', encoding='utf-8')
            run(installer, *arguments, f'/LOG={root / "upgrade.log"}')
            if settings.read_text(encoding='utf-8') != 'preserve settings through upgrade and uninstall\n':
                raise RuntimeError('The upgrade replaced user configuration')
            runtime = verify_runtime(install / 'bin', probe, version, video, native_window)
            uninstall(install, root / 'uninstall.log')
            if (install / 'bin/impulse.exe').exists() or installed_entry() is not None or shortcut.exists():
                raise RuntimeError('Uninstall left application files, registration or a shortcut behind')
            if not settings.is_file():
                raise RuntimeError('Uninstall deleted user configuration')
            return {**runtime, 'installer': {'perUser': True, 'spaceInPath': True,
                    'filesVerified': len(manifest['files']), 'startMenuShortcut': True,
                    'upgradePreservesSettings': True, 'uninstallPreservesSettings': True,
                    'uninstallRemovesApplication': True}}
        finally:
            uninstaller = install / 'unins000.exe'
            if uninstaller.is_file():
                uninstall(install)


def write_verification(installer: Path, result: dict) -> None:
    installer.with_suffix('.verification.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    installer.with_suffix('.exe.sha256').write_text(f'{sha256(installer)}  {installer.name}\n', encoding='utf-8')
    print(f'Verified Windows installer: {installer}')
    print(json.dumps(result, indent=2))


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', type=Path)
    parser.add_argument('--output-dir', type=Path)
    parser.add_argument('--verify-installer', type=Path, help='verify an existing setup EXE without rebuilding')
    parser.add_argument('--native-window', action='store_true', help='also require visible native Windows startup')
    parser.add_argument('--probe', type=Path, required=True)
    parser.add_argument('--config', default='Release')
    parser.add_argument('--video', action='store_true')
    args = parser.parse_args()
    if os.name != 'nt':
        parser.error('Run this target with native Windows Python in an MSYS2 clang64 environment')
    import ctypes
    ctypes.windll.kernel32.SetErrorMode(0x0001 | 0x0002 | 0x8000)
    version = release_version(ROOT)
    if args.verify_installer:
        installer = args.verify_installer.resolve()
        result = verify_installer(installer, args.probe.resolve(), version, args.video, args.native_window)
        write_verification(installer, result)
        return
    if not args.build_dir or not args.output_dir:
        parser.error('--build-dir and --output-dir are required when creating an installer')
    compiler = tool(os.environ.get('ISCC', 'ISCC.exe'))
    prefix = Path(run(tool('qtpaths6', 'qtpaths'), '--query', 'QT_INSTALL_PREFIX')).resolve()
    if prefix.name.lower() != 'clang64':
        parser.error(f'Expected the clang64 Qt prefix, got {prefix}')
    output = args.output_dir.resolve()
    output.mkdir(parents=True, exist_ok=True)
    stem = f'ImPulse-{version}-windows-x86_64-setup'
    installer = output / f'{stem}.exe'
    with tempfile.TemporaryDirectory(prefix='impulse-package-', dir=args.build_dir.resolve()) as temporary:
        package = Path(temporary) / 'ImPulse'
        run(tool('cmake'), '--install', args.build_dir.resolve(), '--config', args.config, '--prefix', package)
        binary_dir = package / 'bin'
        binary = binary_dir / 'impulse.exe'
        if not binary.is_file():
            raise RuntimeError('The install tree does not contain bin/impulse.exe')
        if args.video:
            if not (binary_dir / 'plugins/player_mpv.dll').is_file():
                raise RuntimeError('The install tree does not contain the mpv player plugin')
            shutil.copy2(prefix / 'bin/mpv.exe', binary_dir / 'mpv.exe')
        run(tool('windeployqt6', 'windeployqt'), '--release', '--compiler-runtime',
            '--no-system-d3d-compiler', '--no-opengl-sw', '--dir', binary_dir,
            '--add-plugin-types', 'imageformats,iconengines,platforms', binary)
        (binary_dir / 'qt.conf').write_text('[Paths]\nPrefix=.\nPlugins=.\nTranslations=translations\n', encoding='utf-8')
        for plugin in ('platforms/qwindows.dll', 'platforms/qoffscreen.dll'):
            if not (binary_dir / plugin).is_file():
                raise RuntimeError(f'Required Qt platform plugin is missing: {plugin}')
        imports = dependency_closure(binary_dir, prefix, tool('llvm-readobj'))
        licenses = package / 'licenses'
        licenses.mkdir()
        shutil.copy2(ROOT / 'LICENSE', licenses / 'ImPulse-GPL-3.0.txt')
        inventory = license_inventory(binary_dir, prefix, licenses)
        inventory['rust'] = write_rust_notices(ROOT, licenses / 'rust', 'x86_64-pc-windows-gnullvm')
        # Header-only dependencies have no PE import to discover above.
        spdlog_notice = package / 'share/licenses/impulse/spdlog/LICENSE'
        if not spdlog_notice.is_file():
            raise RuntimeError('Installed spdlog notice is missing')
        shutil.copytree(spdlog_notice.parent, licenses / 'spdlog')
        inventory['spdlog'] = {'version': '1.17.0', 'licenses': ['spdlog/LICENSE', 'spdlog/fmt-LICENSE']}

        manifest = {'version': version, 'architecture': 'x86_64',
                    'sourceCommit': run(tool('git'), '-C', ROOT, 'rev-parse', 'HEAD'),
                    'dependencies': imports, **inventory}
        (package / 'README.txt').write_text(
            f'ImPulse {version} — Windows x86_64\n\n'
            'Run bin\\impulse.exe or the Start menu shortcut.\n'
            'Settings and cache in bin\\conf and bin\\cache survive upgrades and uninstall.\n'
            'The installer does not change default applications or file associations.\n\n'
            'ImPulse is GPL-3.0; bundled notices are in licenses and manifest.json.\n'
            'Corresponding application source: https://github.com/DropGuard/ImPulse\n', encoding='utf-8')
        manifest['files'] = {path.relative_to(package).as_posix(): sha256(path)
                             for path in sorted(package.rglob('*')) if path.is_file()}
        (package / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
        print('Compiling x64 setup EXE...', flush=True)
        run(compiler, '/Qp', f'/DPackageDir={package}', f'/DAppVersion={version}',
            f'/DOutputDir={output}', ROOT / 'packaging/windows/impulse.iss', timeout=600)
    result = verify_installer(installer, args.probe.resolve(), version, args.video, args.native_window)
    write_verification(installer, result)


if __name__ == '__main__':
    main()
