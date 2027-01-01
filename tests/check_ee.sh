#!/usr/bin/env bash
# The main processor's instructions: a synthetic program (tests/ee) that stores what each of them gives, translated, run on this
# machine and on big-endian PowerPC under QEMU, and held against an independent model of the processor. A second program goes
# through the DMA, the vector units, VIF, GIF and GS, and must leave the same memory and pictures on both. No game data is involved.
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
python3 tests/ee/machine_program.py "$scratch/machine" "${CLANG:-clang}" >/dev/null
"$scratch/eerecomp" "$scratch/machine/machine.elf" --out "$scratch/machine/cpp" >>"$log"
mkdir "$scratch/machine/no_vu"
"$scratch/vurecomp" "$scratch/machine/no_vu" "$scratch/machine/cpp" >>"$log"
python3 wii/tools/mkiso.py "$scratch/machine.iso" "$scratch/machine/machine.elf" >/dev/null

check() {
    local name=$1 emulator=$2
    shift 2
    # (the console's arithmetic bit by bit: PS2_FAST_FP, the runner's default, is the host's)
    cmake -S wii -B "$scratch/$name" -G Ninja -DPS2_GENERATED="$scratch/gen/cpp" -DPS2_FAST_FP=OFF "$@" >>"$log" 2>&1 &&
        cmake --build "$scratch/$name" --target ps2check >>"$log" 2>&1 || fail
    python3 tests/ee/check_suite.py --elf "$scratch/gen/suite.elf" --slots "$scratch/gen/slots.json" --quiet \
        --runner "$scratch/$name/ps2check" --dump "$scratch/$name.dump" ${emulator:+--emulator "$emulator"}
    # (the same build with the other program in it)
    cmake -S wii -B "$scratch/$name" -DPS2_GENERATED="$scratch/machine/cpp" >>"$log" 2>&1 &&
        cmake --build "$scratch/$name" --target ps2check >>"$log" 2>&1 || fail
    mkdir "$scratch/run-$name"
    PS2_GS=soft PS2_ONE_THREAD=1 PS2_DUMP="$scratch/run-$name/ram.bin" timeout 600 $emulator "$scratch/$name/ps2check" --disc "$scratch/machine.iso" \
        --frames 30 --frames-dir "$scratch/run-$name" --frame-every 10 >"$scratch/run-$name/log" 2>&1 || { tail -n 20 "$scratch/run-$name/log"; exit 1; }
}
check host ''
check ppc-be qemu-ppc -DCMAKE_TOOLCHAIN_FILE="$PWD/wii/cmake/powerpc-linux-gnu.cmake"
# (the loop that finds a program's code by running it, on one that hides two pieces)
python3 tests/ee/hidden_program.py "$scratch/hidden.elf" "$scratch/hidden.pnach"
python3 wii/tools/mkiso.py "$scratch/hidden.iso" "$scratch/hidden.elf" >/dev/null
python3 wii/tools/explore.py "$scratch/hidden.elf" --disc "$scratch/hidden.iso" --work "$scratch/hidden" --frames 20 \
    --pnach "$scratch/hidden.pnach" --pnach-section "Another third word" --pnach-section "A word every frame" \
    --eerecomp "$scratch/eerecomp" --vurecomp "$scratch/vurecomp" | tee "$scratch/hidden.log"
grep -q '^round 3: ran to the end; 0 new entries' "$scratch/hidden.log"
# It ends by tuning the translation for the Wii, which has to leave the run as it was.
grep -q '^tuned: .*; the run is the same$' "$scratch/hidden.log"
PS2_DUMP="$scratch/hidden.ram" "$scratch/hidden/build/ps2check" --disc "$scratch/hidden.iso" --patches "$scratch/hidden/patches.txt" --frames 20 >>"$log" 2>&1
python3 -c 'import struct, sys
got = struct.unpack_from("<13I", open(sys.argv[1], "rb").read(), 0x300000)
assert got[1:4] == (0x600D0001, 0x600D0002, 0x600DBEEF) and got[8] == 0 and got[12] == 0xCAFE0001, [hex(w) for w in got]' "$scratch/hidden.ram"
# A vector program that only moves a strip's vertices leaves that to GX: every strip is held against the program's own, and the
# pictures GX makes with and without are compared. One that bends vertices is held against its own numbers. (The one that does
# not fit only jumps to the program that draws.)
python3 tests/ee/strip_program.py "$scratch/strip.elf"
python3 wii/tools/mkiso.py "$scratch/strip.iso" "$scratch/strip.elf" >/dev/null
${CXX_FOR_BUILD:-c++} -std=c++20 -O1 -w -I "$native/runtime/include" "$native/recomp/ioprecomp.cpp" -o "$scratch/iopblocks"
python3 wii/tools/explore.py "$scratch/strip.elf" --disc "$scratch/strip.iso" --work "$scratch/strip" --frames 61 \
    --iopblocks "$scratch/iopblocks" --eerecomp "$scratch/eerecomp" --vurecomp "$scratch/vurecomp" | tee "$scratch/strip.log"
grep -q '^1 more vector programs lie in memory' "$scratch/strip.log"
test -s "$scratch/strip/generated/vu1_unseen_000.cpp"
grep -q '^strips for GX: 1 vector programs leave their vertices to it, 1 bend vertices in paired singles, 1 do not fit; the run is the same' "$scratch/strip.log"
# The program that only calls the others starts without its vector registers (recomp/vufast_gen.cpp, light_start), and all of them
# together do what the interpreter does (its exact sums round a few pixels' edges differently).
grep -q '^full: {' "$scratch"/strip/generated/vu1_*.cpp
for how in PS2_VU_CHECK_NOTHING PS2_VU_INTERPRET; do
    mkdir -p "$scratch/strip-$how/frames"
    env "$how=1" PS2_NO_VU_STRIPS=1 PS2_GS=soft PS2_DUMP="$scratch/strip-$how/ram.bin" "$scratch/strip/build/ps2check" --disc "$scratch/strip.iso" --frames 61 \
        --frame-every 30 --frames-dir "$scratch/strip-$how/frames" >>"$log" 2>&1
done
cmp "$scratch"/strip-*/ram.bin
PYTHONPATH=wii/tools python3 -c 'import sys, explore
from pathlib import Path
assert explore.far_apart(*map(Path, sys.argv[1:])) < 0.01' "$scratch"/strip-*
mkdir "$scratch/run-gx"
PS2_GS=gpu PS2_ONE_THREAD=1 "$scratch/host/ps2check" --disc "$scratch/machine.iso" --frames 30 --frames-dir "$scratch/run-gx" --frame-every 10 >>"$log" 2>&1
python3 tests/ee/check_machine.py "$scratch/run-host" "$scratch/run-ppc-be" "$scratch/run-gx"
echo "Passed the main processor's instructions on this machine and on big-endian PowerPC"
