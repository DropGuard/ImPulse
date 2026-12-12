#!/usr/bin/env python3
"""Build and measure the real Core delivery path, retaining every raw sample."""
import argparse
from datetime import datetime, timezone
import hashlib
import importlib.util
import json
import math
import os
from pathlib import Path
import platform
import statistics
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]


def distribution(values):
    """Nearest-rank p95; missing deliveries are counted separately by callers."""
    if not values:
        return None
    ordered = sorted(values)
    return {'samples': len(values), 'median': statistics.median(ordered),
            'p95': ordered[math.ceil(len(ordered) * .95) - 1], 'max': ordered[-1]}


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def command_output(*command):
    return subprocess.check_output(command, cwd=ROOT, stderr=subprocess.STDOUT,
                                   text=True, encoding='utf-8', errors='replace').strip()


def source_identity():
    """Source exports can be tested without copying a developer's .git directory."""
    try:
        repository = Path(command_output('git', 'rev-parse', '--show-toplevel')).resolve()
        if repository != ROOT:
            raise ValueError('source directory is not the repository root')
        names = command_output('git', 'ls-files', '-co', '--exclude-standard').splitlines()
        revision = command_output('git', 'rev-parse', 'HEAD')
        status = command_output('git', 'status', '--short')
    except (OSError, ValueError, subprocess.CalledProcessError):
        names = []
        for directory, children, files in os.walk(ROOT):
            children[:] = sorted(name for name in children if not name.startswith('build') and
                                  (not name.startswith('.') or name == '.github') and
                                  name not in ('target', '__pycache__'))
            # Export builds often redirect tool output into root-level logs;
            # those changing runtime artifacts do not identify the source.
            names.extend((Path(directory) / name).relative_to(ROOT).as_posix()
                         for name in files if not name.endswith('.log'))
        revision, status = None, 'source export without Git metadata'
    source_hash = hashlib.sha256()
    for name in sorted(set(names)):
        path = ROOT / name
        if path.is_file() and (not name.startswith('.') or name.startswith(('.github/', '.clang'))):
            source_hash.update(name.encode('utf-8') + b'\0' + digest(path).encode('ascii') + b'\n')
    return {'revision': revision, 'worktree_status': status, 'source_sha256': source_hash.hexdigest()}


def save(path, report):
    temporary = path.with_suffix('.tmp')
    temporary.write_text(json.dumps(report, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
    temporary.replace(path)


def summarize(runs):
    result = {}
    for scenario in ('open', 'listing', 'flight'):
        group = [run for run in runs if run['scenario'] == scenario]
        if not group:
            continue
        metrics = {}
        names = {'open': ('process_entry_to_first_delivery_ms', 'open_to_first_delivery_ms'),
                 'listing': ('open_to_listing_ms',), 'flight': ()}[scenario]
        for name in names:
            metrics[name] = distribution([row[name] for row in group])
        if scenario == 'flight':
            deliveries = [flip['delivery_ms'] for row in group for flip in row['navigation']]
            metrics['delivery_ms'] = distribution([value for value in deliveries if value is not None])
            metrics['superseded_without_delivery'] = sum(value is None for value in deliveries)
            metrics['commands'] = len(deliveries)
            metrics['last_command_to_delivery_ms'] = distribution(
                [row['navigation'][-1]['delivery_ms'] for row in group])
            for phase in ('command_duration_ms', 'view_duration_ms'):
                metrics[phase] = distribution([flip[phase] for row in group for flip in row['navigation']
                                               if flip.get(phase) is not None])
            by_format = {}
            for row in group:
                for flip in row['navigation']:
                    extension = Path(flip.get('file', '')).suffix.lower()
                    by_format.setdefault(extension, []).append(flip['delivery_ms'])
            metrics['by_extension'] = {extension: {
                'commands': len(values), 'superseded_without_delivery': sum(value is None for value in values),
                'delivery_ms': distribution([value for value in values if value is not None])}
                for extension, values in sorted(by_format.items())}
        metrics['peak_process_rss_mib'] = distribution(
            [row['peak_process_rss_mib'] for row in group if row['peak_process_rss_mib'] is not None])
        result[scenario] = metrics
    return result


def validate_sample(sample, scenario, files, flips):
    if sample.get('schema') != 1 or sample.get('scenario') != scenario or sample.get('files') != files:
        raise ValueError('benchmark returned the wrong schema, scenario or fixture count')
    for key in ('process_entry_to_first_delivery_ms', 'open_to_first_delivery_ms', 'open_to_listing_ms'):
        value = sample.get(key)
        if not isinstance(value, (float, int)) or not math.isfinite(value) or value < 0:
            raise ValueError(f'invalid timing: {key}={value}')
    if scenario == 'flight':
        navigation = sample.get('navigation', [])
        if len(navigation) != flips or navigation[-1].get('delivery_ms') is None:
            raise ValueError('incomplete navigation or missing final frame')
        for flip in navigation:
            value = flip.get('delivery_ms')
            if value is not None and (not isinstance(value, (float, int)) or not math.isfinite(value) or value < 0):
                raise ValueError('invalid navigation timing')


def run(args):
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=False)
    report_path = output / 'report.json'
    report = {'schema': 1, 'status': 'running', 'started_utc': datetime.now(timezone.utc).isoformat(),
              'method': 'fresh process, isolated app cache, OS page cache uncontrolled, Core view delivery',
              'parameters': vars(args) | {'build_dir': str(args.build_dir.resolve()), 'output': str(output)},
              'runs': []}
    save(report_path, report)
    try:
        build = args.build_dir.resolve()
        with (output / 'build.log').open('wb') as log:
            subprocess.run(['cmake', '--build', str(build), '--target', 'flipbench', '--parallel', str(args.jobs)],
                           cwd=ROOT, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=1800)
        binary = build / 'src/tests' / ('flipbench.exe' if os.name == 'nt' else 'flipbench')
        cache = (build / 'CMakeCache.txt').read_text(encoding='utf-8')
        cache_values = {}
        for line in cache.splitlines():
            if line and not line.startswith(('#', '//')) and '=' in line and ':' in line.split('=', 1)[0]:
                key, value = line.split('=', 1)
                cache_values[key.split(':', 1)[0]] = value
        if cache_values.get('CMAKE_BUILD_TYPE') != 'Release':
            raise ValueError('use a Release build for the baseline')
        compiler = cache_values['CMAKE_CXX_COMPILER']
        rust_compiler = (cache_values.get('Rust_COMPILER') or
                         cache_values.get('Rust_COMPILER_CACHED') or 'rustc')
        report['identity'] = source_identity() | {'binary_sha256': digest(binary),
                              'cmake_cache_sha256': digest(build / 'CMakeCache.txt'),
                              'compiler': command_output(compiler, '--version'),
                              'rust': command_output(rust_compiler, '--version'),
                              'cmake': command_output('cmake', '--version')}
        report['host'] = {'platform': platform.platform(), 'machine': platform.machine(),
                          'logical_cpus': os.cpu_count(), 'python': platform.python_version()}
        if sys.platform == 'linux':
            report['host']['cpu'] = next((line.split(':', 1)[1].strip() for line in
                Path('/proc/cpuinfo').read_text(encoding='utf-8').splitlines() if line.startswith('model name')), None)
            report['host']['memory'] = Path('/proc/meminfo').read_text(encoding='utf-8').splitlines()[:3]
        environment = dict(os.environ, QT_QPA_PLATFORM='offscreen', QT_STYLE_OVERRIDE='Fusion',
                           QT_LOGGING_RULES='*.debug=false', QT_FORCE_STDERR_LOGGING='1')
        if args.trace:
            environment.update(QT_LOGGING_RULES='*.debug=false;qimgv.sched.*.debug=true;qimgv.perf.*.debug=true',
                               QT_MESSAGE_PATTERN='[%{time process} %{threadid} %{category}] %{message}')
        for key in ('QIMGV_DEBUG', 'QIMGV_STALL_MS', 'QT_FATAL_WARNINGS'):
            environment.pop(key, None)
        if os.name == 'nt':
            environment['PATH'] = str(Path(compiler).parent) + os.pathsep + environment.get('PATH', '')
        fixture = output / 'images'
        with (output / 'prepare.log').open('wb') as log:
            subprocess.run([str(binary), '--scenario', 'prepare', '--fixture', str(fixture), '--files', '26',
                            '--width', str(args.width), '--height', str(args.height),
                            '--png-quality', str(args.png_quality)],
                           env=environment, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=120)
        listing = output / 'directory'
        # Fixed tiny PNG bytes for enumeration; creation is outside timed children.
        sys.path.insert(0, str(ROOT / 'scripts'))
        spec = importlib.util.spec_from_file_location('bench_fixture', ROOT / 'scripts/gen-bench-fixture.py')
        fixture_module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(fixture_module)
        listing.mkdir()
        blob = fixture_module.png_bytes()
        for index in range(args.directory_files):
            (listing / f'img{index:06d}.png').write_bytes(blob)
        report['fixtures'] = {'image_recipe': f'integer tiles + gradient + caption, {args.width}x{args.height}, JPEG quality 90 / Qt PNG quality {args.png_quality}',
                              'images': {p.name: digest(p) for p in sorted(fixture.iterdir())},
                              'image_bytes': {p.name: p.stat().st_size for p in sorted(fixture.iterdir())},
                              'listing_image_sha256': hashlib.sha256(blob).hexdigest(),
                              'directory_files': args.directory_files}
        report['memory_method'] = ('GNU time maximum RSS of each child; includes Qt and initialization'
                                   if sys.platform == 'linux' and Path('/usr/bin/time').exists()
                                   else 'unavailable on this host; reported as null')
        save(report_path, report)
        for repeat in range(args.repeats):
            for scenario in ('open', 'listing', 'flight'):
                name = f'{repeat + 1:02d}-{scenario}'
                raw = output / f'{name}.json'
                command = [str(binary), '--scenario', scenario, '--fixture', str(listing if scenario == 'listing' else fixture),
                           '--output', str(raw), '--interval', str(args.interval), '--flips', str(args.flips)]
                rss_path = output / f'{name}.rss-kib'
                timed = sys.platform == 'linux' and Path('/usr/bin/time').exists()
                if timed:
                    command = ['/usr/bin/time', '-f', '%M', '-o', str(rss_path), *command]
                started = time.monotonic()
                with (output / f'{name}.log').open('wb') as log:
                    subprocess.run(command, env=environment, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=90)
                sample = json.loads(raw.read_text(encoding='utf-8'))
                validate_sample(sample, scenario, args.directory_files if scenario == 'listing' else 26, args.flips)
                sample.update(repeat=repeat + 1, child_wall_seconds=time.monotonic() - started,
                              peak_process_rss_mib=float(rss_path.read_text(encoding='utf-8').strip()) / 1024 if timed else None)
                report['runs'].append(sample)
                save(report_path, report)
                print(f'{name} complete', flush=True)
        if digest(binary) != report['identity']['binary_sha256']:
            raise ValueError('benchmark binary changed during measurement')
        report.update(status='passed', summary=summarize(report['runs']))
    except (Exception, KeyboardInterrupt) as error:
        report.update(status='failed', error=f'{type(error).__name__}: {error}')
        raise
    finally:
        report['finished_utc'] = datetime.now(timezone.utc).isoformat()
        save(report_path, report)
    print(report_path)


def positive(value):
    number = int(value)
    if number <= 0:
        raise argparse.ArgumentTypeError('must be positive')
    return number


def png_quality(value):
    number = int(value)
    if not -1 <= number <= 100:
        raise argparse.ArgumentTypeError('must be between -1 and 100')
    return number


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', type=Path, default=ROOT / 'build/linux')
    parser.add_argument('--output', type=Path, required=True, help='New output directory; retains raw data and fixtures')
    parser.add_argument('--repeats', type=positive, default=5)
    parser.add_argument('--directory-files', type=positive, default=100000)
    parser.add_argument('--interval', type=positive, default=60)
    parser.add_argument('--flips', type=positive, default=15)
    parser.add_argument('--width', type=positive, default=3000)
    parser.add_argument('--height', type=positive, default=2000)
    parser.add_argument('--png-quality', type=png_quality, default=-1,
                        help='Qt PNG quality (-1: codec default; 90: reproduce legacy fixtures)')
    parser.add_argument('--jobs', type=positive, default=4)
    parser.add_argument('--trace', action='store_true', help='Retain scheduling/decode phase logs; adds measurement overhead')
    args = parser.parse_args()
    if args.flips >= 26:
        parser.error('--flips must be below 26 (no wraparound)')
    # Paths must serialize before the first report, including failures.
    args.build_dir = args.build_dir.resolve()
    args.output = args.output.resolve()
    run(args)


if __name__ == '__main__':
    main()
