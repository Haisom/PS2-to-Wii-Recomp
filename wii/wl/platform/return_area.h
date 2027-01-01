// SPDX-License-Identifier: MIT
// The loader's way back (wii/loader, network runs): MEM2 just below the crash report's mailbox holds a copy of the
// loader's own DOL, and the loader puts a reload stub of its own at 0x80001800 (where the Homebrew Channel's is, which it
// keeps a copy of here). A program's exit or a crash's reload (libogc's exit and __reload jump to that stub) then starts
// the loader again, which waits for the next program on its port, instead of the Homebrew Channel, whose network start
// can fail with no second try and leave the console out of reach until someone is at it. A program whose MEM2 arena
// would reach into the area keeps out of it (mem_wii.c, while the area holds a loader). The reset button in the loader's
// wait goes back to the Homebrew Channel (its stub put back).
#pragma once
#include <stdint.h>

#define WL_RETURN_AT 0x93370000u     // (the area: up to the crash mailbox at 0x933d0000)
#define WL_RETURN_BYTES 0x00060000u
#define WL_RETURN_MAGIC 0x54355254u  // 'T5RT'
#define WL_RETURN_STUB 0x80001800u   // (the reload stub's place: libogc's exit and __reload jump there)
#define WL_RETURN_STUB_BYTES 0x1800u // (to the exception table at 0x80003000)
#define WL_RETURN_LINE_AT (WL_RETURN_AT + 0x1900u)  // (the loader's command line, for its argument block)
#define WL_RETURN_LINE_BYTES 0x200u
#define WL_RETURN_DOL_AT (WL_RETURN_AT + 0x2000u)
#define WL_RETURN_DOL_ROOM (WL_RETURN_BYTES - 0x2000u)

typedef struct {
    uint32_t magic;     // WL_RETURN_MAGIC while the area holds a loader
    uint32_t dol_size;  // its DOL's bytes at WL_RETURN_DOL_AT
    uint32_t dol_crc;   // their CRC-32
    uint32_t hbc_saved; // 1: hbc_stub holds the Homebrew Channel's stub as it was
    uint32_t pad[4];
    uint8_t hbc_stub[WL_RETURN_STUB_BYTES];  // (at +0x20)
} WlReturnArea;

static inline volatile WlReturnArea *wl_return_area(void) { return (volatile WlReturnArea *)(uintptr_t)WL_RETURN_AT; }
// xi-on-anything's receiver (wii/receiver) keeps itself in the same place under a magic of its own ('XIRT'): a program it started,
// or a loader it started, leaves the area and its stub alone, and every way out comes back to it.
#define WL_RETURN_MAGIC_RECEIVER 0x58495254u
static inline int wl_return_area_held(void) {
    const volatile WlReturnArea *a = wl_return_area();
    return (a->magic == WL_RETURN_MAGIC || a->magic == WL_RETURN_MAGIC_RECEIVER) && a->dol_size >= 0x100u && a->dol_size <= WL_RETURN_DOL_ROOM;
}
// Whether the stub at 0x80001800 is the receiver's too, so that an exit does go to it
static inline int wl_return_area_receivers(void) {
    const volatile uint32_t *const stub = (const volatile uint32_t *)(uintptr_t)WL_RETURN_STUB;
    return wl_return_area_held() && wl_return_area()->magic == WL_RETURN_MAGIC_RECEIVER && stub[1] == 0x53545542u && stub[2] == 0x48415858u &&
           stub[3] == WL_RETURN_MAGIC_RECEIVER;
}
static inline int wl_return_area_valid(void) {
    const volatile WlReturnArea *a = wl_return_area();
    return a->magic == WL_RETURN_MAGIC && a->dol_size >= 0x100u && a->dol_size <= WL_RETURN_DOL_ROOM;
}
