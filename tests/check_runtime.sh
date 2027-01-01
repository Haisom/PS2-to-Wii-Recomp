#!/usr/bin/env bash
# The tests of the runtime (tests/runtime) and of the Wii side's modules (tests/modules, for wii/wl) on this machine and on
# big-endian PowerPC under QEMU. No game data is involved.
set -euo pipefail
cd "$(dirname "$0")/.."
jobs=${JOBS:-$(nproc)}
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
suite() {
    local sources=$1 name=$1-$2
    shift 2
    cmake -S "tests/$sources" -B "$scratch/$name" -G Ninja "$@" >"$scratch/$name.log" 2>&1 &&
        cmake --build "$scratch/$name" -j "$jobs" >>"$scratch/$name.log" 2>&1 ||
        { grep -E 'error|undefined|FAILED' "$scratch/$name.log" | head -40; exit 1; }
    # (a container's /dev/shm, which the file tests take otherwise, is too small for them)
    TMPDIR=$scratch ctest --test-dir "$scratch/$name" -j "$jobs" --output-on-failure >"$scratch/$name.log" 2>&1 || { tail -n 60 "$scratch/$name.log"; exit 1; }
}
cross=-DCMAKE_TOOLCHAIN_FILE="$PWD/wii/cmake/powerpc-linux-gnu.cmake"
suite runtime host
suite runtime ppc-be "$cross"
# (a state file saved on one byte order is the other's, byte for byte)
"$scratch/runtime-host/state_file" "$scratch/host.state" >/dev/null 2>&1
qemu-ppc "$scratch/runtime-ppc-be/state_file" "$scratch/ppc-be.state" >/dev/null 2>&1
cmp "$scratch/host.state" "$scratch/ppc-be.state"
suite modules host
suite modules ppc-be "$cross"
passed() { grep -c ' Passed ' "$scratch/$1.log"; }
echo "Passed the runtime's and the modules' tests on this machine and on big-endian PowerPC: $(passed runtime-ppc-be) and $(passed modules-ppc-be) each"
