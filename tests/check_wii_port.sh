#!/usr/bin/env bash
# The Wii runner of wii/ around the synthetic boot ELF: boot it from its disc image in the PC checker, on this machine and on
# big-endian PowerPC under QEMU, then link the Wii program with devkitPPC. No game data is involved.
set -euo pipefail
cd "$(dirname "$0")/.."
native=third_party/ps2-native-recomp
: "${DEVKITPRO:=/opt/devkitpro}"
export DEVKITPRO
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
log=$scratch/build.log

${CXX_FOR_BUILD:-c++} -std=c++20 -O1 -w -I "$native/runtime/include" -I "$native/runtime/src" -I "$native/recomp" \
    "$native"/recomp/{main,analysis,codegen,eerecomp_gen,elf,r5900,snr2}.cpp "$native/runtime/src/os.cpp" \
    -o "$scratch/eerecomp"
${CXX_FOR_BUILD:-c++} -std=c++20 -O1 -w -I "$native/runtime/include" -I "$native/runtime/src" -I "$native/recomp" \
    "$native"/recomp/{vurecomp,vurecomp_gen,vufast_gen}.cpp "$native/runtime/src/os.cpp" -o "$scratch/vurecomp"
python3 tests/ee_disc.py "$scratch/ee.iso"
python3 ps2wii.py scaffold "$scratch/ee.iso" -o "$scratch/title" >"$log"
"$scratch/eerecomp" "$scratch/title/assets/game.elf" --out "$scratch/generated" >>"$log"
mkdir "$scratch/programs"
"$scratch/vurecomp" "$scratch/programs" "$scratch/generated" >>"$log"

build() {
    local name=$1 target=$2
    shift 2
    cmake -S wii -B "$scratch/$name" -G Ninja -DPS2_GENERATED="$scratch/generated" "$@" >>"$log" 2>&1 &&
        cmake --build "$scratch/$name" --target "$target" >>"$log" 2>&1 ||
        { grep -E 'error|undefined|FAILED' "$log" | head -40; exit 1; }
}
boot() {
    # The program returns to nowhere, which stops the run. What counts is that the disc was read and its code ran.
    "$@" --disc "$scratch/ee.iso" --frames 3 >"$scratch/run.log" 2>&1 || true
    grep -q "$expected" "$scratch/run.log" || { tail -n 30 "$scratch/run.log"; exit 1; }
}
expected=${EXPECTED:-'no translated code at'}

build host ps2check
boot "$scratch/host/ps2check"
echo "Booted the synthetic disc on this machine"
build ppc-be ps2check -DCMAKE_TOOLCHAIN_FILE="$PWD/wii/cmake/powerpc-linux-gnu.cmake"
boot qemu-ppc "$scratch/ppc-be/ps2check"
echo "Booted the synthetic disc on big-endian PowerPC"
build wii all -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/Wii.cmake"
for dol in ps2wii ps2wii_loader; do [ "$(stat -c %s "$scratch/wii/$dol.dol")" -gt 256 ]; done
cmake --build "$scratch/wii" --target ps2wii_app >>"$log" 2>&1
python3 - "$scratch/wii/app.zip" <<'PY'
import sys, zipfile
names = [n.rsplit('/', 1)[1] for n in zipfile.ZipFile(sys.argv[1]).namelist() if not n.endswith('/')]
assert sorted(names) == ['boot.dol', 'icon.png', 'meta.xml', 'program.dol'], names
PY
# libogc must take MEM2's heap bounds from the linker script (wii/host/arena_wii.c), not its own weak, empty definitions.
for elf in ps2wii ps2wii_loader; do
    found=$(find "$scratch/wii" -name "$elf" -o -name "$elf.elf" | head -1)
    [ "$("$DEVKITPRO/devkitPPC/bin/powerpc-eabi-nm" "$found" | grep -cE ' [DGd] __myArena2(Lo|Hi)$')" -eq 2 ] ||
        { echo "$elf: MEM2's heap bounds are not the linker script's"; exit 1; }
done
# libfat's cache of the SD card must have its wrapper around it (wii/wl/platform/wii/sd_cache_split.c).
map=$(find "$scratch/wii" -name 'ps2wii*.map' ! -name '*loader*' | head -1)
grep -q '__wrap_dvmDiscCacheCreate' "$map" && grep -q 'libfat.a(dvm_cache' "$map" || { echo "The SD card's cache has no wrapper"; exit 1; }
# The receiver of wii/receiver, its own test, and whether it would take this loader (a Wiiload upload it refuses never starts).
cmake --build "$scratch/wii" --target receiver_app >>"$log" 2>&1 || { grep -E 'error|undefined|FAILED' "$log" | tail -n 20; exit 1; }
# Its test unpacks an upload and so needs this machine's zlib; the question about the loader needs only the header.
receiver=(-std=gnu11 -O1 -w -ffunction-sections -Wl,--gc-sections -I wii/receiver wii/receiver/loader/{peer,wiiload}.c wii/receiver/launcher/launcher_core.c)
mkdir "$scratch/zlib" && cp "$DEVKITPRO"/portlibs/ppc/include/{zlib,zconf}.h "$scratch/zlib"
${CC_FOR_BUILD:-cc} "${receiver[@]}" -I "$scratch/zlib" tests/wii/receiver_takes.c -o "$scratch/receiver_takes"
"$scratch/receiver_takes" "$scratch/wii/ps2wii_loader.dol"
if echo '#include <zlib.h>' | ${CC_FOR_BUILD:-cc} -E - >/dev/null 2>&1; then
    ${CC_FOR_BUILD:-cc} "${receiver[@]}" wii/receiver/tests/wii_receiver_test.c -lz -o "$scratch/receiver_test"
    (cd "$scratch" && ./receiver_test)
else
    echo "No zlib on this machine: the receiver's own test was left out"
fi
# The paired singles of wii/gs/vu_bend.hpp: compiled here, and run where there is a Dolphin (tests/wii/vu_bend.cpp). KEEP_BEND: where to put it.
"$DEVKITPRO/devkitPPC/bin/powerpc-eabi-g++" -mrvl -mcpu=750 -meabi -mhard-float -D__wii__ -DGEKKO -DPS2_VU_MEM_NATIVE=1 -DPS2_VU_DOUBLE=1 -std=gnu++20 \
    -O2 -ffp-contract=fast -ffunction-sections -Wl,--gc-sections -I wii -I "$native/runtime/src" -I "$native/runtime/include" \
    -isystem "$DEVKITPRO/libogc/include" tests/wii/vu_bend.cpp -L"$DEVKITPRO/libogc/lib/wii" -logc -lm -o "$scratch/bend.elf" >>"$log" 2>&1 &&
    elf2dol=$(command -v elf2dol || echo "$DEVKITPRO/tools/bin/elf2dol") && "$elf2dol" "$scratch/bend.elf" "$scratch/bend.dol" ||
    { grep -E 'error|undefined' "$log" | tail -n 20; exit 1; }
[ -z "${KEEP_BEND:-}" ] || cp "$scratch/bend.dol" "$KEEP_BEND"
echo "Linked the Wii runner and its loader: $(stat -c %s "$scratch/wii/ps2wii.dol") and $(stat -c %s "$scratch/wii/ps2wii_loader.dol") bytes"
