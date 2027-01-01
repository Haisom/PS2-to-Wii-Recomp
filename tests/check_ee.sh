#!/usr/bin/env bash
# The main processor's instructions: a synthetic program (tests/ee) that stores what each of them gives, translated, run on this
# machine and on big-endian PowerPC under QEMU, and held against an independent model of the processor. No game data is involved.
set -euo pipefail
cd "$(dirname "$0")/.."
native=third_party/ps2-native-recomp
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
log=$scratch/build.log
fail() { grep -E 'error|undefined|FAILED' "$log" | head -40; exit 1; }

build() {
    local name=$1
    shift
    ${CXX_FOR_BUILD:-c++} -std=c++20 -O1 -w -I "$native/runtime/include" -I "$native/runtime/src" -I "$native/recomp" \
        "${@/#/$native/recomp/}" "$native/runtime/src/os.cpp" -o "$scratch/$name" >>"$log" 2>&1 || fail
}
build eerecomp main.cpp analysis.cpp codegen.cpp eerecomp_gen.cpp elf.cpp r5900.cpp snr2.cpp &
build vurecomp vurecomp.cpp vurecomp_gen.cpp vufast_gen.cpp &
wait
python3 tests/ee/gen_suite.py --out "$scratch/gen" --clang "${CLANG:-clang}" --eerecomp "$scratch/eerecomp" --vurecomp "$scratch/vurecomp"

check() {
    local name=$1 emulator=$2
    shift 2
    # (the console's arithmetic bit by bit: PS2_FAST_FP, the runner's default, is the host's)
    cmake -S wii -B "$scratch/$name" -G Ninja -DPS2_GENERATED="$scratch/gen/cpp" -DPS2_FAST_FP=OFF "$@" >>"$log" 2>&1 &&
        cmake --build "$scratch/$name" --target ps2check >>"$log" 2>&1 || fail
    python3 tests/ee/check_suite.py --elf "$scratch/gen/suite.elf" --slots "$scratch/gen/slots.json" --quiet \
        --runner "$scratch/$name/ps2check" --dump "$scratch/$name.dump" ${emulator:+--emulator "$emulator"}
}
check host ''
check ppc-be qemu-ppc -DCMAKE_TOOLCHAIN_FILE="$PWD/wii/cmake/powerpc-linux-gnu.cmake"
echo "Passed the main processor's instructions on this machine and on big-endian PowerPC"
