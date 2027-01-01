// SPDX-License-Identifier: MIT
// The floating-point catcher's console half (fpcatch.h): the program and trace exceptions' entries
// and a thread's arming.
//
// libogc's general exception entry (PPCExcptEntryGeneral, tuxedo exception_asm.S) jumps to a handler
// of __ppc_excpt_table with translation on, external interrupts and the FP unit off and MSR[FE0,FE1]
// clear (PEM table 6-14), r11/r12 in SPRG0/SPRG1, CR in __ppc_excpt_buf+8 and SRR0/SRR1 in
// __ppc_excpt_buf+0/+4; r1 is the interrupted code's stack (xbox/runtime/dsi_wii.c's entry is the
// same).
//
// The program exception (0x700, PPC_EXCPT_UNDEF): not an IEEE floating-point enabled one (SRR1[11]
// clear: an illegal or privileged instruction, a trap) goes to the handler installed before (libogc's
// panic path) with the entry state rebuilt. An enabled one came from the interrupted thread's FP
// instruction, so the FP unit's registers are that thread's (libogc switches them lazily: the FP
// unavailable exception loads a thread's own before its first FP instruction runs): with MSR[FP] on for
// a moment, wl_fpcatch_fpscr_take reads the FPSCR and clears what the operation set (FEX back to 0),
// and VE and ZE are cleared. wl_fpcatch_wii_note records it (exception context: no FP; checked by
// xbox/tools/check_exception_path.py). The return is to the same instruction with MSR[SE] added: it runs
// again with the exceptions disabled and gives the result it always gave (PEM table 3-12, VE = 0).
//
// The trace exception (0xD00, PPC_EXCPT_TRACE) after it (Broadway manual 4.5.11 p175: SE traces each
// instruction once it completes; an instruction that takes an exception first, the FP unavailable one
// after a switch, is traced when it completes on its retry, PEM 6.4.11): the invalid-operation bits the
// retry set are cleared (and ZX with ZE), VE (and ZE) set again, and the thread goes on without SE. A
// trace with no retry pending (the count of retries in flight is 0) goes to the handler before.
//
// Registers by number: the assembler is not given -mregnames. MSR: FP 0x2000, FE0 0x800, SE 0x400,
// FE1 0x100 (tuxedo spr.h); SRR1[11] 0x00100000, SRR1[15] 0x00010000 (PEM table 6-14).
#include <stddef.h>
#include <stdint.h>

#include <tuxedo/ppc/exception.h>
#include <tuxedo/ppc/intrinsics.h>
#include <tuxedo/ppc/spr.h>

#include "wl/platform/fpcatch.h"

// The entries' state (one block over 8 bytes: never in the small-data section; the assembly's offsets)
typedef struct {
    volatile uint32_t steps;         // +0: retries in flight (a trace each)
    volatile uint32_t enables;       // +4: WL_FPCATCH_VE / WL_FPCATCH_ZE
    PPCExcptHandlerFn prev_program;  // +8
    PPCExcptHandlerFn prev_trace;    // +12
    volatile uint32_t traces;        // +16: traces taken for a retry
} WlFpcatchHw;
WlFpcatchHw g_fpcatch_hw;
_Static_assert(offsetof(WlFpcatchHw, enables) == 4 && offsetof(WlFpcatchHw, prev_program) == 8 &&
                   offsetof(WlFpcatchHw, prev_trace) == 12 && offsetof(WlFpcatchHw, traces) == 16,
               "the entries' offsets");

void wl_fpcatch_program_entry(void);
void wl_fpcatch_trace_entry(void);
void wl_fpcatch_wii_note(uint32_t fpscr, uint32_t pc, uint32_t srr1, uint32_t lr, uint32_t sp);

#define MEM1_BASE 0x80000000u
#define MEM1_END 0x81800000u
#define MEM2_BASE 0x90000000u
#define MEM2_END 0x94000000u

// (a stack word only inside the cached MEM1 and MEM2 ranges: a chain damaged by an overrun ends the
// walk instead of a fault in exception context, as backtrace_wii.c's)
static inline int stack_word(uint32_t address, uint32_t *value) {
    if ((address & 3u) != 0 || !((address >= MEM1_BASE && address < MEM1_END - 3u) ||
                                 (address >= MEM2_BASE && address < MEM2_END - 3u))) {
        return 0;
    }
    *value = *(const volatile uint32_t *)(uintptr_t)address;
    return 1;
}

// Exception context (the program entry): the link register and the return addresses up the frame
// chain from the interrupted r1 (each frame's back chain at +0, its caller's saved LR at +4 of the
// frame above), the running thread (SPRG2: tuxedo's current context), recorded.
void wl_fpcatch_wii_note(uint32_t fpscr, uint32_t pc, uint32_t srr1, uint32_t lr, uint32_t sp) {
    uint32_t chain[WL_FPCATCH_CHAIN];
    uint32_t n = 0, thread;
    chain[n++] = lr;
    uint32_t frame = sp, next = 0, ret = 0;
    while (n < WL_FPCATCH_CHAIN && stack_word(frame, &next) && next > frame && stack_word(next + 4u, &ret) &&
           ret != 0) {
        chain[n++] = ret;
        frame = next;
    }
    __asm__ volatile("mfsprg %0, 2" : "=r"(thread));
    wl_fpcatch_record(pc, fpscr, (srr1 & 0x00010000u) != 0u ? WL_FPCATCH_F_LATE : 0u, thread, chain, n);
}

__asm__(
    "    .section .text.wl_fpcatch_program_entry,\"ax\",@progbits\n"
    "    .globl wl_fpcatch_program_entry\n"
    "wl_fpcatch_program_entry:\n"
    "    lis     12, __ppc_excpt_buf@ha\n"
    "    addi    12, 12, __ppc_excpt_buf@l\n"
    "    lwz     12, 4(12)\n"                   // (SRR1)
    "    andis.  12, 12, 0x0010\n"             // SRR1[11]: an IEEE floating-point enabled exception
    "    bne     1f\n"
    "    lis     12, g_fpcatch_hw@ha\n"
    "    addi    12, 12, g_fpcatch_hw@l\n"
    "    lwz     12, 8(12)\n"                   // (the handler before)
    "    mtsrr0  12\n"
    "    mfmsr   12\n"
    "    mtsrr1  12\n"
    "    li      11, 7\n"
    "    cmpwi   11, 0\n"                      // (CR0 not eq: not nested, its own stack)
    "    rfi\n"
    "1:\n"
    "    addi    12, 1, -0x60\n"
    "    rlwinm  12, 12, 0, 0, 27\n"
    "    stw     1, 0(12)\n"
    "    stw     0, 0x10(12)\n"
    "    stw     3, 0x14+0*4(12)\n"
    "    stw     4, 0x14+1*4(12)\n"
    "    stw     5, 0x14+2*4(12)\n"
    "    stw     6, 0x14+3*4(12)\n"
    "    stw     7, 0x14+4*4(12)\n"
    "    stw     8, 0x14+5*4(12)\n"
    "    stw     9, 0x14+6*4(12)\n"
    "    stw     10, 0x14+7*4(12)\n"
    "    mflr    0\n"
    "    stw     0, 0x34(12)\n"
    "    mfctr   0\n"
    "    stw     0, 0x38(12)\n"
    "    mfxer   0\n"
    "    stw     0, 0x3c(12)\n"
    "    mr      1, 12\n"
    // the thread's FPSCR (its FP unit is the live one), read and cleared; VE and ZE off for the retry
    "    mfmsr   10\n"
    "    ori     9, 10, 0x2000\n"
    "    mtmsr   9\n"
    "    isync\n"
    "    bl      wl_fpcatch_fpscr_take\n"
    "    mtfsb0  24\n"
    "    mtfsb0  27\n"
    "    mtmsr   10\n"
    "    isync\n"
    "    lis     9, __ppc_excpt_buf@ha\n"
    "    addi    9, 9, __ppc_excpt_buf@l\n"
    "    lwz     4, 0(9)\n"                    // (SRR0: the excepting instruction)
    "    lwz     5, 4(9)\n"
    "    lwz     6, 0x34(1)\n"                 // (LR)
    "    lwz     7, 0(1)\n"                    // (the interrupted r1)
    "    bl      wl_fpcatch_wii_note\n"
    "    lis     9, g_fpcatch_hw@ha\n"
    "    addi    9, 9, g_fpcatch_hw@l\n"
    "    lwz     0, 0(9)\n"
    "    addi    0, 0, 1\n"
    "    stw     0, 0(9)\n"                    // (a retry in flight)
    "    lwz     0, 0x34(1)\n"
    "    mtlr    0\n"
    "    lwz     0, 0x38(1)\n"
    "    mtctr   0\n"
    "    lwz     0, 0x3c(1)\n"
    "    mtxer   0\n"
    "    lwz     0, 0x10(1)\n"
    "    lwz     3, 0x14+0*4(1)\n"
    "    lwz     4, 0x14+1*4(1)\n"
    "    lwz     5, 0x14+2*4(1)\n"
    "    lwz     6, 0x14+3*4(1)\n"
    "    lwz     7, 0x14+4*4(1)\n"
    "    lwz     8, 0x14+5*4(1)\n"
    "    lwz     9, 0x14+6*4(1)\n"
    "    lwz     10, 0x14+7*4(1)\n"
    "    lwz     1, 0(1)\n"
    "    lis     11, __ppc_excpt_buf@ha\n"
    "    addi    11, 11, __ppc_excpt_buf@l\n"
    "    lwz     12, 8(11)\n"
    "    mtcr    12\n"
    "    lwz     12, 0(11)\n"
    "    mtsrr0  12\n"
    "    lwz     12, 4(11)\n"
    "    ori     12, 12, 0x0400\n"             // (MSR[SE]: the retry traced)
    "    mtsrr1  12\n"
    "    mfsprg  11, 0\n"
    "    mfsprg  12, 1\n"
    "    rfi\n"
    "    .section .text.wl_fpcatch_trace_entry,\"ax\",@progbits\n"
    "    .globl wl_fpcatch_trace_entry\n"
    "wl_fpcatch_trace_entry:\n"
    "    lis     11, g_fpcatch_hw@ha\n"
    "    addi    11, 11, g_fpcatch_hw@l\n"
    "    lwz     12, 0(11)\n"
    "    cmpwi   12, 0\n"
    "    bne     1f\n"
    "    lwz     12, 12(11)\n"                 // (no retry in flight: the handler before)
    "    mtsrr0  12\n"
    "    mfmsr   12\n"
    "    mtsrr1  12\n"
    "    li      11, 13\n"
    "    cmpwi   11, 0\n"
    "    rfi\n"
    "1:\n"
    "    addi    12, 12, -1\n"
    "    stw     12, 0(11)\n"
    "    lwz     12, 16(11)\n"
    "    addi    12, 12, 1\n"
    "    stw     12, 16(11)\n"
    "    mfmsr   12\n"
    "    ori     12, 12, 0x2000\n"
    "    mtmsr   12\n"
    "    isync\n"
    // what the retry set (VXSNAN VXISI VXIDI VXZDZ VXIMZ VXVC, VXSOFT VXSQRT VXCVI) cleared before VE
    // is set, or FEX would be 1 again (PEM 3.3.6: FEX = the enabled exceptions' OR)
    "    mtfsb0  7\n"
    "    mtfsb0  8\n"
    "    mtfsb0  9\n"
    "    mtfsb0  10\n"
    "    mtfsb0  11\n"
    "    mtfsb0  12\n"
    "    mtfsb0  21\n"
    "    mtfsb0  22\n"
    "    mtfsb0  23\n"
    "    lwz     12, 4(11)\n"
    "    andi.   12, 12, 2\n"                  // (WL_FPCATCH_ZE)
    "    beq     2f\n"
    "    mtfsb0  5\n"
    "    mtfsb1  27\n"
    "2:\n"
    "    mtfsb1  24\n"
    "    mfmsr   12\n"
    "    rlwinm  12, 12, 0, 19, 17\n"          // (MSR[FP] off again)
    "    mtmsr   12\n"
    "    isync\n"
    "    lis     11, __ppc_excpt_buf@ha\n"
    "    addi    11, 11, __ppc_excpt_buf@l\n"
    "    lwz     12, 8(11)\n"
    "    mtcr    12\n"
    "    lwz     12, 0(11)\n"
    "    mtsrr0  12\n"
    "    lwz     12, 4(11)\n"
    "    rlwinm  12, 12, 0, 22, 20\n"          // (MSR[SE] off)
    "    mtsrr1  12\n"
    "    mfsprg  11, 0\n"
    "    mfsprg  12, 1\n"
    "    rfi\n"
    "    .previous\n");

WlResult wl_fpcatch_wii_install(uint32_t enables);
WlResult wl_fpcatch_wii_install(uint32_t enables) {
    g_fpcatch_hw.enables = enables;
    g_fpcatch_hw.prev_program = PPCExcptGetHandler(PPC_EXCPT_UNDEF);
    g_fpcatch_hw.prev_trace = PPCExcptGetHandler(PPC_EXCPT_TRACE);
    PPCExcptSetHandler(PPC_EXCPT_TRACE, wl_fpcatch_trace_entry);
    PPCExcptSetHandler(PPC_EXCPT_UNDEF, wl_fpcatch_program_entry);
    return WL_OK;
}

// The calling thread armed: the invalid-operation bits (and ZX) cleared first, so that setting VE (and
// ZE) leaves FEX 0, then the precise mode in its MSR (its context keeps it across switches: tuxedo
// saves and restores a thread's MSR whole but FP).
void wl_fpcatch_wii_arm(uint32_t enables);
void wl_fpcatch_wii_arm(uint32_t enables) {
    __asm__ volatile("mtfsb0 7\n\tmtfsb0 8\n\tmtfsb0 9\n\tmtfsb0 10\n\tmtfsb0 11\n\tmtfsb0 12\n\t"
                     "mtfsb0 21\n\tmtfsb0 22\n\tmtfsb0 23" ::: "memory");
    if ((enables & WL_FPCATCH_ZE) != 0u) {
        __asm__ volatile("mtfsb0 5\n\tmtfsb1 27" ::: "memory");
    }
    __asm__ volatile("mtfsb1 24" ::: "memory");
    uint32_t msr = PPCMfmsr();
    PPCMtmsr(msr | MSR_FE0 | MSR_FE1);
    __asm__ volatile("isync" ::: "memory");
}

void wl_fpcatch_wii_disarm(void);
void wl_fpcatch_wii_disarm(void) {
    uint32_t msr = PPCMfmsr();
    PPCMtmsr(msr & ~(uint32_t)(MSR_FE0 | MSR_FE1));
    __asm__ volatile("isync\n\tmtfsb0 24\n\tmtfsb0 27" ::: "memory");
}
