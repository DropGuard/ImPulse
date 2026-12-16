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
import struct
import subprocess
import sys
import zlib

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / 'build' / 'fuzz'
CORPUS = BUILD / 'corpus'
ARTIFACTS = BUILD / 'artifacts'
RUST_TARGETS = ('png_decode_direct',)
CPP_TARGETS = ('fuzz_parse_listing', 'fuzz_png_differential')


def png_chunk(kind, payload):
    return (struct.pack('>I', len(payload)) + kind + payload +
            struct.pack('>I', zlib.crc32(kind + payload) & 0xffffffff))


def png_bytes(width, height, color_type, bit_depth, rows, palette=None, transparency=None, extra_chunks=()):
    header = struct.pack('>IIBBBBB', width, height, bit_depth, color_type, 0, 0, 0)
    chunks = [png_chunk(b'IHDR', header)]
    if palette is not None:
        chunks.append(png_chunk(b'PLTE', palette))
    if transparency is not None:
        chunks.append(png_chunk(b'tRNS', transparency))
    for kind, payload in extra_chunks:
        chunks.append(png_chunk(kind, payload))
    scanlines = b''.join(b'\x00' + row for row in rows)
    chunks.append(png_chunk(b'IDAT', zlib.compress(scanlines)))
    chunks.append(png_chunk(b'IEND', b''))
    return b'\x89PNG\r\n\x1a\n' + b''.join(chunks)


def png_seeds():
    rgb_rows = [
        bytes([255, 0, 0, 0, 255, 0]),
        bytes([0, 0, 255, 255, 255, 0]),
    ]
    rgba_rows = [
        bytes([10, 20, 30, 128, 200, 100, 50, 255]),
        bytes([1, 2, 3, 0, 4, 5, 6, 77]),
    ]
    gray_rows = [bytes([0, 200]), bytes([255, 100])]
    palette = bytes([255, 0, 0, 0, 255, 0, 0, 0, 255])
    indexed_rows = [bytes([0, 1]), bytes([2, 0])]
    gray16_rows = [
        struct.pack('>HH', 300, 1300),
        struct.pack('>HH', 400, 65535),
    ]
    return {
        'rgb.png': png_bytes(2, 2, 2, 8, rgb_rows),
        'rgba.png': png_bytes(2, 2, 6, 8, rgba_rows),
        'gray8.png': png_bytes(2, 2, 0, 8, gray_rows),
        'indexed8.png': png_bytes(2, 2, 3, 8, indexed_rows, palette=palette),
        'gray16.png': png_bytes(2, 2, 0, 16, gray16_rows),
        'text.png': png_bytes(2, 2, 2, 8, rgb_rows, extra_chunks=(
            (b'tEXt', b'Comment\x00direct decode text'),
            (b'iTXt', b'XML:com.adobe.xmp\x00\x00\x00\x00\x00<x/>'),
        )),
    }


def listing_arena(opened_file=False):
    directory = b'/tmp/impulse-fuzz'
    file_path = directory + b'/a.jpg'
    dir_path = directory + b'/sub'
    named = b'a.jpg' if opened_file else b''
    parts = [
        struct.pack('<IIQQII', 1, 1, 7, 3, 0, len(directory)),
        directory,
        struct.pack('<II', 1 if opened_file else 0, len(named)),
        named,
        struct.pack('<III', 0, 0, 0),
        struct.pack('<QQQqIII', 1, 1, 4, 1700000000000, 1, len(b'a.jpg'), len(file_path)),
        b'a.jpg', file_path,
        struct.pack('<QQQqIII', 2, 1, 0, 1700000000000, 0, len(b'sub'), len(dir_path)),
        b'sub', dir_path,
    ]
    return b''.join(parts)


def write_seeds():
    png_corpus = CORPUS / 'png_decode_direct'
    diff_corpus = CORPUS / 'fuzz_png_differential'
    wire_corpus = CORPUS / 'fuzz_parse_listing'
    for directory in (png_corpus, diff_corpus, wire_corpus):
        directory.mkdir(parents=True, exist_ok=True)
    for name, data in png_seeds().items():
        (png_corpus / name).write_bytes(data)
        (diff_corpus / name).write_bytes(data)
    (wire_corpus / 'listing-dir.bin').write_bytes(listing_arena(False))
    (wire_corpus / 'listing-named.bin').write_bytes(listing_arena(True))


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
