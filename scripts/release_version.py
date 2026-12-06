#!/usr/bin/env python3
"""Read the application's version and reject a mismatched release tag."""
import argparse
from pathlib import Path
import re


def release_version(source_root: Path) -> str:
    source = (source_root / 'src/base/appversion.cpp').read_text(encoding='utf-8')
    versions = re.findall(r'\bappVersion\s*\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)', source)
    if len(versions) != 1:
        raise ValueError('Expected exactly one three-component appVersion initializer')
    return '.'.join(str(int(part)) for part in versions[0])


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source-root', type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument('--tag', help='Require v<application version> before publishing')
    args = parser.parse_args()
    version = release_version(args.source_root)
    if args.tag is not None and args.tag != f'v{version}':
        parser.error(f'Tag {args.tag!r} does not match application version v{version}')
    print(version)


if __name__ == '__main__':
    main()
