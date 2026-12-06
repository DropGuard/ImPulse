#!/usr/bin/env bash
# Matched Clang/compiler-rt snapshot for Ubuntu 26.04 amd64; no system upgrade.
# Hashes below are from apt.llvm.org's signed resolute Packages index,
# verified 2026-12-06 with key 6084F3CF814B57C1CF12EFD515CF4D18AF4F7421.
# See DEVELOPING.md for provenance, host dependencies and platform boundaries.
set -euo pipefail

version='24~++20261205085308+acd5a4509fc9-1~exp1~20261205205534.387'
revision=acd5a4509fc9
root=${1:-${XDG_DATA_HOME:-$HOME/.local/share}/toolchains/llvm-24-$revision}
root=$(realpath -m -- "$root")
source /etc/os-release
if [[ ${ID:-} != ubuntu || ${VERSION_ID:-} != 26.04 || $(uname -m) != x86_64 ]]; then
    echo 'This pinned package set requires Ubuntu 26.04 x86_64.' >&2
    exit 1
fi
for command in curl dpkg-deb sha256sum; do
    command -v "$command" >/dev/null
done
if [[ -f $root/VERSION && $(<"$root/VERSION") != "$version" ]]; then
    echo "Refusing to mix LLVM snapshots in $root; choose a new directory." >&2
    exit 1
fi
mkdir -p "$root/packages" "$root/bin"
printf '%s\n' "$version" > "$root/VERSION"
base=https://apt.llvm.org/resolute/pool/main/l/llvm-toolchain-snapshot
while read -r sha package; do
    deb="$root/packages/${package}_${version}_amd64.deb"
    if [[ ! -f $deb ]]; then
        curl --fail --location --retry 5 --retry-all-errors \
            "$base/${deb##*/}" -o "$deb"
    fi
    printf '%s  %s\n' "$sha" "$deb" | sha256sum --check --status
    [[ $(dpkg-deb -f "$deb" Version) == "1:$version" ]]
    dpkg-deb --extract "$deb" "$root"
done <<'PACKAGES'
be62caa284826f6399f1a0c9c87be712f2b89add5feda0dbb01f2840e0cf4c18 clang-24
c98e02d7d94dae0e1f4e9bb0469b74de951082cc7d478768977979b393c38ab4 libclang-common-24-dev
a4d286ad49c1676cad004ed0fad0e7e7b397ff63f7c70155288b1f7ead1fd4d9 libclang-cpp24
ad37e93254f908f37ca8d8179a5873ffbc6d4a0afba089cd91122415161afc71 libclang-rt-24-dev
9ea08a7c21714b0b4a6e0e995f9f70a1146a18cc44bf64c6d09b89575bb811e2 libllvm24
9740f9af5a3616e308b00d86829d1f0fc7b6123718b930f1975502ef60db78f4 llvm-24
PACKAGES

# The extracted compiler needs its own LLVM shared libraries. Limit that
# environment to tool processes; do not inject it into Qt or test executables.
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
    printf 'export ASAN_SYMBOLIZER_PATH=%q TSAN_SYMBOLIZER_PATH=%q\n' \
        "$root/bin/llvm-symbolizer" "$root/bin/llvm-symbolizer"
} > "$root/env.sh"

compiler="$root/bin/clang++-24"
resource=$("$compiler" -print-resource-dir)
runtime=$("$compiler" -print-file-name=libclang_rt.tsan-x86_64.a)
[[ $resource == "$root/"* && $runtime == "$resource/"* && -f $runtime ]]
{
    printf 'LLVM package version: 1:%s\nCompiler: %s\n' "$version" "$compiler"
    "$compiler" --version
    printf 'Symbolizer: %s\n' "$root/bin/llvm-symbolizer"
    "$root/bin/llvm-symbolizer" --version
    printf 'Resource directory: %s\nTSan runtime: %s\n' "$resource" "$runtime"
    sha256sum "$runtime"
    printf 'Environment: source %q\n' "$root/env.sh"
} | tee "$root/toolchain-evidence.txt"
