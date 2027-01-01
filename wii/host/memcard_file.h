// SPDX-License-Identifier: MIT
// A PS2 memory card kept in its file (sd:/ps2/<title>/memcard.ps2 on the Wii) behind a small cache,
// instead of the runtime's whole 8.25 MB image in the heap. The file is PCSX2's raw .ps2 layout, as
// the runtime writes it: 0x4000 pages of 528 bytes (512 data, 16 ECC), WL_PS2_MEMCARD_BYTES in all.
//
// The cache holds whole erase blocks (16 pages, 8448 bytes), least recently used out first. A write
// stays in the cache until its block is evicted or the card is flushed (the runtime flushes once the
// game has gone quiet after writing). A missing file is a new, unformatted card (every byte 0xFF): it
// is created at the first write-back, at its full size. A file shorter than the image reads 0xFF past
// its end and is grown with 0xFF before its first write-back; a longer one is used for its first
// WL_PS2_MEMCARD_BYTES. A card is used by one thread at a time.
#pragma once

#include <stdint.h>

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WL_PS2_MEMCARD_PAGE 528u
#define WL_PS2_MEMCARD_PAGES 0x4000u
#define WL_PS2_MEMCARD_BLOCK (WL_PS2_MEMCARD_PAGE * 16u)
#define WL_PS2_MEMCARD_BYTES (WL_PS2_MEMCARD_PAGE * WL_PS2_MEMCARD_PAGES)
// The cache's default size: 12 blocks (99 KB).
#define WL_PS2_MEMCARD_CACHE_DEFAULT (12u * WL_PS2_MEMCARD_BLOCK)

typedef struct WlPs2Memcard WlPs2Memcard;

typedef struct {
    uint32_t hits, misses;   // block lookups
    uint32_t loads;          // blocks read from the file
    uint32_t write_backs;    // blocks written to the file
    uint32_t flushes;        // wl_ps2_memcard_flush calls that wrote something
    uint32_t errors;         // file reads or writes that failed
} WlPs2MemcardStats;

// Opens the card at `path` with a cache of `cache_bytes` (rounded down to whole blocks, at least 2;
// 0: WL_PS2_MEMCARD_CACHE_DEFAULT). The file is not created until something is written back.
// WL_ERR_ARG for a bad argument, WL_ERR_NOMEM, or the file API's error for a file it cannot open.
WlResult wl_ps2_memcard_open(WlPs2Memcard **out, const char *path, uint32_t cache_bytes);
// Reads `size` bytes at `offset` (inside the image, else WL_ERR_RANGE). A block the file cannot
// supply reads as 0xFF and the error is returned (and counted).
WlResult wl_ps2_memcard_read(WlPs2Memcard *c, uint32_t offset, void *dst, uint32_t size);
// Writes `size` bytes at `offset` into the cache (inside the image, else WL_ERR_RANGE). An evicted
// dirty block is written back; when that fails its changes are lost and the error is returned.
// (A flush that fails keeps its blocks dirty for the next one.)
WlResult wl_ps2_memcard_write(WlPs2Memcard *c, uint32_t offset, const void *src, uint32_t size);
// Writes every dirty block back and flushes the file. WL_OK when nothing was dirty.
WlResult wl_ps2_memcard_flush(WlPs2Memcard *c);
void wl_ps2_memcard_stats(const WlPs2Memcard *c, WlPs2MemcardStats *out);
// Flushes, then frees. NULL is a no-op.
void wl_ps2_memcard_close(WlPs2Memcard *c);

#ifdef __cplusplus
}
#endif
