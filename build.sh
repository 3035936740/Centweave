#!/usr/bin/env bash
# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
# Native Linux/macOS build. CC/CXX can select alternative compilers.
#   ./build.sh                 Release build, output in bin/
#   ./build.sh --debug         Debug build
#   ./build.sh --test          Build everything and run CTest
#   ./build.sh --package       Produce a portable archive under build/*/packages
#   ./build.sh --prefix DIR    Install into DIR instead of the shared bin/
#   ./build.sh --jobs N        Parallel jobs (default 1: safe on machines with <1 GiB RAM)
set -euo pipefail
root="$(cd "$(dirname "$0")" && pwd)"
platform="$(uname -s)"
case "$platform" in
    Linux) platform=linux ;;
    Darwin) platform=macos ;;
    *) echo "Use build.bat for Windows builds." >&2; exit 2 ;;
esac
config=Release jobs=1 test=0 package=0 prefix="$root/bin"
cc="${CC:-cc}"
cxx="${CXX:-c++}"
while [ $# -gt 0 ]; do
    case "$1" in
        --debug) config=Debug ;;
        --test) test=1 ;;
        --package) package=1 ;;
        --prefix)
            [[ -n ${2:-} ]] || { echo "--prefix requires a directory" >&2; exit 2; }
            prefix="$2"; shift ;;
        --jobs)
            [[ ${2:-} =~ ^[1-9][0-9]*$ ]] || { echo "--jobs requires a positive integer" >&2; exit 2; }
            jobs="$2"; shift ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done
toolchain="$root/.toolchain"
if [ -d "$toolchain/bin" ]; then
    export PATH="$toolchain/bin:$PATH"
    export CMAKE_PREFIX_PATH="$toolchain/root/usr${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
fi
for tool in "$cc" "$cxx" cmake ninja python3; do
    command -v "$tool" >/dev/null || { echo "Required build tool not found: $tool" >&2; exit 1; }
done
if [ "$package" = 1 ]; then
    command -v cpack >/dev/null || { echo "Required packaging tool not found: cpack" >&2; exit 1; }
fi
if ! python3 - "$root" <<'PY'
from pathlib import Path
import json
import sys

root = Path(sys.argv[1])
lock = json.loads((root / 'dependencies.lock.json').read_text(encoding='utf-8'))
sys.exit(not all((root / 'third_party/sources' / item['name']).is_dir() for item in lock['dependencies']))
PY
then
    python3 "$root/tools/bootstrap.py"
fi
if ! python3 - "$root" <<'PY'
from pathlib import Path
import json
import sys

resources = Path(sys.argv[1]) / 'resources'
manifest = json.loads((resources / 'resource_manifest.json').read_text(encoding='utf-8'))
sys.exit(not all((resources / item['file']).is_file() for item in manifest['resources']))
PY
then
    python3 "$root/tools/fetch_resources.py"
fi
python3 "$root/tools/verify_resources.py"
build="$root/build/$platform-$(basename "$cxx")-$(echo "$config" | tr '[:upper:]' '[:lower:]')"
linker=()
if [[ $platform == linux ]] && command -v ld.lld >/dev/null; then
    linker=(-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld -DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=lld -DCMAKE_MODULE_LINKER_FLAGS=-fuse-ld=lld)
fi
cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE="$config" \
    "-DCMAKE_C_COMPILER=$cc" "-DCMAKE_CXX_COMPILER=$cxx" \
    "-DCMAKE_C_FLAGS_RELEASE=-O2 -DNDEBUG" "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG" \
    "${linker[@]}"
if [ "$test" = 1 ]; then
    cmake --build "$build" --parallel "$jobs"
    ctest --test-dir "$build" --output-on-failure -L centweave
else
    cmake --build "$build" --parallel "$jobs" --target Centweave
fi
cmake --install "$build" --prefix "$prefix" --component CentweaveRuntime >/dev/null
if [ "$package" = 1 ]; then
    cpack --config "$build/CPackConfig.cmake" -C "$config" -G TGZ
fi
echo "Build succeeded. Run: $prefix/Centweave"
