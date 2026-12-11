#!/usr/bin/env bash
# Matched Clang/compiler-rt 24 for Ubuntu 26.04 amd64. Resolve the current
# complete package set from apt.llvm.org's signed index: that repository rotates
# snapshot .debs out of its pool, so pinning an old pool filename is not durable.
# The signing-key fingerprint is pinned below; package hashes and versions are
# taken only from the index covered by its verified InRelease signature.
# See DEVELOPING.md for provenance, host dependencies and platform boundaries.
set -euo pipefail

key_fingerprint=6084F3CF814B57C1CF12EFD515CF4D18AF4F7421
repo=https://apt.llvm.org/resolute
distribution=llvm-toolchain-resolute
root=${1:-${XDG_DATA_HOME:-$HOME/.local/share}/toolchains/llvm-24}
root=$(realpath -m -- "$root")
source /etc/os-release
if [[ ${ID:-} != ubuntu || ${VERSION_ID:-} != 26.04 || $(uname -m) != x86_64 ]]; then
    echo 'This matched package set requires Ubuntu 26.04 x86_64.' >&2
    exit 1
fi
for command in curl dpkg-deb gpg gpgv python3 sha256sum; do
    command -v "$command" >/dev/null
done

work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
curl --fail --location --retry 5 --retry-all-errors "$repo/dists/$distribution/InRelease" \
    -o "$work/InRelease"
curl --fail --location --retry 5 --retry-all-errors https://apt.llvm.org/llvm-snapshot.gpg.key \
    -o "$work/llvm-snapshot.gpg.key"
actual_fingerprint=$(gpg --show-keys --with-colons "$work/llvm-snapshot.gpg.key" |
    awk -F: '$1 == "fpr" { print $10; exit }')
if [[ $actual_fingerprint != "$key_fingerprint" ]]; then
    echo "Unexpected apt.llvm.org signing-key fingerprint: $actual_fingerprint" >&2
    exit 1
fi
gpg --batch --yes --dearmor --output "$work/keyring.gpg" "$work/llvm-snapshot.gpg.key"
gpgv --keyring "$work/keyring.gpg" --output "$work/Release" "$work/InRelease"

# The signed Release names the exact compressed package index and its digest.
python3 - "$work/Release" "$work/Packages.gz.sha256" "$work/Packages.gz.size" <<'PY'
import re
import sys
from pathlib import Path

release = Path(sys.argv[1]).read_text(encoding='utf-8')
inside = False
matches = []
for line in release.splitlines():
    if line == 'SHA256:':
        inside = True
        continue
    if inside and line and not line[0].isspace():
        break
    if inside:
        fields = line.split()
        if len(fields) == 3 and fields[2] == 'main/binary-amd64/Packages.gz':
            if not re.fullmatch(r'[0-9a-fA-F]{64}', fields[0]) or not fields[1].isdigit():
                raise SystemExit('Malformed Packages.gz entry in signed Release')
            matches.append((fields[0].lower(), fields[1]))
if len(matches) != 1:
    raise SystemExit('Signed Release does not name exactly one amd64 package index')
Path(sys.argv[2]).write_text(matches[0][0] + '\n', encoding='ascii')
Path(sys.argv[3]).write_text(matches[0][1] + '\n', encoding='ascii')
PY

index_url="$repo/dists/$distribution/main/binary-amd64/Packages.gz"
curl --fail --location --retry 5 --retry-all-errors "$index_url" -o "$work/Packages.gz"
printf '%s  %s\n' "$(<"$work/Packages.gz.sha256")" "$work/Packages.gz" | sha256sum --check --status
[[ $(stat -c %s "$work/Packages.gz") == "$(<"$work/Packages.gz.size")" ]]

# Select one coherent LLVM 24 build, never a mix of versions or architectures.
python3 - "$work/Packages.gz" "$work/packages.tsv" <<'PY'
import gzip
import re
import sys
from pathlib import Path

required = {
    'clang-24',
    'libclang-common-24-dev',
    'libclang-cpp24',
    'libclang-rt-24-dev',
    'libllvm24',
    'llvm-24',
}
entries = {}
for paragraph in gzip.open(sys.argv[1], 'rt', encoding='utf-8').read().split('\n\n'):
    fields = {}
    for line in paragraph.splitlines():
        if line and not line[0].isspace() and ': ' in line:
            key, value = line.split(': ', 1)
            fields[key] = value
    package = fields.get('Package')
    if package in required:
        if package in entries:
            raise SystemExit(f'Package index contains duplicate {package} records')
        entries[package] = fields

if entries.keys() != required:
    raise SystemExit(f'Package index is incomplete: missing {sorted(required - entries.keys())}')
versions = {fields.get('Version') for fields in entries.values()}
if len(versions) != 1:
    raise SystemExit(f'Package index mixes LLVM versions: {sorted(versions)}')
version = versions.pop()
if not version.startswith('1:24~++'):
    raise SystemExit(f'Unexpected LLVM 24 package version: {version}')

out = []
for package in sorted(required):
    fields = entries[package]
    filename = fields.get('Filename', '')
    size = fields.get('Size', '')
    sha256 = fields.get('SHA256', '')
    if fields.get('Architecture') != 'amd64':
        raise SystemExit(f'{package} is not the amd64 package')
    if not filename.startswith('pool/main/l/llvm-toolchain-snapshot/') or '..' in filename:
        raise SystemExit(f'{package} has an unexpected package path: {filename}')
    if not size.isdigit() or not re.fullmatch(r'[0-9a-fA-F]{64}', sha256):
        raise SystemExit(f'{package} has incomplete size/hash metadata')
    out.append(f'{sha256.lower()}\t{size}\t{package}\t{version}\t{filename}')
Path(sys.argv[2]).write_text('\n'.join(out) + '\n', encoding='ascii')
PY

version=$(cut -f4 "$work/packages.tsv" | sort -u)
if [[ -f $root/VERSION && $(<"$root/VERSION") != "$version" ]]; then
    echo "Refusing to mix LLVM package versions in $root; choose a new directory." >&2
    exit 1
fi
mkdir -p "$root/packages" "$root/bin"

while IFS=$'\t' read -r sha size package package_version filename; do
    deb="$root/packages/${filename##*/}"
    if [[ -f $deb ]] && { [[ $(stat -c %s "$deb") != "$size" ]] ||
        ! printf '%s  %s\n' "$sha" "$deb" | sha256sum --check --status; }; then
        rm -f -- "$deb"
    fi
    if [[ ! -f $deb ]]; then
        curl --fail --location --retry 5 --retry-all-errors "$repo/$filename" -o "$deb"
    fi
    [[ $(stat -c %s "$deb") == "$size" ]]
    printf '%s  %s\n' "$sha" "$deb" | sha256sum --check --status
    [[ $(dpkg-deb -f "$deb" Package) == "$package" ]]
    [[ $(dpkg-deb -f "$deb" Version) == "$package_version" ]]
    [[ $(dpkg-deb -f "$deb" Architecture) == amd64 ]]
    dpkg-deb --extract "$deb" "$root"
done < "$work/packages.tsv"

# Keep the compiler's private LLVM shared libraries scoped to tool processes.
for tool in clang-24 clang++-24 llvm-symbolizer-24 llvm-symbolizer; do
    cat > "$root/bin/$tool" <<'WRAPPER'
#!/usr/bin/env bash
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
tool=${0##*/}
tool=${tool%-24}
export LD_LIBRARY_PATH="$root/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
exec "$root/usr/lib/llvm-24/bin/$tool" "$@"
WRAPPER
    chmod +x "$root/bin/$tool"
done
{
    printf 'export IMPULSE_LLVM_ROOT=%q\n' "$root"
    printf 'export PATH=%q/bin:"$PATH"\n' "$root"
    printf 'export CC=clang-24 CXX=clang++-24\n'
    printf 'export ASAN_SYMBOLIZER_PATH=%q\n' "$root/bin/llvm-symbolizer"
} > "$root/env.sh"

compiler="$root/bin/clang++-24"
compiler_version=$("$compiler" --version)
grep -q 'clang version 24\.' <<<"$compiler_version"
resource=$("$compiler" -print-resource-dir)
runtime=$("$compiler" -print-file-name=libclang_rt.asan-x86_64.a)
[[ $resource == "$root/"* && $runtime == "$resource/"* && -f $runtime ]]
symbolizer_version=$("$root/bin/llvm-symbolizer" --version)
grep -q 'LLVM version 24\.' <<<"$symbolizer_version"

# Compile and execute a clean ASan/UBSan binary so the extracted resource files
# and dynamically linked compiler libraries are validated together.
cat > "$work/runtime-smoke.c" <<'C'
#include <stdlib.h>
int main(void) {
    int *value = malloc(sizeof(*value));
    if(!value)
        return 2;
    *value = 24;
    int result = *value;
    free(value);
    return result == 24 ? 0 : 1;
}
C
"$root/bin/clang-24" -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$work/runtime-smoke.c" -o "$work/runtime-smoke"
ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 "$work/runtime-smoke"

{
    printf 'Repository: %s\nDistribution: %s\n' "$repo" "$distribution"
    printf 'Signing key fingerprint: %s\n' "$key_fingerprint"
    printf 'Signed Release date: %s\n' "$(sed -n 's/^Date: //p' "$work/Release")"
    printf 'Packages.gz SHA-256: %s\n' "$(<"$work/Packages.gz.sha256")"
    printf 'LLVM package version: %s\nCompiler: %s\n' "$version" "$compiler"
    printf '%s\n' "$compiler_version"
    printf 'Symbolizer: %s\n%s\n' "$root/bin/llvm-symbolizer" "$symbolizer_version"
    printf 'Resource directory: %s\nASan runtime: %s\n' "$resource" "$runtime"
    sha256sum "$runtime"
    printf 'Package SHA-256 / size / name / path:\n'
    cut -f1,2,3,5 "$work/packages.tsv"
    printf 'ASan/UBSan compile and run: passed\n'
    printf 'Environment: source %q\n' "$root/env.sh"
} | tee "$root/toolchain-evidence.txt"
printf '%s\n' "$version" > "$root/VERSION.tmp"
mv "$root/VERSION.tmp" "$root/VERSION"
