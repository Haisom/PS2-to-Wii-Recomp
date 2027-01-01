// SPDX-License-Identifier: MIT
// A PS2 disc image over wl/platform's files: one ISO, pieces, or a subset pack (wl_ps2_disc.h).
#include "host/disc/wl_ps2_disc.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/endian.h"
#include "wl/platform/platform.h"

#define TAG "ps2disc"
// The most one call to wl_platform_fs_read_at asks for (its size is 32 bits).
#define READ_CHUNK (1u << 30)

typedef struct {
    uint64_t base; // where the piece starts in the stored bytes
    uint64_t size;
    WlPlatformFile *file; // NULL when closed
    uint32_t used;        // the tick of its last read, for closing the least recently used
} Piece;

typedef struct {
    uint32_t first;
    uint32_t count;
    uint64_t data; // offset of its first byte in the stored bytes
} Range;

struct WlPs2Disc {
    WlPs2DiscKind kind;
    char path[WL_FS_PATH_MAX]; // the file, or the pieces' prefix
    bool single;               // one file: `path` itself
    uint32_t piece_count;
    Piece *pieces;
    uint64_t piece_size; // every piece's but the last
    uint64_t stored;     // the stored bytes, all pieces together
    uint32_t open_count;
    uint32_t tick;
    // what the stored bytes hold
    uint64_t disc_size;
    uint32_t range_count;
    Range *ranges;
    uint64_t pack_sectors;
    uint32_t missing;
};

static WlResult piece_path(const WlPs2Disc *d, uint32_t i, char *out, size_t cap) {
    int n = d->single ? snprintf(out, cap, "%s", d->path) : snprintf(out, cap, "%s.%03u", d->path, (unsigned)i);
    return n > 0 && (size_t)n < cap ? WL_OK : WL_ERR_ARG;
}

static void piece_close(WlPs2Disc *d, Piece *p) {
    if (p->file != NULL) {
        wl_platform_fs_close(p->file);
        p->file = NULL;
        d->open_count--;
    }
}

static WlResult piece_open(WlPs2Disc *d, uint32_t i) {
    Piece *p = &d->pieces[i];
    if (p->file != NULL) {
        return WL_OK;
    }
    if (d->open_count >= WL_PS2_DISC_OPEN_PIECES) {
        Piece *oldest = NULL;
        for (uint32_t k = 0; k < d->piece_count; ++k) {
            Piece *q = &d->pieces[k];
            if (q->file != NULL && (oldest == NULL || d->tick - q->used > d->tick - oldest->used)) {
                oldest = q;
            }
        }
        if (oldest != NULL) {
            piece_close(d, oldest);
        }
    }
    char path[WL_FS_PATH_MAX];
    WlResult r = piece_path(d, i, path, sizeof path);
    if (r != WL_OK) {
        return r;
    }
    r = wl_platform_fs_open(path, WL_FILE_READ, &p->file);
    if (r != WL_OK) {
        p->file = NULL;
        WL_LOG_E(TAG, "cannot open %s: %s", path, wl_result_name(r));
        return r;
    }
    if (wl_platform_fs_size(p->file) != p->size) {
        WL_LOG_E(TAG, "%s changed size since the disc was opened", path);
        wl_platform_fs_close(p->file);
        p->file = NULL;
        return WL_ERR_IO;
    }
    d->open_count++;
    return WL_OK;
}

// Reads stored bytes [offset, offset + size), across pieces.
static WlResult stored_read(WlPs2Disc *d, uint64_t offset, uint8_t *dst, size_t size) {
    if (offset > d->stored || size > d->stored - offset) {
        return WL_ERR_RANGE;
    }
    while (size > 0) {
        uint32_t i = d->single ? 0u : (uint32_t)(offset / d->piece_size);
        if (i >= d->piece_count) {
            i = d->piece_count - 1u;
        }
        Piece *p = &d->pieces[i];
        uint64_t within = offset - p->base;
        uint64_t n = p->size - within;
        if (n > size) {
            n = size;
        }
        if (n > READ_CHUNK) {
            n = READ_CHUNK;
        }
        WlResult r = piece_open(d, i);
        if (r != WL_OK) {
            return r;
        }
        p->used = ++d->tick;
        r = wl_platform_fs_read_at(p->file, within, dst, (uint32_t)n);
        if (r != WL_OK) {
            WL_LOG_E(TAG, "read of %u bytes at %llu of piece %u: %s", (unsigned)n, (unsigned long long)within,
                     (unsigned)i, wl_result_name(r));
            return r == WL_ERR_RANGE ? WL_ERR_IO : r;
        }
        offset += n;
        dst += n;
        size -= (size_t)n;
    }
    return WL_OK;
}

// The pieces `<prefix>.000`, `.001`, ...: counted and checked (equal sizes, the last no larger, none empty).
static WlResult find_pieces(WlPs2Disc *d) {
    WlPlatformStat st;
    uint32_t count = 0;
    uint64_t sizes_first = 0;
    uint64_t total = 0;
    uint64_t last = 0;
    char path[WL_FS_PATH_MAX];
    for (; count < WL_PS2_DISC_MAX_PIECES; ++count) {
        if (piece_path(d, count, path, sizeof path) != WL_OK) {
            return WL_ERR_ARG;
        }
        WlResult r = wl_platform_fs_stat(path, &st);
        if (r == WL_ERR_NOT_FOUND) {
            break;
        }
        if (r != WL_OK) {
            return r;
        }
        if (st.is_dir || st.size == 0) {
            WL_LOG_E(TAG, "%s is not a piece of a disc", path);
            return WL_ERR_FORMAT;
        }
        if (count == 0) {
            sizes_first = st.size;
        } else if (last != sizes_first || st.size > sizes_first) {
            WL_LOG_E(TAG, "%s: pieces of unequal size (%llu bytes after one of %llu; the first %llu)", path,
                     (unsigned long long)st.size, (unsigned long long)last, (unsigned long long)sizes_first);
            return WL_ERR_FORMAT;
        }
        last = st.size;
        total += st.size;
    }
    if (count == 0) {
        return WL_ERR_NOT_FOUND;
    }
    if (count == WL_PS2_DISC_MAX_PIECES) {
        if (piece_path(d, count, path, sizeof path) == WL_OK && wl_platform_fs_exists(path)) {
            return WL_ERR_LIMIT;
        }
    }
    d->pieces = calloc(count, sizeof *d->pieces);
    if (d->pieces == NULL) {
        return WL_ERR_NOMEM;
    }
    d->piece_count = count;
    d->piece_size = sizes_first;
    d->stored = total;
    for (uint32_t i = 0; i < count; ++i) {
        d->pieces[i].base = (uint64_t)i * sizes_first;
        d->pieces[i].size = i + 1u < count ? sizes_first : last;
    }
    return WL_OK;
}

static WlResult read_pack(WlPs2Disc *d, const uint8_t *h) {
    uint32_t version = wl_rd_le32(h + 8);
    uint32_t sector = wl_rd_le32(h + 12);
    uint64_t disc_size = wl_rd_le64(h + 16);
    uint32_t count = wl_rd_le32(h + 24);
    uint64_t index = wl_rd_le64(h + 32);
    uint64_t data = wl_rd_le64(h + 40);
    if (version != WL_PS2_DISC_PACK_VERSION) {
        WL_LOG_E(TAG, "%s: pack version %u, not %u", d->path, (unsigned)version, WL_PS2_DISC_PACK_VERSION);
        return WL_ERR_VERSION;
    }
    if (sector != WL_PS2_DISC_SECTOR || disc_size == 0 || disc_size % WL_PS2_DISC_SECTOR != 0 ||
        disc_size / WL_PS2_DISC_SECTOR > UINT32_MAX || index < WL_PS2_DISC_PACK_HEADER || index > d->stored ||
        count > (d->stored - index) / WL_PS2_DISC_PACK_ENTRY || data > d->stored) {
        WL_LOG_E(TAG, "%s: bad pack header", d->path);
        return WL_ERR_FORMAT;
    }
    uint8_t *raw = NULL;
    if (count > 0) {
        raw = malloc((size_t)count * WL_PS2_DISC_PACK_ENTRY);
        d->ranges = calloc(count, sizeof *d->ranges);
        if (raw == NULL || d->ranges == NULL) {
            free(raw);
            return WL_ERR_NOMEM;
        }
        WlResult r = stored_read(d, index, raw, (size_t)count * WL_PS2_DISC_PACK_ENTRY);
        if (r != WL_OK) {
            free(raw);
            return r;
        }
    }
    uint64_t disc_sectors = disc_size / WL_PS2_DISC_SECTOR;
    uint64_t next = 0; // the first sector the next range may start at
    uint64_t sectors = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *e = raw + (size_t)i * WL_PS2_DISC_PACK_ENTRY;
        Range rg = {wl_rd_le32(e), wl_rd_le32(e + 4), wl_rd_le64(e + 8)};
        uint64_t bytes = (uint64_t)rg.count * WL_PS2_DISC_SECTOR;
        if (rg.count == 0 || rg.first < next || (uint64_t)rg.first + rg.count > disc_sectors || rg.data < data ||
            rg.data > d->stored || bytes > d->stored - rg.data) {
            WL_LOG_E(TAG, "%s: bad pack range %u (sector %u, %u sectors)", d->path, (unsigned)i, (unsigned)rg.first,
                     (unsigned)rg.count);
            free(raw);
            return WL_ERR_FORMAT;
        }
        next = (uint64_t)rg.first + rg.count;
        sectors += rg.count;
        d->ranges[i] = rg;
    }
    free(raw);
    d->kind = WL_PS2_DISC_PACK;
    d->range_count = count;
    d->disc_size = disc_size;
    d->pack_sectors = sectors;
    return WL_OK;
}

WlResult wl_ps2_disc_open(WlPs2Disc **out, const char *path_or_prefix) {
    if (out == NULL || path_or_prefix == NULL || path_or_prefix[0] == '\0') {
        return WL_ERR_ARG;
    }
    *out = NULL;
    // ".NNN" is added to a prefix
    if (strlen(path_or_prefix) + 5u > WL_FS_PATH_MAX) {
        return WL_ERR_ARG;
    }
    WlPs2Disc *d = calloc(1, sizeof *d);
    if (d == NULL) {
        return WL_ERR_NOMEM;
    }
    snprintf(d->path, sizeof d->path, "%s", path_or_prefix);
    d->missing = UINT32_MAX;
    WlPlatformStat st;
    WlResult r = wl_platform_fs_stat(path_or_prefix, &st);
    if (r == WL_OK && !st.is_dir) {
        if (st.size == 0) {
            r = WL_ERR_FORMAT;
        } else {
            d->single = true;
            d->pieces = calloc(1, sizeof *d->pieces);
            r = d->pieces == NULL ? WL_ERR_NOMEM : WL_OK;
            if (r == WL_OK) {
                d->piece_count = 1;
                d->piece_size = st.size;
                d->stored = st.size;
                d->pieces[0].size = st.size;
            }
        }
    } else if (r == WL_OK || r == WL_ERR_NOT_FOUND) {
        r = find_pieces(d);
    }
    if (r == WL_OK) {
        d->kind = d->single ? WL_PS2_DISC_ISO : WL_PS2_DISC_PIECES;
        d->disc_size = d->stored;
        if (d->stored >= WL_PS2_DISC_PACK_HEADER) {
            uint8_t h[WL_PS2_DISC_PACK_HEADER];
            r = stored_read(d, 0, h, sizeof h);
            if (r == WL_OK && memcmp(h, WL_PS2_DISC_PACK_MAGIC, 8) == 0) {
                r = read_pack(d, h);
            }
        }
    }
    if (r != WL_OK) {
        wl_ps2_disc_close(d);
        return r;
    }
    if (d->kind == WL_PS2_DISC_PACK) {
        WL_LOG_I(TAG, "%s: pack of %u ranges, %llu of %llu sectors", d->path, (unsigned)d->range_count,
                 (unsigned long long)d->pack_sectors, (unsigned long long)(d->disc_size / WL_PS2_DISC_SECTOR));
    } else {
        WL_LOG_I(TAG, "%s: %llu bytes in %u piece(s)", d->path, (unsigned long long)d->disc_size,
                 (unsigned)d->piece_count);
    }
    *out = d;
    return WL_OK;
}

// The range holding `sector`, or NULL.
static const Range *find_range(const WlPs2Disc *d, uint32_t sector) {
    uint32_t lo = 0;
    uint32_t hi = d->range_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (d->ranges[mid].first <= sector) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (lo == 0) {
        return NULL;
    }
    const Range *rg = &d->ranges[lo - 1u];
    return sector - rg->first < rg->count ? rg : NULL;
}

WlResult wl_ps2_disc_read(WlPs2Disc *d, uint64_t offset, void *dst, size_t size) {
    if (d == NULL || (dst == NULL && size > 0)) {
        return WL_ERR_ARG;
    }
    if (offset > d->disc_size || size > d->disc_size - offset) {
        return WL_ERR_RANGE;
    }
    if (d->kind != WL_PS2_DISC_PACK) {
        return stored_read(d, offset, dst, size);
    }
    uint8_t *p = dst;
    const uint64_t asked = offset;
    const size_t asked_size = size;
    while (size > 0) {
        uint32_t sector = (uint32_t)(offset / WL_PS2_DISC_SECTOR);
        const Range *rg = find_range(d, sector);
        if (rg == NULL) {
            d->missing = sector;
            WL_LOG_E(TAG, "%s: sector %u is not in the pack (a read of %llu bytes at byte %llu)", d->path,
                     (unsigned)sector, (unsigned long long)asked_size, (unsigned long long)asked);
            return WL_ERR_NOT_FOUND;
        }
        uint64_t start = (uint64_t)rg->first * WL_PS2_DISC_SECTOR;
        uint64_t end = start + (uint64_t)rg->count * WL_PS2_DISC_SECTOR;
        uint64_t n = end - offset;
        if (n > size) {
            n = size;
        }
        WlResult r = stored_read(d, rg->data + (offset - start), p, (size_t)n);
        if (r != WL_OK) {
            return r;
        }
        offset += n;
        p += n;
        size -= (size_t)n;
    }
    return WL_OK;
}

uint64_t wl_ps2_disc_size(const WlPs2Disc *d) {
    return d != NULL ? d->disc_size : 0;
}

void wl_ps2_disc_close(WlPs2Disc *d) {
    if (d == NULL) {
        return;
    }
    for (uint32_t i = 0; i < d->piece_count; ++i) {
        piece_close(d, &d->pieces[i]);
    }
    free(d->pieces);
    free(d->ranges);
    free(d);
}

WlPs2DiscKind wl_ps2_disc_kind(const WlPs2Disc *d) {
    return d != NULL ? d->kind : WL_PS2_DISC_ISO;
}

uint32_t wl_ps2_disc_pieces(const WlPs2Disc *d) {
    return d != NULL ? d->piece_count : 0;
}

void wl_ps2_disc_pack_info(const WlPs2Disc *d, uint32_t *ranges, uint64_t *sectors) {
    if (ranges != NULL) {
        *ranges = d != NULL ? d->range_count : 0;
    }
    if (sectors != NULL) {
        *sectors = d != NULL ? d->pack_sectors : 0;
    }
}

uint32_t wl_ps2_disc_missing(const WlPs2Disc *d) {
    return d != NULL ? d->missing : UINT32_MAX;
}
