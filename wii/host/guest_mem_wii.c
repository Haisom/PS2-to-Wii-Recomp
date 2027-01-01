// SPDX-License-Identifier: MIT
// The guest's memories for a runtime built with PS2_GUEST_MEMORY_EXTERNAL: the EE's 32 MB, the IOP's 2 MB and the
// scratchpad as absolute symbols in MEM2 (MEM1's 24 MB could not hold them beside the program). The names are the
// runtime's C++ ones; a wrong one fails the link.
//
// PS2WII_RAM_PAGES (runner_wii.h): the EE's memory is mapped by the processor's page table instead of lying in a
// block translation's view, so that each of its pages can be in MEM1 or in MEM2 and change places.
//  - The table (PowerPC Operating Environment Architecture, Book III, "Hashed Page Tables", 32-bit; WiiLibs
//    xbox/runtime/mem_wii.c runs a demand-paged guest on the same registers): 128 KB, 2048 groups of 8 entries of
//    two words (V | VSID | H | API, RPN | R | C | WIMG | PP). A page's group is VSID ^ its index in the segment, so
//    the window's consecutive pages fall in consecutive groups, 4 or 5 a group: every page has its entry from the
//    start and keeps it, no page ever faults, and the entry of page n is found without a search (group by its
//    index, place n / 2048). R and C are set from the start: the processor then writes nothing into the table but
//    the R bits a look has cleared.
//  - Segment register 3 (the window's 256 MB) gets the VSID, and so do 5, 6 and 11: the window + 0x20000000,
//    + 0x30000000 and + 0x80000000 are the same pages, as the PS2's uncached and kernel mirrors of its memory are
//    (a load that adds the game's address to the window's start reaches a mirror's address there). The others stay
//    libogc's direct-store segments, which fault. SDR1 and the segment register are set in real mode, as WiiLibs' wl_xb_mmu_table_set does (PEM 2.3.17).
//  - Which pages are worth MEM1: a look clears every entry's R bit and the TLB, and the next vblank reads which
//    the processor set again: the pages that frame used. A page used in look after look counts up, one not used
//    counts down; pages that count high and lie in MEM2 change places with pages of the pool that count low: the
//    two pages' bytes are exchanged through the window and the two entries' frames with them (tlbie for both). A
//    fight's pages are found in a second or two; then a look every half second costs a third of a millisecond.
// Only the emulation's thread reads and writes the EE's memory (and runs the looks), so nothing is locked.
#include <string.h>

#include "host/runner_wii.h"

#define STR2(x) #x
#define STR(x) STR2(x)
#define PLACE(sym, at) ".globl " sym "\n\t.set " sym ", " STR(at) "\n\t"

__asm__(PLACE("_ZN3ps25g_ramE", PS2WII_EE_RAM_AT)
        PLACE("_ZN3ps23iop5g_ramE", PS2WII_IOP_RAM_AT)
        PLACE("ps2_spu2_ram", PS2WII_SPU2_RAM_AT));

// The scratchpad is the program's own, in MEM1: the game writes all 16 KB of it and reads half back every frame of a
// fight, 750 lines that cost a third in MEM1 of what they cost at PS2WII_SPR_AT (which stays unused).
// (Whole pages, and one more for the runtime's bytes past the end: with PS2WII_RAM_PAGES the page table shows them a
// second time where the game's scratchpad addresses fall, the window's start + 0x70000000, so that a load or store
// that adds the guest's address to the window's start needs no test for the scratchpad either.)
uint8_t ps2wii_spr[0x5000] __asm__("_ZN3ps25g_sprE") __attribute__((aligned(0x1000)));

_Static_assert((PS2WII_IOP_RAM_AT & 63u) == 0u && (PS2WII_SPR_AT & 63u) == 0u && (PS2WII_SPU2_RAM_AT & 63u) == 0u, "the runtime's arrays are 64-byte aligned");
_Static_assert(PS2WII_MEM2_END <= PS2WII_HITEXT_AT, "the guest's memories end below the code's second segment");

#if defined(PS2WII_RAM_PAGES)

#include "wl/platform/memfast.h"

#define PAGE 0x1000u
#define PAGES 8193u  // the 32 MB and the page its 64 bytes more reach into
#define POOL ((uint32_t)PS2WII_RAM_POOL_PAGES)
#define GROUPS 2048u
#define VSID 0x123u
#define SPR_VSID 0x124u  // segment 10: the scratchpad's second view
#define SPR_VIEW ((uint32_t)PS2WII_EE_RAM_AT + 0x70000000u)
#define SPR_PAGES 5u
#define INDEX0 (((uint32_t)PS2WII_EE_RAM_AT >> 12) & 0xFFFFu)  // the window's first page in its segment
#define PTE_R 0x100u
#define PTE_C 0x80u
#define LOOK_SWAPS 32u   // pages moved in a look at most (a move is three copies of 4 KB)
#define LOOK_PAUSE 30u   // vblanks between looks once nothing moves
#define SCORE_UP 3u
#define SCORE_TOP 12u
#define SCORE_IN 6u      // a page in MEM2 that counts this high is worth the pool
#define USED 0x80u       // (in a score: the last look found the page used)

_Static_assert(((uint32_t)PS2WII_EE_RAM_AT & 0xFFFu) == 0u && ((uint32_t)PS2WII_EE_RAM_AT >> 28) == 3u, "the window: whole pages of segment 3");
_Static_assert(INDEX0 + PAGES <= 0x10000u, "the window in one segment");
_Static_assert((SPR_VIEW >> 28) == 10u, "the scratchpad's view in segment 10");

static uint32_t g_htab[GROUPS * 16u] __attribute__((aligned(0x20000)));
static uint8_t g_pool[POOL * PAGE] __attribute__((aligned(0x1000)));
static uint8_t g_spare[PAGE] __attribute__((aligned(32)));
static uint16_t g_where[PAGES];     // a page's frame: below POOL the pool's, from POOL up MEM2's
static uint16_t g_pool_page[POOL];  // the page in each of the pool's frames
static uint8_t g_score[PAGES];
static Ps2WiiRamPages g_stats;
static uint32_t g_pause;
static uint32_t g_looking;  // 0: no look under way; else the looks since the pause (the R bits are clear since the last)

void ps2wii_mmu_set(uint32_t sdr1, uint32_t sr3, uint32_t sr10);
// (interrupts off; registers only between the two rfi: the code runs at its physical address)
__asm__("    .section .text.ps2wii_mmu_set,\"ax\",@progbits\n"
        "    .globl ps2wii_mmu_set\n"
        "ps2wii_mmu_set:\n"
        "    mfmsr   6\n"
        "    lis     8, 1f@ha\n"
        "    addi    8, 8, 1f@l\n"
        "    clrlwi  8, 8, 2\n"
        "    mtsrr0  8\n"
        "    rlwinm  9, 6, 0, 28, 25\n"  // (MSR[IR] and MSR[DR] off)
        "    mtsrr1  9\n"
        "    rfi\n"
        "1:\n"
        "    sync\n"
        "    mtsr    3, 4\n"
        "    mtsr    5, 4\n"   // (the window again 0x20000000, 0x30000000 and 0x80000000 on: the PS2's mirrors of its
        "    mtsr    6, 4\n"   // memory, which Tekken 5 addresses its frame's lists by; the same VSID and the same
        "    mtsr    11, 4\n"  // page numbers are the same entries)
        "    mtsr    10, 5\n"
        "    isync\n"
        "    sync\n"
        "    mtsdr1  3\n"
        "    isync\n"
        "    li      8, 64\n"
        "    mtctr   8\n"
        "    li      8, 0\n"
        "2:\n"
        "    tlbie   8\n"
        "    addi    8, 8, 0x1000\n"
        "    bdnz    2b\n"
        "    sync\n"
        "    lis     8, 3f@ha\n"
        "    addi    8, 8, 3f@l\n"
        "    mtsrr0  8\n"
        "    mtsrr1  6\n"
        "    rfi\n"
        "3:\n"
        "    blr\n"
        "    .previous\n");

static inline uint8_t *window(uint32_t page) {
    return (uint8_t *)(uintptr_t)((uint32_t)PS2WII_EE_RAM_AT + page * PAGE);
}

static inline uint32_t *pte_of(uint32_t page) {
    return &g_htab[((VSID ^ (INDEX0 + page)) & (GROUPS - 1u)) * 16u + (page >> 11) * 2u];
}

// A frame's physical page number (the cached views are the physical addresses + 0x80000000).
static inline uint32_t rpn_of(uint32_t where) {
    const uint32_t at = where < POOL ? (uint32_t)(uintptr_t)g_pool + where * PAGE
                                     : (uint32_t)PS2WII_EE_FRAMES_AT + (where - POOL) * PAGE;
    return (at - 0x80000000u) >> 12;
}

static inline void tlb_flush(void) {
    uint32_t ea;
    for (ea = 0; ea < 64u * PAGE; ea += PAGE) {
        __asm__ volatile("tlbie %0" : : "r"(ea) : "memory");
    }
    __asm__ volatile("sync" : : : "memory");
}

static void map_all(void) {
    uint32_t n;
    memset(g_htab, 0, sizeof g_htab);
    // (the pool starts with the top 4 MB: the stack, and where Tekken 5 builds its display lists)
    for (n = 0; n < PAGES; n++) {
        uint32_t where;
        if (n < 8192u - POOL) {
            where = POOL + n;
        } else if (n < 8192u) {
            where = n - (8192u - POOL);
            g_pool_page[where] = (uint16_t)n;
        } else {
            where = POOL + (8192u - POOL);  // (the page past the end: MEM2's last frame)
        }
        g_where[n] = (uint16_t)where;
        uint32_t *const pte = pte_of(n);
        pte[0] = 0x80000000u | (VSID << 7) | ((INDEX0 + n) >> 10);
        pte[1] = (rpn_of(where) << 12) | PTE_R | PTE_C | 2u;  // (cached, read and write)
    }
    // the scratchpad's second view: its groups' last place (the window's pages take a group's first five at most)
    for (n = 0; n < SPR_PAGES; n++) {
        const uint32_t index = ((SPR_VIEW >> 12) & 0xFFFFu) + n;
        uint32_t *const pte = &g_htab[((SPR_VSID ^ index) & (GROUPS - 1u)) * 16u + 7u * 2u];
        pte[0] = 0x80000000u | (SPR_VSID << 7) | (index >> 10);
        pte[1] = ((((uint32_t)(uintptr_t)ps2wii_spr + n * PAGE) - 0x80000000u) & 0xFFFFF000u) | PTE_R | PTE_C | 2u;
    }
}

void ps2wii_guest_mem_place(void) {
    map_all();
    {
        uint32_t msr;
        __asm__ volatile("mfmsr %0" : "=r"(msr));
        __asm__ volatile("mtmsr %0" : : "r"(msr & ~0x8000u) : "memory");  // (external interrupts off)
        ps2wii_mmu_set(((uint32_t)(uintptr_t)g_htab - 0x80000000u) | (sizeof g_htab / 0x10000u - 1u), VSID, SPR_VSID);
        __asm__ volatile("mtmsr %0" : : "r"(msr) : "memory");
    }
    wl_memfast_cached_range((uintptr_t)PS2WII_EE_RAM_AT, PAGES * PAGE);
    memset((void *)(uintptr_t)PS2WII_MEM2_BASE, 0, PS2WII_MEM2_END - PS2WII_MEM2_BASE);  // (MEM2's frames, the IOP's memory and the rest)
    memset(g_pool, 0, sizeof g_pool);
    // (and through the window, every page once: a wrong entry faults here, at the start, with the address in the report)
    memset(window(0), 0, PAGES * PAGE);
    // (and the scratchpad's two views are one memory)
    {
        volatile uint8_t *const view = (volatile uint8_t *)(uintptr_t)SPR_VIEW;
        ps2wii_spr[0x3FFF] = 0x5Au;
        view[0x10] = 0xA5u;
        if (view[0x3FFF] != 0x5Au || ps2wii_spr[0x10] != 0xA5u) {
            __asm__ volatile("trap");
        }
        ps2wii_spr[0x3FFF] = 0;
        view[0x10] = 0;
    }
}

static void clear_referenced(void) {
    uint32_t n;
    for (n = 0; n < 8192u; n++) {
        // (a byte, as the processor writes it: Broadway manual 5.4.6)
        ((volatile uint8_t *)pte_of(n))[6] &= (uint8_t)~(PTE_R >> 8);
    }
    tlb_flush();
}

// `hot` (in MEM2) and `cold` (in the pool) change frames.
static void swap_pages(uint32_t hot, uint32_t cold) {
    uint32_t *const ph = pte_of(hot), *const pc = pte_of(cold);
    const uint32_t wh = ph[1], wc = pc[1];
    const uint16_t fh = g_where[hot], fc = g_where[cold];
    memcpy(g_spare, window(hot), PAGE);
    memcpy(window(hot), window(cold), PAGE);
    memcpy(window(cold), g_spare, PAGE);
    ph[1] = (wc & 0xFFFFF000u) | (wh & 0xFFFu);
    pc[1] = (wh & 0xFFFFF000u) | (wc & 0xFFFu);
    __asm__ volatile("tlbie %0\n\ttlbie %1\n\tsync" : : "r"(window(hot)), "r"(window(cold)) : "memory");
    g_where[hot] = fc;
    g_where[cold] = fh;
    g_pool_page[fc] = (uint16_t)hot;
}

static uint32_t look(void) {
    static uint16_t wanted[LOOK_SWAPS];
    uint32_t n, wants = 0, swaps = 0, touched = 0, outside = 0, k, level;
    for (n = 0; n < 8192u; n++) {
        uint8_t score = g_score[n] & (uint8_t)~USED;
        if (pte_of(n)[1] & PTE_R) {
            score = (uint8_t)(score + SCORE_UP > SCORE_TOP ? SCORE_TOP : score + SCORE_UP);
            g_score[n] = score | USED;
            touched++;
            if (g_where[n] >= POOL) {
                outside++;
                if (score >= SCORE_IN && wants < LOOK_SWAPS) {
                    wanted[wants++] = (uint16_t)n;
                }
            }
        } else {
            g_score[n] = score ? (uint8_t)(score - 1u) : 0u;
        }
    }
    // the pool's pages not used now, the lowest counts first, for the wanted ones that count well above them
    for (level = 0; level + SCORE_IN <= SCORE_TOP && swaps < wants; level++) {
        for (k = 0; k < POOL && swaps < wants; k++) {
            const uint32_t page = g_pool_page[k];
            if (g_score[page] == level && (g_score[wanted[swaps]] & (uint8_t)~USED) >= level + SCORE_IN) {
                swap_pages(wanted[swaps], page);
                swaps++;
            }
        }
    }
    g_stats.looks++;
    g_stats.swaps += swaps;
    g_stats.touched = touched;
    g_stats.outside = outside;
    return swaps;
}

void ps2wii_ram_pages_step(void) {
    if (g_looking == 0) {
        if (g_pause != 0) {
            g_pause--;
            return;
        }
        clear_referenced();
        g_looking = 1;
        return;
    }
    // (two looks at least, for a page to be seen used twice; then for as long as pages move)
    if (look() != 0 || g_looking < 2u) {
        clear_referenced();
        g_looking++;
    } else {
        g_looking = 0;
        g_pause = LOOK_PAUSE;
    }
}

void ps2wii_ram_pages_stats(Ps2WiiRamPages *out) {
    *out = g_stats;
}

#else

void ps2wii_guest_mem_place(void) {
    memset((void *)(uintptr_t)PS2WII_MEM2_BASE, 0, PS2WII_MEM2_END - PS2WII_MEM2_BASE);
}

#endif
