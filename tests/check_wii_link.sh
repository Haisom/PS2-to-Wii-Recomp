#!/usr/bin/env bash
# Link the Wii runner around the synthetic boot ELF with devkitPPC and libogc 3.2.1 or later. No game data is involved.
# This compiles the whole runtime for the Wii and packages a DOL. It does not run it.
set -euo pipefail
cd "$(dirname "$0")/.."
native=third_party/ps2-native-recomp
: "${DEVKITPRO:=/opt/devkitpro}"
: "${DEVKITPPC:=$DEVKITPRO/devkitPPC}"
export DEVKITPRO DEVKITPPC PATH="$DEVKITPPC/bin:$PATH"
jobs=${JOBS:-$(nproc)}
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT

${CXX_FOR_BUILD:-c++} -std=c++20 -O1 -w -I "$native/runtime/include" -I "$native/runtime/src" -I "$native/recomp" \
    "$native"/recomp/{main,analysis,codegen,eerecomp_gen,elf,r5900,snr2}.cpp "$native/runtime/src/os.cpp" \
    -o "$scratch/eerecomp"
python3 tests/ee_disc.py "$scratch/ee.iso"
python3 ps2wii.py scaffold "$scratch/ee.iso" -o "$scratch/title" >"$scratch/scaffold.log"
"$scratch/eerecomp" "$scratch/title/assets/game.elf" --ee-unit-kib 4 --out "$scratch/generated"
python3 ps2wii.py compile-ppc "$scratch/generated" --compiler "$DEVKITPPC/bin/powerpc-eabi-g++" --jobs "$jobs" \
    --optimization Os --runtime-include "$native/runtime/include" --output "$scratch/objects" >"$scratch/compile.log" ||
    { cat "$scratch/compile.log"; exit 1; }

make -s -j"$jobs" -f wii-runner/Makefile CXX=powerpc-eabi-g++ PS2WII_BUILD_ROOT="$scratch/build" \
    PS2WII_GAME_OBJECTS="$scratch/objects" "$@" >"$scratch/make.log" 2>&1 ||
    { grep -E 'error|undefined|Error' "$scratch/make.log" | head -40; exit 1; }
dol=$scratch/build/ps2wii-strict-aot-probe.dol
[ "$(stat -c %s "$dol")" -gt 256 ] || { echo "The DOL has no payload"; exit 1; }
# libfat's cache of the SD card must have its wrapper around it (wii/wl/platform/wii/sd_cache_split.c).
map=$scratch/build/ps2wii-strict-aot-probe.map
grep -q '__wrap_dvmDiscCacheCreate' "$map" && grep -q 'libfat.a(dvm_cache' "$map" || { echo "The SD card's cache has no wrapper"; exit 1; }
echo "Linked the synthetic Wii program: $(stat -c %s "$dol") bytes"
