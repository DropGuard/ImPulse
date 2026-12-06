#!/usr/bin/env python3
"""Copy the notices accompanying the release's offline Rust dependencies.

Cargo resolves the locked normal dependency graph; this collector only copies
license files already present in that cache and in the selected toolchain.
"""

import json
import os
from pathlib import Path
import re
import shutil
import subprocess


_NOTICE = re.compile(r"^(?:licen[cs]e|copying|notice|copyright)(?:$|[._-])", re.I)


def _run(command: list[str], cwd: Path) -> str:
    result = subprocess.run(command, cwd=cwd, check=True, encoding="utf-8",
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=180)
    return result.stdout.strip()


def _notice_files(root: Path, declared: str | None = None,
                  recursive: bool = True) -> list[tuple[Path, Path]]:
    files = {}
    if declared:
        source = (root / declared).resolve()
        if not source.is_file():
            raise RuntimeError(f"Declared Rust license-file is missing: {source}")
        relative = source.relative_to(root) if source.is_relative_to(root) else Path(source.name)
        files[relative] = source
    for source in sorted(root.rglob("*") if recursive else root.iterdir()):
        if not source.is_file():
            continue
        relative = source.relative_to(root)
        in_license_dir = any(part.lower() in {"license", "licenses", "licence", "licences"}
                             for part in relative.parts[:-1])
        if _NOTICE.match(source.name) or in_license_dir:
            files.setdefault(relative, source)
    return [(source, relative) for relative, source in files.items()]


def write_rust_notices(source_root: Path, destination: Path, target: str) -> dict:
    cargo = os.environ.get("CARGO", "cargo")
    rustc = os.environ.get("RUSTC", "rustc")
    metadata = json.loads(_run([cargo, "metadata", "--manifest-path", str(source_root / "Cargo.toml"),
                                "--format-version", "1", "--locked", "--offline",
                                "--filter-platform", target], source_root))
    packages = {package["id"]: package for package in metadata["packages"]}
    nodes = {node["id"]: node for node in metadata["resolve"]["nodes"]}
    workspace = set(metadata["workspace_members"])
    roots = [key for key in workspace if packages[key]["name"] == "qimgv-engine-ffi"]
    if len(roots) != 1:
        raise RuntimeError("Expected exactly one qimgv-engine-ffi workspace package")
    pending, closure = roots[:], set()
    while pending:
        key = pending.pop()
        if key in closure:
            continue
        closure.add(key)
        pending.extend(dependency["pkg"] for dependency in nodes[key]["deps"]
                       if any(kind["kind"] is None for kind in dependency["dep_kinds"]))

    def copy_notices(files: list[tuple[Path, Path]], directory: Path) -> list[str]:
        copied = []
        for source, relative in files:
            output = destination / directory / relative
            output.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, output)
            copied.append((directory / relative).as_posix())
        return copied

    crates = []
    for key in sorted(closure - workspace):
        package = packages[key]
        crate = Path(package["manifest_path"]).resolve().parent
        files = _notice_files(crate, package.get("license_file"))
        if not files:
            raise RuntimeError(f"Missing Rust notices: {package['name']} {package['version']}")
        directory = Path("crates") / f"{package['name']}-{package['version']}"
        crates.append({"name": package["name"], "version": package["version"],
                       "license": package.get("license"), "repository": package.get("repository"),
                       "notices": copy_notices(files, directory)})

    sysroot = Path(_run([rustc, "--print", "sysroot"], source_root)).resolve()
    compiler = shutil.which(rustc)
    prefixes = list(dict.fromkeys([sysroot, Path(compiler).resolve().parent.parent] if compiler else [sysroot]))
    notices, seen = [], set()
    for index, prefix in enumerate(prefixes):
        for suffix, recursive in ((".", False), ("share/doc/rust", True),
                                  ("share/doc/rustc", True), ("share/licenses/rust", True),
                                  ("share/licenses/rust-std", True),
                                  ("lib/rustlib/src/rust", False)):
            root = prefix / suffix
            if not root.is_dir():
                continue
            files = [(source, relative) for source, relative in _notice_files(root, recursive=recursive)
                     if source.resolve() not in seen]
            seen.update(source.resolve() for source, _ in files)
            notices.extend(copy_notices(files, Path("toolchain") / str(index) / suffix))
    if not notices:
        raise RuntimeError("Rust toolchain notices are missing; install the matching toolchain's documentation")
    return {"target": target, "crates": crates,
            "toolchain": {"rustc": _run([rustc, "--version"], source_root), "notices": notices}}
