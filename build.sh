#!/usr/bin/env bash
# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
# Linux build with clang. Uses system clang/cmake/ninja when installed, otherwise a
# project-local toolchain in .toolchain (created by tools/linux-toolchain.sh, no root).
#   ./build.sh                 Release build, output in bin/
#   ./build.sh --debug         Debug build
#   ./build.sh --test          Build everything and run CTest
#   ./build.sh --jobs N        Parallel jobs (default 1: safe on machines with <1 GiB RAM)
set -euo pipefail
root="$(cd "$(dirname "$0")" && pwd)"
config=Release jobs=1 test=0
while [ $# -gt 0 ]; do
    case "$1" in
        --debug) config=Debug ;;
        --test) test=1 ;;
        --jobs) jobs="$2"; shift ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done
toolchain="$root/.toolchain"
if [ -d "$toolchain/bin" ]; then
    export PATH="$toolchain/bin:$PATH"
    export CMAKE_PREFIX_PATH="$toolchain/root/usr${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
fi
for tool in clang clang++ cmake ninja python3; do
    command -v "$tool" >/dev/null || { echo "Missing $tool. Run tools/linux-toolchain.sh or install it." >&2; exit 1; }
done
[ -d "$root/third_party/sources/sdl" ] || python3 "$root/tools/bootstrap.py"
build="$root/build/linux-clang-$(echo "$config" | tr '[:upper:]' '[:lower:]')"
linker=()
if command -v ld.lld >/dev/null; then linker=(-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld -DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=lld -DCMAKE_MODULE_LINKER_FLAGS=-fuse-ld=lld); fi
cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE="$config" \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    "-DCMAKE_C_FLAGS_RELEASE=-O2 -DNDEBUG" "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG" \
    "${linker[@]}"
if [ "$test" = 1 ]; then
    cmake --build "$build" --parallel "$jobs"
    ctest --test-dir "$build" --output-on-failure -L centweave
else
    cmake --build "$build" --parallel "$jobs" --target Centweave
fi
cmake --install "$build" --prefix "$root/bin" --component CentweaveRuntime >/dev/null
echo "Build succeeded. Run: $root/bin/Centweave"
