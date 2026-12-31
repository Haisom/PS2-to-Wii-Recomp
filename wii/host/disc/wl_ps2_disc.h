// SPDX-License-Identifier: MIT
// A PS2 disc image read through wl/platform's file API, so the same code runs on the host and on
// the Wii's SD card (FAT32: no file of 4 GB or more). Three layouts:
// - one ISO file (`path`): under 4 GB, as the platform's files are (wl_platform_fs_read_at);
// - pieces `<prefix>.000`, `.001`, ... (up to `.999`), all of one size but the last, which may be
//   shorter (ps2/tools/ps2_disc.py `split`); a read that crosses pieces is served from each;
// - a subset pack (ps2/tools/ps2_disc.py `pack`): only the sector ranges a read trace listed, with
//   an index. It answers for the whole disc's size; a read outside its ranges fails with
//   WL_ERR_NOT_FOUND and is logged with the first missing sector. A pack may itself be in pieces.
// The layout is found by what is there: `path_or_prefix` as a file, else `<path_or_prefix>.000`;
// then the pack's magic in the first bytes. Everything read from the files is checked (piece
// sizes, the pack's header and index) before it is used.
//
// The pack (little-endian), version 1:
//   0  "WLPS2PAK"   8  u32 version (1)   12 u32 sector size (2048)
//   16 u64 the disc's size in bytes       24 u32 ranges         28 u32 0
//   32 u64 the index's offset             40 u64 the data's offset   48..63 zero
//   index: per range u32 first sector, u32 sectors, u64 offset of its data in the pack;
//   ranges sorted by sector, not overlapping, not empty, inside the disc, their data inside the pack.
//
// A disc is used by one thread at a time (a caller with several wraps its calls in a lock). It holds
// at most WL_PS2_DISC_OPEN_PIECES of the platform's file handles at once.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "wl/base/base.h"

#define WL_PS2_DISC_SECTOR 2048u
#define WL_PS2_DISC_MAX_PIECES 1000u
#define WL_PS2_DISC_OPEN_PIECES 4u
#define WL_PS2_DISC_PACK_MAGIC "WLPS2PAK"
#define WL_PS2_DISC_PACK_VERSION 1u
#define WL_PS2_DISC_PACK_HEADER 64u
#define WL_PS2_DISC_PACK_ENTRY 16u

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WlPs2Disc WlPs2Disc;

typedef enum { WL_PS2_DISC_ISO = 0, WL_PS2_DISC_PIECES, WL_PS2_DISC_PACK } WlPs2DiscKind;

// Opens a disc. WL_ERR_NOT_FOUND: neither the file nor `<prefix>.000`; WL_ERR_FORMAT: pieces of
// unequal size, an empty piece, a bad pack header or index; WL_ERR_VERSION: a pack of another
// version; WL_ERR_NOMEM; the platform's file errors.
WlResult wl_ps2_disc_open(WlPs2Disc **out, const char *path_or_prefix);
// Exact read of `size` bytes at `offset` of the disc. WL_ERR_RANGE: past the disc's end;
// WL_ERR_NOT_FOUND: a pack without some of those sectors (logged); WL_ERR_IO: a device error, or a
// piece or pack shorter than it was when opened.
WlResult wl_ps2_disc_read(WlPs2Disc *d, uint64_t offset, void *dst, size_t size);
// The disc's size in bytes (a pack's: the whole disc's). 0 for NULL.
uint64_t wl_ps2_disc_size(const WlPs2Disc *d);
void wl_ps2_disc_close(WlPs2Disc *d);

// What was opened, and for a pack how many ranges and sectors it holds (both 0 otherwise).
WlPs2DiscKind wl_ps2_disc_kind(const WlPs2Disc *d);
uint32_t wl_ps2_disc_pieces(const WlPs2Disc *d);
void wl_ps2_disc_pack_info(const WlPs2Disc *d, uint32_t *ranges, uint64_t *sectors);
// The first sector of the last read a pack could not serve (UINT32_MAX when none failed).
uint32_t wl_ps2_disc_missing(const WlPs2Disc *d);

#ifdef __cplusplus
}
#endif
