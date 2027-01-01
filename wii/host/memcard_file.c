// SPDX-License-Identifier: MIT
// A PS2 memory card in its file behind a cache of erase blocks (memcard_file.h).
#include "host/memcard_file.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/platform.h"

#define TAG "ps2mc"
#define BLOCKS (WL_PS2_MEMCARD_BYTES / WL_PS2_MEMCARD_BLOCK)
#define NO_BLOCK 0xFFFFFFFFu

typedef struct {
    uint32_t block; // NO_BLOCK when empty
    uint32_t used;  // the tick of its last use
    bool dirty;
    uint8_t *data;
} Line;

struct WlPs2Memcard {
    char path[WL_FS_PATH_MAX];
    WlPlatformFile *file; // NULL until the file exists and is opened
    uint64_t file_size;   // the bytes the file holds (0 when missing)
    bool full;            // the file holds the whole image
    uint32_t line_count;
    uint32_t tick;
    Line *lines;
    WlPs2MemcardStats stats;
};

static WlResult open_file(WlPs2Memcard *c, bool create) {
    if (c->file != NULL) {
        return WL_OK;
    }
    if (!create && !wl_platform_fs_exists(c->path)) {
        return WL_OK; // a new card: read as erased
    }
    WlResult r = wl_platform_fs_open(c->path, WL_FILE_READ_WRITE, &c->file);
    if (r != WL_OK) {
        c->file = NULL;
        return r;
    }
    c->file_size = wl_platform_fs_size(c->file);
    c->full = c->file_size >= WL_PS2_MEMCARD_BYTES;
    return WL_OK;
}

// Grows the file to the whole image with 0xFF (an erased card), through `scratch` (one block).
static WlResult grow_file(WlPs2Memcard *c, uint8_t *scratch) {
    WlResult r = open_file(c, true);
    if (r != WL_OK || c->full) {
        return r;
    }
    memset(scratch, 0xFF, WL_PS2_MEMCARD_BLOCK);
    uint64_t at = c->file_size;
    while (at < WL_PS2_MEMCARD_BYTES) {
        uint64_t n = WL_PS2_MEMCARD_BYTES - at;
        if (n > WL_PS2_MEMCARD_BLOCK) {
            n = WL_PS2_MEMCARD_BLOCK;
        }
        r = wl_platform_fs_write_at(c->file, at, scratch, (uint32_t)n);
        if (r != WL_OK) {
            return r;
        }
        at += n;
    }
    c->file_size = WL_PS2_MEMCARD_BYTES;
    c->full = true;
    return WL_OK;
}

static WlResult write_back(WlPs2Memcard *c, Line *l) {
    if (!l->dirty) {
        return WL_OK;
    }
    WlResult r = WL_OK;
    if (!c->full) {
        uint8_t *scratch = malloc(WL_PS2_MEMCARD_BLOCK);
        r = scratch != NULL ? grow_file(c, scratch) : WL_ERR_NOMEM;
        free(scratch);
    }
    if (r == WL_OK) {
        r = wl_platform_fs_write_at(c->file, (uint64_t)l->block * WL_PS2_MEMCARD_BLOCK, l->data, WL_PS2_MEMCARD_BLOCK);
    }
    if (r != WL_OK) {
        c->stats.errors++;
        WL_LOG_E(TAG, "%s: block %u not written: %s", c->path, (unsigned)l->block, wl_result_name(r));
        return r;
    }
    l->dirty = false;
    c->stats.write_backs++;
    return WL_OK;
}

// The line holding `block`, loaded (and another evicted) when missing. `*err` takes the first error.
static Line *line_for(WlPs2Memcard *c, uint32_t block, WlResult *err) {
    Line *victim = NULL;
    c->tick++;
    for (uint32_t i = 0; i < c->line_count; ++i) {
        Line *l = &c->lines[i];
        if (l->block == block) {
            c->stats.hits++;
            l->used = c->tick;
            return l;
        }
        // an empty line first, else the least recently used
        if (l->block == NO_BLOCK) {
            if (victim == NULL || victim->block != NO_BLOCK) {
                victim = l;
            }
        } else if (victim == NULL || (victim->block != NO_BLOCK && l->used < victim->used)) {
            victim = l;
        }
    }
    c->stats.misses++;
    WlResult r = write_back(c, victim);
    if (r != WL_OK && *err == WL_OK) {
        *err = r;
    }
    victim->block = block;
    victim->used = c->tick;
    victim->dirty = false;
    uint64_t at = (uint64_t)block * WL_PS2_MEMCARD_BLOCK;
    uint32_t got = 0;
    r = open_file(c, false);
    if (r == WL_OK && c->file != NULL && at < c->file_size) {
        uint64_t n = c->file_size - at;
        if (n > WL_PS2_MEMCARD_BLOCK) {
            n = WL_PS2_MEMCARD_BLOCK;
        }
        r = wl_platform_fs_read_some_at(c->file, at, victim->data, (uint32_t)n, &got);
        if (r == WL_OK) {
            c->stats.loads++;
        }
    }
    if (r != WL_OK) {
        got = 0;
        c->stats.errors++;
        WL_LOG_E(TAG, "%s: block %u not read: %s", c->path, (unsigned)block, wl_result_name(r));
        if (*err == WL_OK) {
            *err = r;
        }
    }
    memset(victim->data + got, 0xFF, WL_PS2_MEMCARD_BLOCK - got);
    return victim;
}

WlResult wl_ps2_memcard_open(WlPs2Memcard **out, const char *path, uint32_t cache_bytes) {
    if (out == NULL || path == NULL || path[0] == '\0' || strlen(path) >= WL_FS_PATH_MAX) {
        return WL_ERR_ARG;
    }
    *out = NULL;
    uint32_t lines = (cache_bytes != 0 ? cache_bytes : WL_PS2_MEMCARD_CACHE_DEFAULT) / WL_PS2_MEMCARD_BLOCK;
    if (lines < 2) {
        lines = 2;
    }
    if (lines > BLOCKS) {
        lines = BLOCKS;
    }
    WlPs2Memcard *c = calloc(1, sizeof *c);
    Line *l = calloc(lines, sizeof *l);
    uint8_t *data = malloc((size_t)lines * WL_PS2_MEMCARD_BLOCK);
    if (c == NULL || l == NULL || data == NULL) {
        free(c);
        free(l);
        free(data);
        return WL_ERR_NOMEM;
    }
    memcpy(c->path, path, strlen(path) + 1);
    c->lines = l;
    c->line_count = lines;
    for (uint32_t i = 0; i < lines; ++i) {
        l[i].block = NO_BLOCK;
        l[i].data = data + (size_t)i * WL_PS2_MEMCARD_BLOCK;
    }
    WlResult r = open_file(c, false);
    if (r != WL_OK) {
        WL_LOG_E(TAG, "cannot open %s: %s", path, wl_result_name(r));
        free(data);
        free(l);
        free(c);
        return r;
    }
    *out = c;
    return WL_OK;
}

static bool in_image(uint32_t offset, uint32_t size) {
    return offset <= WL_PS2_MEMCARD_BYTES && size <= WL_PS2_MEMCARD_BYTES - offset;
}

WlResult wl_ps2_memcard_read(WlPs2Memcard *c, uint32_t offset, void *dst, uint32_t size) {
    if (c == NULL || (dst == NULL && size > 0)) {
        return WL_ERR_ARG;
    }
    if (!in_image(offset, size)) {
        return WL_ERR_RANGE;
    }
    WlResult err = WL_OK;
    uint8_t *d = dst;
    while (size > 0) {
        uint32_t within = offset % WL_PS2_MEMCARD_BLOCK;
        uint32_t n = WL_PS2_MEMCARD_BLOCK - within;
        if (n > size) {
            n = size;
        }
        Line *l = line_for(c, offset / WL_PS2_MEMCARD_BLOCK, &err);
        memcpy(d, l->data + within, n);
        d += n;
        offset += n;
        size -= n;
    }
    return err;
}

WlResult wl_ps2_memcard_write(WlPs2Memcard *c, uint32_t offset, const void *src, uint32_t size) {
    if (c == NULL || (src == NULL && size > 0)) {
        return WL_ERR_ARG;
    }
    if (!in_image(offset, size)) {
        return WL_ERR_RANGE;
    }
    WlResult err = WL_OK;
    const uint8_t *s = src;
    while (size > 0) {
        uint32_t within = offset % WL_PS2_MEMCARD_BLOCK;
        uint32_t n = WL_PS2_MEMCARD_BLOCK - within;
        if (n > size) {
            n = size;
        }
        Line *l = line_for(c, offset / WL_PS2_MEMCARD_BLOCK, &err);
        memcpy(l->data + within, s, n);
        l->dirty = true;
        s += n;
        offset += n;
        size -= n;
    }
    return err;
}

WlResult wl_ps2_memcard_flush(WlPs2Memcard *c) {
    if (c == NULL) {
        return WL_ERR_ARG;
    }
    WlResult err = WL_OK;
    bool wrote = false;
    for (uint32_t i = 0; i < c->line_count; ++i) {
        Line *l = &c->lines[i];
        if (l->dirty) {
            wrote = true;
            WlResult r = write_back(c, l);
            if (r != WL_OK && err == WL_OK) {
                err = r;
            }
        }
    }
    if (wrote && c->file != NULL) {
        WlResult r = wl_platform_fs_flush(c->file);
        if (r != WL_OK) {
            c->stats.errors++;
            WL_LOG_E(TAG, "%s: flush: %s", c->path, wl_result_name(r));
            if (err == WL_OK) {
                err = r;
            }
        }
    }
    if (wrote) {
        c->stats.flushes++;
    }
    return err;
}

void wl_ps2_memcard_stats(const WlPs2Memcard *c, WlPs2MemcardStats *out) {
    if (out != NULL) {
        if (c != NULL) {
            *out = c->stats;
        } else {
            memset(out, 0, sizeof *out);
        }
    }
}

void wl_ps2_memcard_close(WlPs2Memcard *c) {
    if (c == NULL) {
        return;
    }
    wl_ps2_memcard_flush(c);
    if (c->file != NULL) {
        wl_platform_fs_close(c->file);
    }
    free(c->lines[0].data);
    free(c->lines);
    free(c);
}
