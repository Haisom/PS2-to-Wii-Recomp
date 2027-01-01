#!/usr/bin/env bash
# The SD card's cache as the Wii programs have it: libfat's own object out of devkitPro's library, run under QEMU over a disc in
# memory, loses writes as it is and none with wii/wl/platform/wii/sd_cache_split.c around it. No card and no Wii is involved.
set -euo pipefail
cd "$(dirname "$0")/.."
: "${DEVKITPRO:?devkitPro is needed (docker/Dockerfile has it)}"
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
(cd "$scratch" && "$DEVKITPRO/devkitPPC/bin/powerpc-eabi-ar" x "$DEVKITPRO/libogc/lib/wii/libfat.a" dvm_cache.o)
# (the library's header without the console's own around it: the disc's types and the calls)
mkdir "$scratch/include"
{
    echo '#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint32_t sec_t;'
    sed -n '/^typedef struct DvmDisc /p; /^typedef struct DvmDiscIface /p; /^struct DvmDisc {/,/^};/p; /^struct DvmDiscIface {/,/^};/p
        /^DvmDisc\* dvmDiscCacheCreate/p; /^void dvmDisc.*User/p; /^static inline .* dvmDisc/,/^}/p' "$DEVKITPRO/libogc/include/dvm.h"
} >"$scratch/include/dvm.h"
build() {
    powerpc-linux-gnu-gcc -std=gnu11 -O2 -Wall -I "$scratch/include" -I tests "${@:2}" tests/sd_cache.c "$scratch/dvm_cache.o" -static -o "$scratch/$1"
}
build alone
build split -DSPLIT wii/wl/platform/wii/sd_cache_split.c -Wl,--wrap=dvmDiscCacheCreate
for which in alone split; do
    qemu-ppc "$scratch/$which" >"$scratch/$which.log" || { cat "$scratch/$which.log"; echo "the cache $which: not as expected"; exit 1; }
done
echo "libfat's cache alone fails $(grep -c '^FAIL' "$scratch/alone.log") of $(grep -cE '^(ok|FAIL)' "$scratch/alone.log") runs, with the wrapper $(grep -c '^FAIL' "$scratch/split.log" || true)"
