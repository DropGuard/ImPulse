#!/usr/bin/env bash
# Record the distro compiler/runtime pair used by the shared Linux presets.
set -euo pipefail
compiler=/usr/lib/llvm-21/bin/clang++
clang_package=$(dpkg-query -W -f='${Version}' clang-21)
runtime_package=$(dpkg-query -W -f='${Version}' libclang-rt-21-dev)
test "$clang_package" = "$runtime_package"
printf 'Compiler: %s\n' "$(realpath "$compiler")"
"$compiler" --version
/usr/lib/llvm-21/bin/clang-scan-deps --version
resource=$("$compiler" -print-resource-dir)
runtime=$("$compiler" -print-file-name=libclang_rt.asan-x86_64.a)
test -f "$runtime"
printf 'Resource directory: %s\nASan runtime: %s\n' "$resource" "$runtime"
dpkg-query -S "$runtime"
sha256sum "$runtime"
/usr/lib/llvm-21/bin/llvm-symbolizer --version
dpkg-query -W -f='${Package}\t${Version}\n' \
    clang-21 libclang-rt-21-dev llvm-21 libllvm21 libclang-cpp21
