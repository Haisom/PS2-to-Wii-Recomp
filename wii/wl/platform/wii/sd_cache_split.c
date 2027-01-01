// SPDX-License-Identifier: MIT
// Around libfat's disc cache (dvmDiscCacheCreate, libdvm): each transfer is handed on in pieces that the cache gets
// right. Link it with -Wl,--wrap=dvmDiscCacheCreate.
//
// libdvm 2.1.0, as devkitPro's libfat has it, does not look again for the page after one it missed part of: where that
// next page is in the cache, a read gets older data from the card, and a write goes to a second copy that the first
// undoes later. A transfer meets this only when it takes in a page it can miss and another after it. So one never does
// here: the part of a page at its start goes alone, then its whole pages, then the part at its end. Whole pages go
// straight between the card and an aligned buffer, without an entry; for any other buffer they go a page at a time.
//
// A cluster of 8 KB that lies across two of the cache's 32 KB pages is such a transfer, as a memory card's file written
// in place makes them. tests/check_sd_cache.sh runs devkitPro's own cache with this and without.
#include <stdint.h>
#include <stdlib.h>

#include <dvm.h>

DvmDisc *__real_dvmDiscCacheCreate(DvmDisc *inner, unsigned pages, unsigned page_sectors);
DvmDisc *__wrap_dvmDiscCacheCreate(DvmDisc *inner, unsigned pages, unsigned page_sectors);

typedef struct {
    DvmDisc base;
    DvmDisc *cache;
    sec_t page; // sectors, a power of two
} SplitDisc;

static sec_t piece(const SplitDisc *d, const void *buffer, sec_t sector, sec_t left) {
    const sec_t into = sector & (d->page - 1u);
    sec_t n = d->page - into; // (to the page's end)
    if (into == 0u && left > n && ((uintptr_t)buffer & 31u) == 0u) {
        n = left & ~(d->page - 1u); // (whole pages at once)
    }
    return n < left ? n : left;
}

static bool split_read(DvmDisc *self, void *buffer, sec_t sector, sec_t count) {
    const SplitDisc *d = (const SplitDisc *)self;
    uint8_t *to = buffer;
    while (count != 0u) {
        const sec_t n = piece(d, to, sector, count);
        if (!dvmDiscReadSectors(d->cache, to, sector, n)) {
            return false;
        }
        to += (size_t)n << self->sector_shift;
        sector += n;
        count -= n;
    }
    return true;
}

static bool split_write(DvmDisc *self, const void *buffer, sec_t sector, sec_t count) {
    const SplitDisc *d = (const SplitDisc *)self;
    const uint8_t *from = buffer;
    while (count != 0u) {
        const sec_t n = piece(d, from, sector, count);
        if (!dvmDiscWriteSectors(d->cache, from, sector, n)) {
            return false;
        }
        from += (size_t)n << self->sector_shift;
        sector += n;
        count -= n;
    }
    return true;
}

static void split_flush(DvmDisc *self) {
    dvmDiscFlush(((SplitDisc *)self)->cache);
}

static void split_destroy(DvmDisc *self) {
    dvmDiscRemoveUser(((SplitDisc *)self)->cache);
    free(self);
}

static const DvmDiscIface k_split = {split_destroy, split_read, split_write, split_flush};

DvmDisc *__wrap_dvmDiscCacheCreate(DvmDisc *inner, unsigned pages, unsigned page_sectors) {
    SplitDisc *const d = calloc(1, sizeof *d);
    if (d == NULL) {
        return inner; // (no memory for these few bytes: the disc without a cache, as libdvm does without the cache's own)
    }
    DvmDisc *const cache = __real_dvmDiscCacheCreate(inner, pages, page_sectors);
    if (cache == NULL || cache == inner) {
        free(d);
        return cache; // (no cache was made: nothing to get wrong)
    }
    d->base = *cache;
    d->base.vt = &k_split;
    d->cache = cache;
    d->page = page_sectors;
    dvmDiscAddUser(cache);
    return &d->base;
}
