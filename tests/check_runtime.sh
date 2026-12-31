#!/usr/bin/env bash
# The runtime's own tests (tests/runtime) on this machine and on big-endian PowerPC under QEMU. No game data is involved.
set -euo pipefail
cd "$(dirname "$0")/.."
jobs=${JOBS:-$(nproc)}
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
suite() {
    local name=$1
    shift
    cmake -S tests/runtime -B "$scratch/$name" -G Ninja "$@" >"$scratch/$name.log" 2>&1 &&
        cmake --build "$scratch/$name" -j "$jobs" >>"$scratch/$name.log" 2>&1 ||
        { grep -E 'error|undefined|FAILED' "$scratch/$name.log" | head -40; exit 1; }
    ctest --test-dir "$scratch/$name" -j "$jobs" --output-on-failure >"$scratch/$name.log" 2>&1 || { tail -n 60 "$scratch/$name.log"; exit 1; }
}
suite host
suite ppc-be -DCMAKE_TOOLCHAIN_FILE="$PWD/wii/cmake/powerpc-linux-gnu.cmake"
echo "Passed the runtime tests on this machine and on big-endian PowerPC: $(grep -c ' Passed ' "$scratch/ppc-be.log") each"
