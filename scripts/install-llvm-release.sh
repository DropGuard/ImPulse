#!/usr/bin/env bash
# Install the official Linux x86-64 release without changing PATH or system packages.
set -euo pipefail
version=23.1.7
archive="LLVM-$version-Linux-X64.tar.xz"
sha256=18d3b71c62d87d2593e10fb8043b2c7484f3467fd2628c0055ff4629bfe48d78
url="https://github.com/llvm/llvm-project/releases/download/llvmorg-$version/$archive"
root="${1:-$HOME/.local/share/toolchains/llvm-$version}"
[[ $(uname -s) == Linux && $(uname -m) == x86_64 ]]
# Require a recent GitHub CLI with attestation support; never skip verification.
gh attestation verify --help >/dev/null
if [[ -e "$root" ]]; then
    echo "Destination already exists: $root; choose a new empty installation path." >&2
    exit 1
fi
root=$(realpath -m "$root")
mkdir -p "${XDG_CACHE_HOME:-$HOME/.cache}"
download=$(mktemp -d "${XDG_CACHE_HOME:-$HOME/.cache}/impulse-llvm-download.XXXXXX")
trap 'rm -rf "$download"' EXIT
curl -fL --retry 3 "$url" -o "$download/$archive"
curl -fL --retry 3 "$url.jsonl" -o "$download/$archive.jsonl"
printf '%s  %s\n' "$sha256" "$download/$archive" | sha256sum --check
# Verify both the release tag and the official binary-producing workflow.
gh attestation verify "$download/$archive" --repo llvm/llvm-project \
    --bundle "$download/$archive.jsonl" --source-ref "refs/tags/llvmorg-$version" \
    --signer-workflow llvm/llvm-project/.github/workflows/release-binaries.yml \
    --format json > "$download/attestation-verification.json"
mkdir -p "$root"
tar -xJf "$download/$archive" -C "$root" --strip-components=1
cp "$download/attestation-verification.json" "$root/attestation-verification.json"
{
    printf 'Official release: %s\nArchive SHA256: %s\n' "$url" "$sha256"
    printf 'Compiler: %s\n' "$(realpath "$root/bin/clang++")"
    "$root/bin/clang++" --version
    test "$("$root/bin/clang++" -dumpversion)" = "$version"
    "$root/bin/clang++" -print-resource-dir
    runtime="$("$root/bin/clang++" -print-runtime-dir)/libclang_rt.asan.a"
    test -f "$runtime"
    printf 'ASan runtime: %s\n' "$runtime"
    sha256sum "$runtime"
    printf 'Symbolizer: %s\n' "$root/bin/llvm-symbolizer"
    "$root/bin/llvm-symbolizer" --version
} | tee "$root/toolchain-evidence.txt"
