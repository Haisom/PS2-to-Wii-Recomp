// SPDX-License-Identifier: MIT
// The step census on the console (stepcensus.h): the trace exception's entry and what a step marks.
//
// libogc's general exception entry (PPCExcptEntryGeneral, tuxedo exception_asm.S; fpcatch_wii.c's notes)
// jumps to the handler of __ppc_excpt_table with translation on and external interrupts off, r11/r12 in
// SPRG0/SPRG1, SRR0/SRR1/CR in __ppc_excpt_buf+0/+4/+8. SRR0 is the instruction that runs next: the entry
// saves every register (a step reads them to find a load's or a store's address), runs the step on a
// stack of its own and returns to the thread with MSR[SE] as it was.
//
// Where the trace must stand aside. The thread's own switch to another (__PPCContextPrepareToJump) clears
// MSR[RI] and goes on through the exception return, which loads SRR0/SRR1 for its rfi: a trace exception
// in there would overwrite them, and the general entry sends an exception taken with RI clear to the panic.
// So a step that finds `mtmsr` about to clear RI takes SE out of the value it loads, and one that finds
// `mtsrr0`, `mtsrr1` or `rfi` next returns with SE off: the thread's saved context keeps SE and is traced
// again when it is switched back to. Exceptions' own handlers are never traced (an exception clears SE).
//
// A step runs in exception context: no floating point (checked by reading the disassembly: the functions
// here use integers only and call nothing).
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <tuxedo/ppc/exception.h>
#include <tuxedo/ppc/intrinsics.h>
#include <tuxedo/ppc/spr.h>

#include "wl/platform/stepcensus.h"

#define INDEX_ENTRIES 0xC000u  // MEM1's pages 0..0x17FF, MEM2's 0x4000..0x7FFF, 64 MB from 0x30000000 0x8000..0xBFFF
#define STEP_STACK_WORDS 768u

// The entry's state (the assembly's offsets)
typedef struct {
    uint32_t regs[32];   // +0
    uint32_t lr;         // +128
    uint32_t ctr;        // +132
    uint32_t xer;        // +136
    uint32_t stack_top;  // +140
    uint16_t *code_index;
    uint16_t *data_index;
    WlStepCodePage *code;
    WlStepDataPage *data;
    uint32_t code_cap, data_cap;
    WlStepCensusTotals t;
    PPCExcptHandlerFn previous;
    WlStepCodePage *at;  // the step's own record of code (NULL: none) and its 256 bytes in it
    uint32_t at_part;
    uint32_t window, window_bytes;  // (wl_stepcensus_window) and its model TLB: a set's two pages, the newer first
    uint32_t tlb[64][2];
} WlStepCensus;
WlStepCensus g_stepcensus;
_Static_assert(offsetof(WlStepCensus, lr) == 128 && offsetof(WlStepCensus, ctr) == 132 &&
                   offsetof(WlStepCensus, xer) == 136 && offsetof(WlStepCensus, stack_top) == 140,
               "the entry's offsets");
_Static_assert(sizeof(WlStepCodePage) == 264 && sizeof(WlStepDataPage) == 40, "the records' sizes");

static uint32_t g_step_stack[STEP_STACK_WORDS];

void wl_stepcensus_entry(void);
uint32_t wl_stepcensus_step(uint32_t pc);

// A page's place in an index: MEM1's cached view (0x80000000, 24 MB), MEM2's (0x90000000, 64 MB), or none.
static inline uint32_t index_of(uint32_t page) {
    const uint32_t top = page >> 12;
    if (top == 0x80u || top == 0x81u) {
        return page & 0x1FFFu;
    }
    if (top >= 0x90u && top <= 0x93u) {
        return 0x4000u | (page & 0x3FFFu);
    }
    // (a range a program maps by pages: where its lines lie the address does not say; counted with MEM1's)
    if (top >= 0x30u && top <= 0x33u) {
        return 0x8000u | (page & 0x3FFFu);
    }
    return INDEX_ENTRIES;
}

// (write: 0 a load, 1 a store, 2 a line cleared whole)
static inline void mark_line(WlStepCensus *c, uint32_t line, uint32_t write) {
    const uint32_t page = line >> 7;
    const uint32_t at = index_of(page);
    WlStepDataPage *p;
    if (at == INDEX_ENTRIES) {
        c->t.other_data++;
        return;
    }
    if (c->data_index[at] == 0) {
        if (c->t.data_pages == c->data_cap) {
            c->t.data_lost++;
            return;
        }
        p = &c->data[c->t.data_pages++];
        p->page = page;
        c->data_index[at] = (uint16_t)c->t.data_pages;
    } else {
        p = &c->data[c->data_index[at] - 1u];
    }
    p->accesses++;
    {
        const uint32_t at_byte = (line >> 3) & 15u;
        const uint8_t bit = (uint8_t)(1u << (line & 7u));
        if (((p->read[at_byte] | p->wrote[at_byte]) & bit) == 0 && write != 2u && c->at != NULL) {
            uint16_t *const first = (page >= 0x90000u ? c->at->first2 : c->at->first1) + c->at_part;
            if (*first != 0xFFFFu) {
                (*first)++;
            }
        }
        if (write) {
            p->wrote[at_byte] |= bit;
        } else {
            p->read[at_byte] |= bit;
        }
    }
}

static inline void mark_data(WlStepCensus *c, uint32_t ea, uint32_t size, uint32_t write) {
    uint32_t line = ea >> 5;
    const uint32_t last = (ea + size - 1u) >> 5;
    if (write) {
        c->t.stores++;
    } else {
        c->t.loads++;
    }
    if (ea - c->window < c->window_bytes) {
        const uint32_t page = ea >> 12;
        uint32_t *const set = c->tlb[page & 63u];
        c->t.window_accesses++;
        if (set[0] != page) {
            if (set[1] != page) {
                c->t.window_tlb_misses++;
            }
            set[1] = set[0];
            set[0] = page;
        }
    }
    for (; line <= last; line++) {
        mark_line(c, line, write);
    }
}

// (D-form 32..55: the bytes moved and whether it stores; lmw/stmw by their first register)
static const uint8_t k_d_size[24] = {4, 4, 1, 1, 4, 4, 1, 1, 2, 2, 2, 2, 2, 2, 0, 0, 4, 4, 8, 8, 4, 4, 8, 8};
static const uint8_t k_d_store[24] = {0, 0, 0, 0, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 0, 1, 0, 0, 0, 0, 1, 1, 1, 1};

// One step: `pc` runs next. Returns nonzero when the trace must stand aside for it.
uint32_t wl_stepcensus_step(uint32_t pc) {
    WlStepCensus *const c = &g_stepcensus;
    const uint32_t code_at = index_of(pc >> 12);
    const uint32_t w = *(const uint32_t *)(uintptr_t)pc;
    const uint32_t op = w >> 26, rt = (w >> 21) & 31u, ra = (w >> 16) & 31u, rb = (w >> 11) & 31u;
    const uint32_t base = ra ? c->regs[ra] : 0u;

    if (++c->t.steps_lo == 0) {
        c->t.steps_hi++;
    }
    if (code_at == INDEX_ENTRIES) {
        c->t.other_code++;
        c->at = NULL;
    } else {
        WlStepCodePage *p = NULL;
        if (c->code_index[code_at] == 0) {
            if (c->t.code_pages == c->code_cap) {
                c->t.code_lost++;
            } else {
                p = &c->code[c->t.code_pages++];
                p->page = pc >> 12;
                c->code_index[code_at] = (uint16_t)c->t.code_pages;
            }
        } else {
            p = &c->code[c->code_index[code_at] - 1u];
        }
        if (p != NULL) {
            p->steps++;
            p->mask[(pc >> 5) & 127u] |= (uint8_t)(1u << ((pc >> 2) & 7u));
            p->count[(pc >> 8) & 15u]++;
        }
        c->at = p;
        c->at_part = (pc >> 8) & 15u;
    }

    if (op >= 32u && op <= 55u) {
        const uint32_t ea = base + (uint32_t)(int32_t)(int16_t)(w & 0xFFFFu);
        const uint32_t size = (op == 46u || op == 47u) ? (32u - rt) * 4u : k_d_size[op - 32u];
        mark_data(c, ea, size, k_d_store[op - 32u]);
        return 0;
    }
    if (op == 56u || op == 57u || op == 60u || op == 61u) {
        mark_data(c, base + (uint32_t)(((int32_t)(w << 20)) >> 20), 8u, op >= 60u);
        return 0;
    }
    if (op == 31u) {
        const uint32_t xo = (w >> 1) & 0x3FFu;
        const uint32_t ea = base + c->regs[rb];
        switch (xo) {
        case 23: case 55: case 534: case 20:  // lwzx lwzux lwbrx lwarx
        case 535: case 567:                   // lfsx lfsux
            mark_data(c, ea, 4u, 0u);
            return 0;
        case 87: case 119:  // lbzx lbzux
            mark_data(c, ea, 1u, 0u);
            return 0;
        case 279: case 311: case 343: case 375: case 790:  // lhzx lhzux lhax lhaux lhbrx
            mark_data(c, ea, 2u, 0u);
            return 0;
        case 599: case 631:  // lfdx lfdux
            mark_data(c, ea, 8u, 0u);
            return 0;
        case 278: case 246:  // dcbt dcbtst: the line fetched
            mark_data(c, ea & ~31u, 32u, 0u);
            return 0;
        case 151: case 183: case 662: case 150:  // stwx stwux stwbrx stwcx.
        case 663: case 695: case 983:            // stfsx stfsux stfiwx
            mark_data(c, ea, 4u, 1u);
            return 0;
        case 215: case 247:  // stbx stbux
            mark_data(c, ea, 1u, 1u);
            return 0;
        case 407: case 439: case 918:  // sthx sthux sthbrx
            mark_data(c, ea, 2u, 1u);
            return 0;
        case 727: case 759:  // stfdx stfdux
            mark_data(c, ea, 8u, 1u);
            return 0;
        case 1014:  // dcbz
            mark_data(c, ea & ~31u, 32u, 2u);
            return 0;
        case 146:  // mtmsr: one that clears RI opens a window no exception may fall in
            if ((c->regs[rt] & 2u) == 0u) {
                c->regs[rt] &= ~(uint32_t)MSR_SE;
                c->t.suspended++;
                c->t.suspended_pc = pc;
                return 1;
            }
            return 0;
        case 467: {  // mtspr: SRR0 and SRR1 are the exception's own
            const uint32_t spr = ((w >> 16) & 31u) | (((w >> 11) & 31u) << 5);
            if (spr == 26u || spr == 27u) {
                c->t.suspended++;
                c->t.suspended_pc = pc;
                return 1;
            }
            return 0;
        }
        default:
            return 0;
        }
    }
    if (op == 4u) {
        const uint32_t x6 = (w >> 1) & 0x3Fu;
        if (x6 == 6u || x6 == 38u || x6 == 7u || x6 == 39u) {  // psq_lx psq_lux psq_stx psq_stux
            mark_data(c, base + c->regs[rb], 8u, x6 & 1u);
        } else if (((w >> 1) & 0x3FFu) == 1014u) {  // dcbz_l
            mark_data(c, (base + c->regs[rb]) & ~31u, 32u, 2u);
        }
        return 0;
    }
    if (op == 19u && ((w >> 1) & 0x3FFu) == 50u) {  // rfi
        c->t.suspended++;
        c->t.suspended_pc = pc;
        return 1;
    }
    return 0;
}

__asm__(
    "    .section .text.wl_stepcensus_entry,\"ax\",@progbits\n"
    "    .globl wl_stepcensus_entry\n"
    "wl_stepcensus_entry:\n"
    "    lis     11, g_stepcensus@ha\n"
    "    addi    11, 11, g_stepcensus@l\n"
    "    stmw    0, 0(11)\n"                   // (r11's and r12's own values next)
    "    mfsprg  12, 0\n"
    "    stw     12, 44(11)\n"
    "    mfsprg  12, 1\n"
    "    stw     12, 48(11)\n"
    "    mflr    0\n"
    "    stw     0, 128(11)\n"
    "    mfctr   0\n"
    "    stw     0, 132(11)\n"
    "    mfxer   0\n"
    "    stw     0, 136(11)\n"
    "    lwz     1, 140(11)\n"                 // (the census's own stack)
    "    lis     9, __ppc_excpt_buf@ha\n"
    "    addi    9, 9, __ppc_excpt_buf@l\n"
    "    lwz     3, 0(9)\n"                    // (SRR0: the instruction that runs next)
    "    bl      wl_stepcensus_step\n"
    "    lis     11, g_stepcensus@ha\n"
    "    addi    11, 11, g_stepcensus@l\n"
    "    lis     9, __ppc_excpt_buf@ha\n"
    "    addi    9, 9, __ppc_excpt_buf@l\n"
    "    lwz     12, 4(9)\n"
    "    cmpwi   3, 0\n"
    "    beq     1f\n"
    "    rlwinm  12, 12, 0, 22, 20\n"          // (MSR[SE] off: the trace stands aside)
    "1:\n"
    "    mtsrr1  12\n"
    "    lwz     12, 0(9)\n"
    "    mtsrr0  12\n"
    "    lwz     12, 8(9)\n"
    "    mtcr    12\n"
    "    lwz     0, 128(11)\n"
    "    mtlr    0\n"
    "    lwz     0, 132(11)\n"
    "    mtctr   0\n"
    "    lwz     0, 136(11)\n"
    "    mtxer   0\n"
    "    lwz     0, 0(11)\n"
    "    lwz     1, 4(11)\n"
    "    lwz     2, 8(11)\n"
    "    lwz     3, 12(11)\n"
    "    lwz     4, 16(11)\n"
    "    lwz     5, 20(11)\n"
    "    lwz     6, 24(11)\n"
    "    lwz     7, 28(11)\n"
    "    lwz     8, 32(11)\n"
    "    lwz     9, 36(11)\n"
    "    lwz     10, 40(11)\n"
    "    lmw     13, 52(11)\n"
    "    lwz     12, 48(11)\n"
    "    lwz     11, 44(11)\n"
    "    rfi\n"
    "    .previous\n");

WlResult wl_stepcensus_init(uint32_t code_pages, uint32_t data_pages) {
    WlStepCensus *const c = &g_stepcensus;
    if (c->code != NULL) {
        return WL_ERR_STATE;
    }
    if (code_pages == 0 || data_pages == 0 || code_pages > 0xFFFFu || data_pages > 0xFFFFu) {
        return WL_ERR_ARG;
    }
    c->code_index = calloc(INDEX_ENTRIES, sizeof(uint16_t));
    c->data_index = calloc(INDEX_ENTRIES, sizeof(uint16_t));
    c->code = calloc(code_pages, sizeof(WlStepCodePage));
    c->data = calloc(data_pages, sizeof(WlStepDataPage));
    if (c->code_index == NULL || c->data_index == NULL || c->code == NULL || c->data == NULL) {
        free(c->code_index);
        free(c->data_index);
        free(c->code);
        free(c->data);
        c->code_index = c->data_index = NULL;
        c->code = NULL;
        c->data = NULL;
        return WL_ERR_NOMEM;
    }
    c->code_cap = code_pages;
    c->data_cap = data_pages;
    g_step_stack[STEP_STACK_WORDS - 8u] = 0;  // (the chain's end)
    c->stack_top = (uint32_t)(uintptr_t)&g_step_stack[STEP_STACK_WORDS - 8u];
    c->previous = PPCExcptGetHandler(PPC_EXCPT_TRACE);
    PPCExcptSetHandler(PPC_EXCPT_TRACE, wl_stepcensus_entry);
    return WL_OK;
}

void wl_stepcensus_window(uint32_t start, uint32_t bytes) {
    g_stepcensus.window = start;
    g_stepcensus.window_bytes = bytes;
}

void wl_stepcensus_arm(void) {
    if (g_stepcensus.code != NULL) {
        PPCMtmsr(PPCMfmsr() | MSR_SE);
    }
}

void wl_stepcensus_disarm(void) {
    PPCMtmsr(PPCMfmsr() & ~(uint32_t)MSR_SE);
}

bool wl_stepcensus_armed(void) {
    return (PPCMfmsr() & MSR_SE) != 0u;
}

const WlStepCodePage *wl_stepcensus_code(uint32_t *count) {
    *count = g_stepcensus.t.code_pages;
    return g_stepcensus.code;
}

const WlStepDataPage *wl_stepcensus_data(uint32_t *count) {
    *count = g_stepcensus.t.data_pages;
    return g_stepcensus.data;
}

void wl_stepcensus_totals(WlStepCensusTotals *out) {
    *out = g_stepcensus.t;
}

void wl_stepcensus_reset(void) {
    WlStepCensus *const c = &g_stepcensus;
    uint32_t i;
    for (i = 0; i < c->t.code_pages; i++) {
        c->code_index[index_of(c->code[i].page)] = 0;
    }
    for (i = 0; i < c->t.data_pages; i++) {
        c->data_index[index_of(c->data[i].page)] = 0;
    }
    memset(c->code, 0, c->t.code_pages * sizeof(WlStepCodePage));
    memset(c->data, 0, c->t.data_pages * sizeof(WlStepDataPage));
    memset(&c->t, 0, sizeof c->t);
}
