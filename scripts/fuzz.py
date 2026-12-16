#!/usr/bin/env python3
"""Build and run the bounded fuzz targets with seeded corpora.

Rust targets use cargo-fuzz (nightly + rust-src). C++ targets use the fuzz
CMake preset (Clang + ASan/UBSan + libFuzzer) and run directly. The scheduled
CI job uses short time budgets; longer runs are local/manual.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / 'build' / 'fuzz'
CORPUS = BUILD / 'corpus'
ARTIFACTS = BUILD / 'artifacts'
SEEDS = ROOT / 'fuzz' / 'seeds'
RUST_TARGETS = ('png_decode_direct',)
CPP_TARGETS = ('fuzz_parse_listing', 'fuzz_png_differential')
SEED_TARGETS = (
    ('png_decode_direct', 'png'),
    ('fuzz_png_differential', 'png'),
    ('fuzz_parse_listing', 'listing'),
)


def write_seeds():
    for target, kind in SEED_TARGETS:
        source = SEEDS / kind
        if not source.is_dir():
            raise SystemExit(f'missing fuzz seed directory: {source}')
        destination = CORPUS / target
        destination.mkdir(parents=True, exist_ok=True)
        for seed in sorted(source.iterdir()):
            if seed.is_file():
                shutil.copy2(seed, destination / seed.name)


def run_cpp(targets, seconds, skip_build):
    if not sys.platform.startswith('linux'):
        print('C++ fuzz targets are built and run on Linux only', file=sys.stderr)
        return False
    if not shutil.which('clang') and not Path('/usr/lib/llvm-21/bin/clang').exists():
        print('clang is required for the C++ fuzz targets', file=sys.stderr)
        return False
    if not skip_build:
        subprocess.run(['cmake', '--preset', 'fuzz'], cwd=ROOT, check=True)
        subprocess.run(['cmake', '--build', '--preset', 'fuzz', '--parallel', '4'],
                       cwd=ROOT, check=True)
    artifacts = ARTIFACTS / 'cpp'
    artifacts.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ,
               QT_QPA_PLATFORM='offscreen',
               ASAN_OPTIONS='detect_leaks=0:abort_on_error=1',
               UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1')
    for target in targets:
        executable = BUILD / 'src' / 'tests' / target
        if not executable.exists():
            print(f'{target}: missing executable {executable}', file=sys.stderr)
            return False
        args = [str(executable),
                f'-max_total_time={seconds}',
                '-max_len=262144',
                '-timeout=10',
                '-rss_limit_mb=2048',
                f'-artifact_prefix={artifacts}/',
                str(CORPUS / target)]
        print(f'== {target} ==', flush=True)
        result = subprocess.run(args, cwd=ROOT, env=env)
        if result.returncode:
            print(f'{target}: fuzzer exited {result.returncode}', file=sys.stderr)
            return False
    return True


def run_rust(targets, seconds):
    if not shutil.which('cargo-fuzz'):
        print('cargo-fuzz not found — install with: cargo install cargo-fuzz --locked',
              file=sys.stderr)
        return False
    env = dict(os.environ)
    env.setdefault('RUSTUP_TOOLCHAIN', 'nightly-2026-11-05')
    artifacts = ARTIFACTS / 'rust'
    artifacts.mkdir(parents=True, exist_ok=True)
    for target in targets:
        args = ['cargo', 'fuzz', 'run', '--target-dir', str(BUILD / 'cargo-target'),
                target, str(CORPUS / target), '--',
                f'-max_total_time={seconds}',
                '-max_len=262144',
                '-timeout=10',
                '-rss_limit_mb=2048',
                f'-artifact_prefix={artifacts}/']
        print(f'== {target} ==', flush=True)
        result = subprocess.run(args, cwd=ROOT, env=env)
        if result.returncode:
            print(f'{target}: cargo-fuzz exited {result.returncode}', file=sys.stderr)
            return False
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--seconds', type=int, default=60,
                        help='libFuzzer max_total_time per target (default: 60)')
    parser.add_argument('--targets', nargs='+', choices=RUST_TARGETS + CPP_TARGETS,
                        default=list(RUST_TARGETS + CPP_TARGETS))
    parser.add_argument('--skip-build', action='store_true',
                        help='reuse an existing C++ fuzz build tree')
    args = parser.parse_args()
    if args.seconds < 1:
        parser.error('--seconds must be positive')
    write_seeds()
    ok = True
    rust_targets = [target for target in args.targets if target in RUST_TARGETS]
    cpp_targets = [target for target in args.targets if target in CPP_TARGETS]
    if rust_targets:
        ok = run_rust(rust_targets, args.seconds) and ok
    if cpp_targets:
        ok = run_cpp(cpp_targets, args.seconds, args.skip_build) and ok
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
