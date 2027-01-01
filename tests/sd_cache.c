// SPDX-License-Identifier: MIT
// tests/check_sd_cache.sh: devkitPro's own cache of the SD card (libfat.a's dvm_cache.o) under sd_cache_cases.h, with
// wii/wl/platform/wii/sd_cache_split.c around it (SPLIT) or as it is. The first must pass every case, the second fail.
#include <dvm.h>
#include <stdio.h>

static unsigned g_failed;
#define DC_CHECK(name, ok, detail) (printf("%s %s: %s\n", (ok) ? "ok  " : "FAIL", (name), (detail)), g_failed += !(ok))
#include "sd_cache_cases.h"

// what the object asks of libdvm's disc and newlib's locks
void dvmDiscAddUser(DvmDisc *disc) { disc->num_users++; }
void dvmDiscRemoveUser(DvmDisc *disc) {
    if (--disc->num_users == 0u) {
        disc->vt->destroy(disc);
    }
}
void __libc_lock_acquire(void *lock) { (void)lock; }
void __libc_lock_release(void *lock) { (void)lock; }
void __libc_lock_close(void *lock) { (void)lock; }

int main(void) {
    unsigned wrong = 0;
    for (uint32_t off = 0; off <= 8u; off += 8u) { // whole pages straight to the disc, and every page through the cache
        g_dc_misalign = off;
        g_failed = 0;
        const uint32_t cases = dc_run();
#ifdef SPLIT
        wrong += cases != 0u || g_failed != 0u;
#else
        wrong += cases == 0u || g_failed == 0u;
#endif
    }
    return wrong != 0u;
}
