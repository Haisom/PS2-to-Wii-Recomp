// SPDX-License-Identifier: MIT
// newlib's heap with an overflow (heap_overflow.h): the linker's --wrap sends malloc, calloc,
// realloc, free, memalign, aligned_alloc, malloc_usable_size and newlib's reentrant forms of
// them here; the allocator newlib really has (__real_*) is the primary, and what it cannot hold
// comes from a wl_mem heap (a MEM2 tag) instead. Opt in from CMake with
// wl_platform_heap_overflow(<executable>); wl_heap_overflow_enable(tag) arms it after wl_mem_init.
//
// Why both the plain and the reentrant names: devkitPPC's newlib keeps malloc, free, ... in
// objects of their own that call _malloc_r, _free_r, ... (so wrapping the reentrant forms
// catches what libc itself allocates: fopen, strdup, ...), while a nano-malloc build defines
// both in one object (so the plain names must be wrapped too). Either way the work is one
// code path, in the core.
//
// The one hazard: newlib's own calloc, realloc and memalign call _malloc_r, which would now
// reach this file and could hand them a block of another heap, to be cut up as if it were
// theirs. The primary's operations therefore run with malloc's lock held and `inside_newlib`
// raised, and a _malloc_r that finds it raised goes straight to newlib. (The lock is
// libsysbase's recursive __malloc_lock, which newlib takes itself.)
//
// This file includes no libogc header; the host tests compile it against a fake __real_* set.
#include <malloc.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/heap_overflow.h"
#include "wl/platform/heap_sites.h"
#include "wl/platform/log_writer.h"
#include "wl/platform/mem_census.h"
#include "wl/platform/platform.h"
#include <stdio.h>

#if defined(__has_include)
#if __has_include(<reent.h>)
#include <reent.h>
#define WL_HAVE_REENT 1
#endif
#endif
#ifndef WL_HAVE_REENT
struct _reent;
#define _REENT ((struct _reent *)0)
#endif

#define LOG_TAG "heap"

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *pointer, size_t size);
void __real_free(void *pointer);
void *__real_memalign(size_t alignment, size_t size);
size_t __real_malloc_usable_size(void *pointer);
void *__real__malloc_r(struct _reent *reent, size_t size);
void *__real__calloc_r(struct _reent *reent, size_t count, size_t size);
void *__real__realloc_r(struct _reent *reent, void *pointer, size_t size);
void __real__free_r(struct _reent *reent, void *pointer);
void *__real__memalign_r(struct _reent *reent, size_t alignment, size_t size);
size_t __real__malloc_usable_size_r(struct _reent *reent, void *pointer);

void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t count, size_t size);
void *__wrap_realloc(void *pointer, size_t size);
void __wrap_free(void *pointer);
void *__wrap_memalign(size_t alignment, size_t size);
void *__wrap_aligned_alloc(size_t alignment, size_t size);
size_t __wrap_malloc_usable_size(void *pointer);
void *__wrap__malloc_r(struct _reent *reent, size_t size);
void *__wrap__calloc_r(struct _reent *reent, size_t count, size_t size);
void *__wrap__realloc_r(struct _reent *reent, void *pointer, size_t size);
void __wrap__free_r(struct _reent *reent, void *pointer);
void *__wrap__memalign_r(struct _reent *reent, size_t alignment, size_t size);
size_t __wrap__malloc_usable_size_r(struct _reent *reent, void *pointer);

void __malloc_lock(struct _reent *reent);
void __malloc_unlock(struct _reent *reent);

// (large blocks kept from the start: heap_overflow.h, WlOverflowKeep; "heapkeepold" turns it off)
static WlOverflow g_overflow = {.keep = {.on = true, .min = WL_HEAP_KEEP_MIN, .max_bytes = WL_HEAP_KEEP_MAX}};
// The accounting by call site, once wl_heap_overflow_track_sites has turned it on.
static WlHeapSites g_site_table;
static WlHeapSites *g_sites;
// Raised (under the malloc lock) while newlib's own function runs for us.
static int inside_newlib;

static struct _reent *reent_of(void *ctx) {
    return ctx != NULL ? (struct _reent *)ctx : _REENT;
}

static void enter(void *ctx) {
    __malloc_lock(reent_of(ctx));
    inside_newlib++;
}

static void leave(void *ctx) {
    inside_newlib--;
    __malloc_unlock(reent_of(ctx));
}

// ---- the primary through the plain names (ctx unused) -----------------------------------------

static void *plain_alloc(void *ctx, size_t align, size_t size) {
    enter(ctx);
    void *p = align != 0u ? __real_memalign(align, size) : __real_malloc(size);
    leave(ctx);
    return p;
}

static void *plain_calloc(void *ctx, size_t count, size_t size) {
    enter(ctx);
    void *p = __real_calloc(count, size);
    leave(ctx);
    return p;
}

static void *plain_realloc(void *ctx, void *ptr, size_t size) {
    enter(ctx);
    void *p = __real_realloc(ptr, size);
    leave(ctx);
    return p;
}

static void plain_free(void *ctx, void *ptr) {
    enter(ctx);
    __real_free(ptr);
    leave(ctx);
}

static size_t plain_usable(void *ctx, void *ptr) {
    enter(ctx);
    size_t n = __real_malloc_usable_size(ptr);
    leave(ctx);
    return n;
}

static void primary_usage(void *ctx, size_t *used, size_t *free_bytes) {
    (void)ctx;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    struct mallinfo info = mallinfo();
#pragma GCC diagnostic pop
    *used = (size_t)info.uordblks;
    *free_bytes = (size_t)info.fordblks;
}

static const WlOverflowPrimary k_plain = {NULL,       plain_alloc,  plain_calloc,  plain_realloc,
                                          plain_free, plain_usable, primary_usage, {0u, 0u}};

// ---- the primary through the reentrant names (ctx = the reent) --------------------------------

static void *reent_alloc(void *ctx, size_t align, size_t size) {
    enter(ctx);
    void *p = align != 0u ? __real__memalign_r(reent_of(ctx), align, size)
                          : __real__malloc_r(reent_of(ctx), size);
    leave(ctx);
    return p;
}

static void *reent_calloc(void *ctx, size_t count, size_t size) {
    enter(ctx);
    void *p = __real__calloc_r(reent_of(ctx), count, size);
    leave(ctx);
    return p;
}

static void *reent_realloc(void *ctx, void *ptr, size_t size) {
    enter(ctx);
    void *p = __real__realloc_r(reent_of(ctx), ptr, size);
    leave(ctx);
    return p;
}

static void reent_free(void *ctx, void *ptr) {
    enter(ctx);
    __real__free_r(reent_of(ctx), ptr);
    leave(ctx);
}

static size_t reent_usable(void *ctx, void *ptr) {
    enter(ctx);
    size_t n = __real__malloc_usable_size_r(reent_of(ctx), ptr);
    leave(ctx);
    return n;
}

static WlOverflowPrimary reent_primary(struct _reent *reent) {
    WlOverflowPrimary p = {reent_of(reent), reent_alloc,  reent_calloc,  reent_realloc,
                           reent_free,      reent_usable, primary_usage, {0u, 0u}};
    return p;
}

// True when newlib's own function (running for us) is calling: the caller holds the lock.
static bool nested(struct _reent *reent) {
    __malloc_lock(reent);
    bool inside = inside_newlib != 0;
    __malloc_unlock(reent);
    return inside;
}

// ---- who asked, when both heaps are full ------------------------------------------------------

// A request that fails once tends to fail again at once (card 30: a stream asking for its 64 KB
// chunk every 2 ms, 6248 identical lines that flooded the log's ring): each kind of failure (what,
// its size) is written WL_LOG_REPEATS_SHOWN (3) times, then counted and written again with its
// count at 4, 8, 16, ... wl_platform_log_lossless_set(false): every failure written.
#define FAIL_KINDS 16u
static struct {
    const char *what;
    size_t size;
    uint32_t count;
} g_fail_kinds[FAIL_KINDS];
static uint32_t g_fail_other; // kinds past the table's

// how many times this kind has failed, this one counted (0: not counted, the table is full)
static uint32_t fail_count(const char *what, size_t size) {
    wl_platform_mem_lock();
    uint32_t n = 0;
    for (uint32_t i = 0; i < FAIL_KINDS; i++) {
        if (g_fail_kinds[i].what == NULL) {
            g_fail_kinds[i].what = what;
            g_fail_kinds[i].size = size;
        }
        if (g_fail_kinds[i].what == what && g_fail_kinds[i].size == size) {
            n = ++g_fail_kinds[i].count;
            break;
        }
    }
    if (n == 0u) {
        g_fail_other++;
    }
    wl_platform_mem_unlock();
    return n;
}

#if defined(__PPC__) && !defined(__linux__)
#define FAIL_CALLERS 8
#define FAIL_CHAIN 16
static bool frame_ok(const unsigned long *frame) {
    unsigned long a = (unsigned long)frame;
    return (a & 3u) == 0u && ((a >= 0x80000000UL && a < 0x817FFFF8UL) || (a >= 0x90000000UL && a < 0x93FFFFF8UL));
}
#endif

static void on_fail(void *user, const char *what, size_t size, size_t align, const uintptr_t site[2]) {
    (void)user;
    uint32_t n = fail_count(what, size);
    bool counted = wl_platform_log_lossless();
    if (counted && n > WL_LOG_REPEATS_SHOWN && (n & (n - 1u)) != 0u) {
        return;
    }
    char times[48] = "";
    if (counted && n > 1u) {
        snprintf(times, sizeof times, " (%u times; repeats counted)", (unsigned)n);
    }
    // why: the heap walked now (mem_census.h): a fragmented heap (as much free as was asked, no
    // piece that large) is told from a full one
    char why[64];
    wl_heap_fail_text(size, why, sizeof why);
    char from[112] = "";
#ifdef FAIL_CALLERS
    // Who asked: the wrapper's caller and its caller (site), then the return addresses on up the
    // frame chain from there, for addr2line on the program's ELF. The chain is walked from here
    // (its first frames are this file's and the core's) and printed from the frame that returns to
    // the site; without the site, from the first. The chain lives in MEM1 (24 MB) or MEM2 (64 MB):
    // a frame outside them, or not on a word, ends it (the gap between them is unmapped).
    unsigned long chain[FAIL_CHAIN] = {0};
    int depth = 0;
    unsigned long *frame = __builtin_frame_address(0);
    while (depth < FAIL_CHAIN && frame_ok(frame)) {
        frame = (unsigned long *)frame[0];
        if (!frame_ok(frame)) {
            break;
        }
        chain[depth++] = frame[1];
    }
    int first = 0;
    for (int i = 0; i < depth; i++) {
        if (site[0] != 0u && chain[i] == (unsigned long)site[0]) {
            first = i;
            break;
        }
    }
    unsigned long callers[FAIL_CALLERS] = {0};
    callers[0] = site[0] != 0u ? (unsigned long)site[0] : chain[0];
    for (int i = 1; i < FAIL_CALLERS && first + i < depth; i++) {
        callers[i] = chain[first + i];
    }
    if (site[0] != 0u && site[1] != 0u && callers[1] == 0u) {
        callers[1] = (unsigned long)site[1];
    }
    snprintf(from, sizeof from, ", from %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx", callers[0], callers[1],
             callers[2], callers[3], callers[4], callers[5], callers[6], callers[7]);
#else
    if (site[0] != 0u) {
        snprintf(from, sizeof from, ", from %08lx %08lx", (unsigned long)site[0], (unsigned long)site[1]);
    }
#endif
    WL_LOG_E(LOG_TAG, "%s(%u%s) failed: %s%s%s%s", what, (unsigned)size, align != 0u ? ", aligned" : "", why,
             g_overflow.armed ? "; the overflow heap is full too" : "", times, from);
}

// who asked is logged from the start, before the overflow heap is armed (if ever): an allocation
// that fails with the reclaimer's memory given back too (mem_census.h)
// The kept large blocks' census row: what they hold of the heap now, their counts.
static void keep_census(void *user, WlMemCensusReport *out) {
    (void)user;
    WlOverflowKeep k;
    wl_overflow_keep_stats(&g_overflow, &k);
    out->bytes = k.bytes;
    if (k.on || k.served != 0u) {
        snprintf(out->note, sizeof out->note, "%u, peak %u KB, %u served, %u flushes", (unsigned)k.count,
                 (unsigned)(k.peak_bytes >> 10), (unsigned)k.served, (unsigned)k.flushes);
    }
}

// The kept blocks as the floor's spare memory (mem_census.h): a request the heap refuses gets them
// back first, whatever thread asks.
static void keep_spare(size_t *bytes, size_t *largest) {
    WlOverflowKeep k;
    wl_overflow_keep_stats(&g_overflow, &k);
    size_t most = 0;
    for (uint32_t i = 0; i < k.count && i < WL_OVERFLOW_KEEP; i++) {
        most = k.size[i] > most ? k.size[i] : most;
    }
    *bytes = k.bytes;
    *largest = most;
}

__attribute__((constructor)) static void hook_failures(void) {
    wl_overflow_set_fail_hook(&g_overflow, on_fail, NULL);
    (void)wl_mem_census_add("heap keep", keep_census, NULL);
    wl_platform_heap_set_spare(keep_spare);
}

// ---- the accounting by call site --------------------------------------------------------------

// The return addresses into the wrapper's caller and into that one's caller. On the Wii, from the
// EABI frames: the wrapper's back chain is its caller's frame, whose LR word holds the return
// into the caller; the caller's back chain leads to the frame holding its own return. A macro, so
// that the frame read is the wrapper's. Elsewhere only the first (the host's frames may have no
// chain).
#if defined(__powerpc__) && !defined(__linux__)
#define IN_RAM(p) ((unsigned long)(p) >= 0x80000000UL && (unsigned long)(p) < 0x94000000UL)
#define CALLERS(c0, c1)                                                                            \
    do {                                                                                           \
        unsigned long *caller_frame_ = *(unsigned long **)__builtin_frame_address(0);              \
        (c0) = (uintptr_t)__builtin_return_address(0);                                             \
        (c1) = 0u;                                                                                 \
        if (IN_RAM(caller_frame_) && IN_RAM(caller_frame_[0])) {                                   \
            (c1) = (uintptr_t)((unsigned long *)caller_frame_[0])[1];                              \
        }                                                                                          \
    } while (0)
#else
#define CALLERS(c0, c1)                                                                            \
    do {                                                                                           \
        (c0) = (uintptr_t)__builtin_return_address(0);                                             \
        (c1) = 0u;                                                                                 \
    } while (0)
#endif

// A large block had: the heap's floor nudged (mem_census.h), its next look sooner (one store)
static inline void nudge(size_t size, const void *ptr) {
    if (size >= WL_HEAP_FLOOR_NUDGE && ptr != NULL) {
        wl_platform_heap_floor_nudge();
    }
}

static void note_alloc(const WlOverflowPrimary *p, void *ptr, uintptr_t c0, uintptr_t c1) {
    if (g_sites != NULL && ptr != NULL) {
        wl_heap_sites_alloc(g_sites, ptr, wl_overflow_usable_size(&g_overflow, p, ptr), c0, c1);
    }
}

// (before the block goes: once freed, its address may be another thread's new block)
static size_t note_free(const WlOverflowPrimary *p, void *ptr) {
    size_t size = 0u;
    if (g_sites != NULL && ptr != NULL) {
        size = wl_overflow_usable_size(&g_overflow, p, ptr);
        wl_heap_sites_free(g_sites, ptr, size);
    }
    return size;
}

// realloc: the old block taken off first, and put back if it stays (the call failed)
static void *tracked_realloc(const WlOverflowPrimary *p, void *ptr, size_t size, uintptr_t c0,
                             uintptr_t c1) {
    size_t old = note_free(p, ptr);
    void *q = wl_overflow_realloc(&g_overflow, p, ptr, size);
    if (q != NULL) {
        note_alloc(p, q, c0, c1);
    } else if (ptr != NULL && size != 0u && g_sites != NULL) {
        wl_heap_sites_alloc(g_sites, ptr, old, c0, c1);
    }
    return q;
}

// ---- the wrapped names ------------------------------------------------------------------------
//
// Each takes who asked (CALLERS) into its copy of the primary, for the accounting by call site and
// for a failure's line (on_fail): a few loads and stores beside newlib's own work.

void *__wrap_malloc(size_t size) {
    WlOverflowPrimary p = k_plain;
    CALLERS(p.site[0], p.site[1]);
    void *q = wl_overflow_malloc(&g_overflow, &p, size);
    note_alloc(&p, q, p.site[0], p.site[1]);
    nudge(size, q);
    return q;
}

void *__wrap_calloc(size_t count, size_t size) {
    WlOverflowPrimary p = k_plain;
    CALLERS(p.site[0], p.site[1]);
    void *q = wl_overflow_calloc(&g_overflow, &p, count, size);
    note_alloc(&p, q, p.site[0], p.site[1]);
    nudge(count * size, q);
    return q;
}

void *__wrap_realloc(void *pointer, size_t size) {
    WlOverflowPrimary p = k_plain;
    CALLERS(p.site[0], p.site[1]);
    void *q = g_sites != NULL ? tracked_realloc(&p, pointer, size, p.site[0], p.site[1])
                              : wl_overflow_realloc(&g_overflow, &p, pointer, size);
    nudge(size, q);
    return q;
}

void __wrap_free(void *pointer) {
    note_free(&k_plain, pointer);
    wl_overflow_free(&g_overflow, &k_plain, pointer);
}

void *__wrap_memalign(size_t alignment, size_t size) {
    WlOverflowPrimary p = k_plain;
    CALLERS(p.site[0], p.site[1]);
    void *q = wl_overflow_memalign(&g_overflow, &p, alignment, size);
    note_alloc(&p, q, p.site[0], p.site[1]);
    nudge(size, q);
    return q;
}

void *__wrap_aligned_alloc(size_t alignment, size_t size) {
    WlOverflowPrimary p = k_plain;
    CALLERS(p.site[0], p.site[1]);
    void *q = wl_overflow_memalign(&g_overflow, &p, alignment, size);
    note_alloc(&p, q, p.site[0], p.site[1]);
    nudge(size, q);
    return q;
}

size_t __wrap_malloc_usable_size(void *pointer) {
    return wl_overflow_usable_size(&g_overflow, &k_plain, pointer);
}

void *__wrap__malloc_r(struct _reent *reent, size_t size) {
    if (nested(reent)) {
        return __real__malloc_r(reent, size);
    }
    WlOverflowPrimary p = reent_primary(reent);
    CALLERS(p.site[0], p.site[1]);
    void *q = wl_overflow_malloc(&g_overflow, &p, size);
    note_alloc(&p, q, p.site[0], p.site[1]);
    nudge(size, q);
    return q;
}

void *__wrap__calloc_r(struct _reent *reent, size_t count, size_t size) {
    if (nested(reent)) {
        return __real__calloc_r(reent, count, size);
    }
    WlOverflowPrimary p = reent_primary(reent);
    CALLERS(p.site[0], p.site[1]);
    void *q = wl_overflow_calloc(&g_overflow, &p, count, size);
    note_alloc(&p, q, p.site[0], p.site[1]);
    nudge(count * size, q);
    return q;
}

void *__wrap__realloc_r(struct _reent *reent, void *pointer, size_t size) {
    if (nested(reent)) {
        return __real__realloc_r(reent, pointer, size);
    }
    WlOverflowPrimary p = reent_primary(reent);
    CALLERS(p.site[0], p.site[1]);
    void *q = g_sites != NULL ? tracked_realloc(&p, pointer, size, p.site[0], p.site[1])
                              : wl_overflow_realloc(&g_overflow, &p, pointer, size);
    nudge(size, q);
    return q;
}

void __wrap__free_r(struct _reent *reent, void *pointer) {
    if (nested(reent)) {
        // newlib's own (its free calling _free_r, its realloc's old block or split remainder):
        // straight back to it, never kept (WlOverflowKeep) behind the back of the call it serves
        __real__free_r(reent, pointer);
        return;
    }
    WlOverflowPrimary p = reent_primary(reent);
    note_free(&p, pointer);
    wl_overflow_free(&g_overflow, &p, pointer);
}

void *__wrap__memalign_r(struct _reent *reent, size_t alignment, size_t size) {
    if (nested(reent)) {
        return __real__memalign_r(reent, alignment, size);
    }
    WlOverflowPrimary p = reent_primary(reent);
    CALLERS(p.site[0], p.site[1]);
    void *q = wl_overflow_memalign(&g_overflow, &p, alignment, size);
    note_alloc(&p, q, p.site[0], p.site[1]);
    nudge(size, q);
    return q;
}

size_t __wrap__malloc_usable_size_r(struct _reent *reent, void *pointer) {
    if (wl_overflow_owns(&g_overflow, pointer)) {
        return wl_overflow_usable_size(&g_overflow, NULL, pointer);
    }
    return __real__malloc_usable_size_r(reent, pointer);
}

// ---- the public part --------------------------------------------------------------------------

WlResult wl_heap_overflow_enable(WlMemTag tag) {
    WlResult r = wl_overflow_init(&g_overflow, tag);
    if (r == WL_OK) {
        wl_overflow_set_fail_hook(&g_overflow, on_fail, NULL);
    }
    return r;
}

void wl_heap_overflow_disable(void) {
    wl_overflow_stop(&g_overflow);
}

void wl_heap_overflow_stats(WlOverflowStats *out) {
    wl_overflow_stats(&g_overflow, out);
}

void wl_heap_overflow_usage(WlOverflowUsage *out) {
    wl_overflow_usage(&g_overflow, &k_plain, out);
}

void wl_heap_overflow_log_usage(void) {
    wl_overflow_log_usage(&g_overflow, &k_plain);
}

bool wl_heap_overflow_owns(const void *ptr) {
    return wl_overflow_owns(&g_overflow, ptr);
}

WlResult wl_heap_overflow_track_sites(void *storage, size_t bytes, uint32_t sites,
                                      size_t min_tracked) {
    if (g_sites != NULL) {
        return WL_ERR_STATE;
    }
    WlResult r = wl_heap_sites_init(&g_site_table, storage, bytes, sites, min_tracked);
    if (r == WL_OK) {
        g_sites = &g_site_table;
    }
    return r;
}

void wl_heap_overflow_keep_set(bool on) {
    wl_overflow_keep_set(&g_overflow, &k_plain, on, WL_HEAP_KEEP_MIN, WL_HEAP_KEEP_MAX);
}

void wl_heap_overflow_keep_stats(WlOverflowKeep *out) {
    wl_overflow_keep_stats(&g_overflow, out);
}

void wl_heap_overflow_log_sites(size_t count) {
    wl_heap_sites_log(g_sites, count);
}

size_t wl_heap_overflow_sites_text(bool at_peak, size_t count, char *buf, size_t size) {
    if (size != 0) {
        buf[0] = '\0';
    }
    return wl_heap_sites_text(g_sites, at_peak, count, buf, size);
}

void wl_heap_overflow_site_totals(WlHeapSitesTotals *out) {
    wl_heap_sites_totals(g_sites, out);
}
