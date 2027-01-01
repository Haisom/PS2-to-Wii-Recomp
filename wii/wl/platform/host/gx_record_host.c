// SPDX-License-Identifier: MIT
// The host has no FIFO (its GX is a recorder of calls, gx_host.h): no recording (gx_record.h), and the switch gxstatefull
// (gx_statefull.h) is kept (the title's switch logs it), nothing sent.
#include "wl/platform/gx_record.h"
#include "wl/platform/gx_statefull.h"

void wl_gx_record_arm(void) {}

bool wl_gx_record_armed(void) {
    return false;
}

WlResult wl_gx_record_request(const char *path, const char *info) {
    (void)path;
    (void)info;
    return WL_ERR_UNSUPPORTED;
}

bool wl_gx_record_busy(void) {
    return false;
}

uint32_t wl_gx_record_written(void) {
    return 0;
}

void wl_gx_record_picture_shared(bool on) {
    (void)on;
}

void wl_gx_record_lender(WlGxRecordLendFn lend, void *user) {
    (void)lend;
    (void)user;
}

static bool g_statefull;

void wl_gx_statefull_set(bool on) {
    g_statefull = on;
}

bool wl_gx_statefull_on(void) {
    return g_statefull;
}

uint32_t wl_gx_statefull_frames(void) {
    return 0;
}
