// SPDX-License-Identifier: MIT
// The SD card's cache as the Wii programs link it (wii/wl/platform/wii/dvm_cache_fix.c) passes every case of dvm_cases.h;
// built with libdvm 2.1.0's logic (test_dvm_cache_bug) it fails every one, so the cases are ones that tell.
#include <dvm.h>
#include <stdio.h>

static unsigned g_failed;
#define DC_CHECK(name, ok, detail) (printf("%s %s: %s\n", (ok) ? "ok  " : "FAIL", (name), (detail)), g_failed += !(ok))
#include "dvm_cases.h"

int main(void) {
    unsigned bad = 0;
    for (uint32_t off = 0; off <= 8u; off += 8u) { // whole pages straight to the disc, and every page through the cache
        g_dc_misalign = off;
        g_failed = 0;
        const uint32_t mask = dc_run();
#ifdef DVM_CACHE_UPSTREAM_BUG
        bad += mask == 0u || g_failed == 0u;
#else
        bad += mask != 0u || g_failed != 0u;
#endif
    }
    printf("the SD cache: %s\n", bad != 0u ? "NOT as expected" : "as expected");
    return bad != 0u;
}
