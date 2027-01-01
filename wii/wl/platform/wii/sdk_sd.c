// SPDX-License-Identifier: MIT
// The SD card's disc interface under one lock (sdk_wii.h). libogc's __io_wiisd (libogc/wiisd.c) sends each
// transfer as a select (CMD7), the command, and a deselect, each its own IOS call, and keeps no lock: libdvm's
// cache locks its own calls, but our reads straight from the card (fs_wii.c) go round that cache, so a read on
// one thread could deselect the card in the middle of libfat's on another, and that command fails (a failed
// direct read falls back to libfat; a failed libfat write is a disk error in the title). The SDK's storage
// libraries (NAND, DVD) queue every request and run one at a time (RVL SDK man nand/, dvd/). Every call here
// takes the lock, so the two paths take turns.
#include <ogc/disc_io.h>
#include <sdcard/wiisd_io.h>
#include <tuxedo/sync.h>

#include "wl/platform/wii/sdk_wii.h"

static KMutex g_lock; // (zero: free; tuxedo's KMutex needs no init)

static bool locked(void) {
    return wl_sdk_ogc_on(WL_SDK_OGC_SD);
}

static bool sd_startup(void) {
    bool l = locked();
    if (l) {
        KMutexLock(&g_lock);
    }
    bool r = __io_wiisd.startup();
    if (l) {
        KMutexUnlock(&g_lock);
    }
    return r;
}

static bool sd_inserted(void) {
    bool l = locked();
    if (l) {
        KMutexLock(&g_lock);
    }
    bool r = __io_wiisd.isInserted();
    if (l) {
        KMutexUnlock(&g_lock);
    }
    return r;
}

static bool sd_read(sec_t sector, sec_t count, void *dst) {
    bool l = locked();
    if (l) {
        KMutexLock(&g_lock);
    }
    bool r = __io_wiisd.readSectors(sector, count, dst);
    if (l) {
        KMutexUnlock(&g_lock);
    }
    return r;
}

static bool sd_write(sec_t sector, sec_t count, const void *src) {
    bool l = locked();
    if (l) {
        KMutexLock(&g_lock);
    }
    bool r = __io_wiisd.writeSectors(sector, count, src);
    if (l) {
        KMutexUnlock(&g_lock);
    }
    return r;
}

static bool sd_clear(void) {
    bool l = locked();
    if (l) {
        KMutexLock(&g_lock);
    }
    bool r = __io_wiisd.clearStatus();
    if (l) {
        KMutexUnlock(&g_lock);
    }
    return r;
}

static bool sd_shutdown(void) {
    bool l = locked();
    if (l) {
        KMutexLock(&g_lock);
    }
    bool r = __io_wiisd.shutdown();
    if (l) {
        KMutexUnlock(&g_lock);
    }
    return r;
}

static DISC_INTERFACE g_sd;

const struct DISC_INTERFACE_STRUCT *wl_sdk_sd_disc(void) {
    if (g_sd.readSectors == NULL) {
        g_sd.ioType = __io_wiisd.ioType;
        g_sd.features = __io_wiisd.features;
        g_sd.startup = sd_startup;
        g_sd.isInserted = sd_inserted;
        g_sd.readSectors = sd_read;
        g_sd.writeSectors = sd_write;
        g_sd.clearStatus = sd_clear;
        g_sd.shutdown = sd_shutdown;
    }
    return &g_sd;
}
