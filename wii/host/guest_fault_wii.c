// SPDX-License-Identifier: MIT
// A load or store of the program's own that lands in the guest's span outside the EE memory's mapped pages, done as
// the guest's access (runner_wii.h, PS2WII_RAM_PAGES: ps2wii_guest_fault_install).
//
// The window (guest_mem_wii.c) maps the guest's 32 MB (and a page) at 0x30010000 + g. Translated code that adds an
// address to the memory's place unchecked (a load by the stack or the global pointer) reaches 0x30010000 + g for any
// g: g in [0x02000000, 0x80000000) is segment 3 past the window's pages (no PTE) or segments 4..0xA (libogc's
// direct-store segments), g >= 0xFFFF0000 the 64 KB of segment 3 below the window; all of them fault (DSI), and no
// block translation covers them. (g from 0x02000000: page 8192 is mapped, so a fault with DAR in it is an access
// that runs into the next page.)
//
// The entry (exception context; libogc's general entry, tuxedo exception_asm.S: translation on, external interrupts
// and the FP unit off, MSR[RI] clear, r11/r12 in SPRG0/SPRG1, SRR0/SRR1/CR in __ppc_excpt_buf+0/+4/+8, r1 the
// interrupted code's stack; fpcatch_wii.c's notes) reads DAR and decides with r11, r12 and CR alone:
//  - not the guest's span, or a data address breakpoint's match (DSISR[9]: wl/platform/dabr.h; nothing here arms
//    it, and no other DSI handler is installed in this program): the handler that was installed before, with the
//    entry state rebuilt as libogc's general entry leaves it (r11 = the exception's number 3, CR0 not "eq": the
//    panic path takes its own stack), as fpcatch_wii.c and WiiLibs' xbox/runtime/dsi_wii.c pass theirs on: the
//    crash report (crash_wii.c) sees the fault as if this file did not exist.
//  - the guest's: WiiLibs' slow path (dsi_wii.c, wl_xb_dsi_slow_entry, proven on this console): every GPR, SRR0,
//    SRR1, CR, LR, CTR, XER, DAR and DSISR into a frame 0x2c0 bytes below r1 (Ps2WiiFaultFrame), then an rfi into a
//    trampoline with the interrupted MSR (interrupts as the thread had them, MSR[RI] set). The trampoline is the
//    faulting thread itself: f0-f31 saved as doubles (stfd) and as pairs of singles (psq_st, GQR0 = 0), the paired
//    singles' second halves that libogc's context switch keeps too; the FPSCR; ps2wii_guest_fault(frame) in C (the
//    program's small-data bases in r2/r13 for it); then interrupts off, WiiLibs' FP-owner rule (fpowner.h: MSR[FP]
//    on in a thread that does not own the unit is cleared so that the restores trap and take it), FPSCR, psq_l then
//    lfd for each FPR, the special registers, the GPRs, and an rfi to the frame's pc.
//  - an instruction ps2wii_guest_fault does not emulate: a log line (pc, instruction, DAR), its pc kept and marked
//    (g_ps2wii_fault.pass_pc): it runs again, faults again, and the entry gives that fault to the handler before,
//    with every register as the first time: the crash report.
//
// Registers by number: the assembler is not given -mregnames.
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <tuxedo/ppc/exception.h>

#include "host/runner_wii.h"

#if defined(PS2WII_RAM_PAGES)

#include "wl/platform/platform.h"

static const char *const kTag = "ps2wii";

// The entry's state (one block over 8 bytes: never in the small-data section; the assembly's offsets)
typedef struct {
    volatile uint32_t pass_pc;    // +0: a fault at this pc goes to the handler before (once)
    PPCExcptHandlerFn previous;   // +4
    volatile uint32_t faults;     // +8: guest faults done
    volatile uint32_t unknown;    // +12: guest faults not emulated
} Ps2WiiFaultHw;
Ps2WiiFaultHw g_ps2wii_fault;
_Static_assert(offsetof(Ps2WiiFaultHw, previous) == 4, "the entry's offsets");
_Static_assert(offsetof(Ps2WiiFaultFrame, gpr) == 0x010 && offsetof(Ps2WiiFaultFrame, pc) == 0x090 &&
                   offsetof(Ps2WiiFaultFrame, dsisr) == 0x0ac && offsetof(Ps2WiiFaultFrame, fpscr) == 0x0b0 &&
                   offsetof(Ps2WiiFaultFrame, fpr) == 0x0b8 && offsetof(Ps2WiiFaultFrame, ps) == 0x1b8 &&
                   sizeof(Ps2WiiFaultFrame) <= 0x2c0,
               "the trampoline's frame offsets");

static Ps2WiiGuestAccess g_access;
static int g_access_set;
static int g_installed;

void ps2wii_guest_fault_entry(void);

__asm__(
    "    .section .text.ps2wii_guest_fault_entry,\"ax\",@progbits\n"
    "    .globl ps2wii_guest_fault_entry\n"
    "ps2wii_guest_fault_entry:\n"
    "    mfdar   11\n"
    "    addis   11, 11, -0x3001\n"            // g = DAR - 0x30010000
    "    srwi    12, 11, 16\n"
    "    cmplwi  12, 0xFFFF\n"
    "    beq     1f\n"                         // g >= 0xFFFF0000: below the window
    "    addis   12, 11, -0x0200\n"
    "    srwi    12, 12, 25\n"
    "    cmplwi  12, 63\n"                     // g - 0x02000000 < 0x7E000000
    "    bge     2f\n"
    "1:\n"
    "    mfdsisr 12\n"
    "    andis.  12, 12, 0x0040\n"             // DSISR[9]: a data address breakpoint's match
    "    bne     2f\n"
    "    lis     12, g_ps2wii_fault@ha\n"
    "    lwz     12, g_ps2wii_fault@l(12)\n"   // (pass_pc)
    "    lis     11, __ppc_excpt_buf@ha\n"
    "    lwz     11, __ppc_excpt_buf@l(11)\n"  // (SRR0: the faulting instruction)
    "    cmplw   11, 12\n"
    "    bne     3f\n"
    "    li      11, 0\n"
    "    lis     12, g_ps2wii_fault@ha\n"
    "    stw     11, g_ps2wii_fault@l(12)\n"
    "2:\n"                                     // the handler before, the entry state as libogc's entry left it
    "    lis     12, g_ps2wii_fault@ha\n"
    "    addi    12, 12, g_ps2wii_fault@l\n"
    "    lwz     12, 4(12)\n"
    "    mtsrr0  12\n"
    "    mfmsr   12\n"
    "    mtsrr1  12\n"
    "    li      11, 3\n"
    "    cmpwi   11, 0\n"                      // (CR0 not eq: not nested, the panic path's own stack)
    "    rfi\n"
    "3:\n"                                     // the guest's: the frame, then the trampoline in the thread
    "    addi    12, 1, -0x2c0\n"
    "    rlwinm  12, 12, 0, 0, 27\n"
    "    stw     1, 0(12)\n"
    "    stw     0, 0x010+0*4(12)\n"
    "    stw     1, 0x010+1*4(12)\n"
    "    stmw    2, 0x010+2*4(12)\n"
    "    mfsprg  11, 0\n"
    "    stw     11, 0x010+11*4(12)\n"
    "    mfsprg  11, 1\n"
    "    stw     11, 0x010+12*4(12)\n"
    "    lis     11, __ppc_excpt_buf@ha\n"
    "    addi    11, 11, __ppc_excpt_buf@l\n"
    "    lwz     0, 0(11)\n"
    "    stw     0, 0x090(12)\n"
    "    lwz     0, 4(11)\n"
    "    stw     0, 0x094(12)\n"
    "    mtsrr1  0\n"                          // (the interrupted MSR: the trampoline runs as the thread did)
    "    lwz     0, 8(11)\n"
    "    stw     0, 0x098(12)\n"
    "    mflr    0\n"
    "    stw     0, 0x09c(12)\n"
    "    mfctr   0\n"
    "    stw     0, 0x0a0(12)\n"
    "    mfxer   0\n"
    "    stw     0, 0x0a4(12)\n"
    "    mfdar   0\n"
    "    stw     0, 0x0a8(12)\n"
    "    mfdsisr 0\n"
    "    stw     0, 0x0ac(12)\n"
    "    mr      1, 12\n"
    "    lis     11, ps2wii_guest_fault_trampoline@ha\n"
    "    addi    11, 11, ps2wii_guest_fault_trampoline@l\n"
    "    mtsrr0  11\n"
    "    rfi\n"
    "    .section .text.ps2wii_guest_fault_trampoline,\"ax\",@progbits\n"
    "ps2wii_guest_fault_trampoline:\n"
    "    stfd    0,  0x0b8+0*8(1)\n"
    "    stfd    1,  0x0b8+1*8(1)\n"
    "    stfd    2,  0x0b8+2*8(1)\n"
    "    stfd    3,  0x0b8+3*8(1)\n"
    "    stfd    4,  0x0b8+4*8(1)\n"
    "    stfd    5,  0x0b8+5*8(1)\n"
    "    stfd    6,  0x0b8+6*8(1)\n"
    "    stfd    7,  0x0b8+7*8(1)\n"
    "    stfd    8,  0x0b8+8*8(1)\n"
    "    stfd    9,  0x0b8+9*8(1)\n"
    "    stfd    10, 0x0b8+10*8(1)\n"
    "    stfd    11, 0x0b8+11*8(1)\n"
    "    stfd    12, 0x0b8+12*8(1)\n"
    "    stfd    13, 0x0b8+13*8(1)\n"
    "    stfd    14, 0x0b8+14*8(1)\n"
    "    stfd    15, 0x0b8+15*8(1)\n"
    "    stfd    16, 0x0b8+16*8(1)\n"
    "    stfd    17, 0x0b8+17*8(1)\n"
    "    stfd    18, 0x0b8+18*8(1)\n"
    "    stfd    19, 0x0b8+19*8(1)\n"
    "    stfd    20, 0x0b8+20*8(1)\n"
    "    stfd    21, 0x0b8+21*8(1)\n"
    "    stfd    22, 0x0b8+22*8(1)\n"
    "    stfd    23, 0x0b8+23*8(1)\n"
    "    stfd    24, 0x0b8+24*8(1)\n"
    "    stfd    25, 0x0b8+25*8(1)\n"
    "    stfd    26, 0x0b8+26*8(1)\n"
    "    stfd    27, 0x0b8+27*8(1)\n"
    "    stfd    28, 0x0b8+28*8(1)\n"
    "    stfd    29, 0x0b8+29*8(1)\n"
    "    stfd    30, 0x0b8+30*8(1)\n"
    "    stfd    31, 0x0b8+31*8(1)\n"
    "    psq_st  0, 0x1b8+0*8(1), 0, 0\n"
    "    psq_st  1, 0x1b8+1*8(1), 0, 0\n"
    "    psq_st  2, 0x1b8+2*8(1), 0, 0\n"
    "    psq_st  3, 0x1b8+3*8(1), 0, 0\n"
    "    psq_st  4, 0x1b8+4*8(1), 0, 0\n"
    "    psq_st  5, 0x1b8+5*8(1), 0, 0\n"
    "    psq_st  6, 0x1b8+6*8(1), 0, 0\n"
    "    psq_st  7, 0x1b8+7*8(1), 0, 0\n"
    "    psq_st  8, 0x1b8+8*8(1), 0, 0\n"
    "    psq_st  9, 0x1b8+9*8(1), 0, 0\n"
    "    psq_st  10, 0x1b8+10*8(1), 0, 0\n"
    "    psq_st  11, 0x1b8+11*8(1), 0, 0\n"
    "    psq_st  12, 0x1b8+12*8(1), 0, 0\n"
    "    psq_st  13, 0x1b8+13*8(1), 0, 0\n"
    "    psq_st  14, 0x1b8+14*8(1), 0, 0\n"
    "    psq_st  15, 0x1b8+15*8(1), 0, 0\n"
    "    psq_st  16, 0x1b8+16*8(1), 0, 0\n"
    "    psq_st  17, 0x1b8+17*8(1), 0, 0\n"
    "    psq_st  18, 0x1b8+18*8(1), 0, 0\n"
    "    psq_st  19, 0x1b8+19*8(1), 0, 0\n"
    "    psq_st  20, 0x1b8+20*8(1), 0, 0\n"
    "    psq_st  21, 0x1b8+21*8(1), 0, 0\n"
    "    psq_st  22, 0x1b8+22*8(1), 0, 0\n"
    "    psq_st  23, 0x1b8+23*8(1), 0, 0\n"
    "    psq_st  24, 0x1b8+24*8(1), 0, 0\n"
    "    psq_st  25, 0x1b8+25*8(1), 0, 0\n"
    "    psq_st  26, 0x1b8+26*8(1), 0, 0\n"
    "    psq_st  27, 0x1b8+27*8(1), 0, 0\n"
    "    psq_st  28, 0x1b8+28*8(1), 0, 0\n"
    "    psq_st  29, 0x1b8+29*8(1), 0, 0\n"
    "    psq_st  30, 0x1b8+30*8(1), 0, 0\n"
    "    psq_st  31, 0x1b8+31*8(1), 0, 0\n"
    "    mffs    0\n"
    "    stfd    0,  0x0b0(1)\n"
    "    lis     2, _SDA2_BASE_@ha\n"
    "    addi    2, 2, _SDA2_BASE_@l\n"
    "    lis     13, _SDA_BASE_@ha\n"
    "    addi    13, 13, _SDA_BASE_@l\n"
    "    addi    3, 1, 0\n"
    "    stwu    1, -16(1)\n"
    "    bl      ps2wii_guest_fault\n"
    "    addi    1, 1, 16\n"
    "    mfmsr   3\n"
    "    rlwinm  3, 3, 0, 17, 15\n"            // (MSR[EE] off)
    "    mtmsr   3\n"
    "    isync\n"
    // (WiiLibs' dsi_wii.c: the mfmsr ran with interrupts on, so the FP unit may have gone to another thread whose
    // return turned MSR[FP] off, which the mtmsr wrote back on; FP on in a thread that is not the owner, SPRG3 !=
    // SPRG2, is cleared, and the restores below trap and make this thread the owner. Counted; fpowner.h.)
    "    andi.   4, 3, 0x2000\n"
    "    beq     7f\n"
    "    mfsprg  4, 3\n"
    "    mfsprg  5, 2\n"
    "    cmplw   4, 5\n"
    "    beq     7f\n"
    "    lis     4, wl_fpowner_stale_dsi@ha\n"
    "    lwz     5, wl_fpowner_stale_dsi@l(4)\n"
    "    addi    5, 5, 1\n"
    "    stw     5, wl_fpowner_stale_dsi@l(4)\n"
    "    lis     4, wl_fpowner_msr_old@ha\n"
    "    lwz     4, wl_fpowner_msr_old@l(4)\n"
    "    cmpwi   4, 0\n"
    "    bne     7f\n"
    "    rlwinm  3, 3, 0, 19, 17\n"
    "    mtmsr   3\n"
    "    isync\n"
    "7:\n"
    "    lfd     0,  0x0b0(1)\n"
    "    mtfsf   0xff, 0\n"
    "    psq_l   0, 0x1b8+0*8(1), 0, 0\n"
    "    lfd     0, 0x0b8+0*8(1)\n"
    "    psq_l   1, 0x1b8+1*8(1), 0, 0\n"
    "    lfd     1, 0x0b8+1*8(1)\n"
    "    psq_l   2, 0x1b8+2*8(1), 0, 0\n"
    "    lfd     2, 0x0b8+2*8(1)\n"
    "    psq_l   3, 0x1b8+3*8(1), 0, 0\n"
    "    lfd     3, 0x0b8+3*8(1)\n"
    "    psq_l   4, 0x1b8+4*8(1), 0, 0\n"
    "    lfd     4, 0x0b8+4*8(1)\n"
    "    psq_l   5, 0x1b8+5*8(1), 0, 0\n"
    "    lfd     5, 0x0b8+5*8(1)\n"
    "    psq_l   6, 0x1b8+6*8(1), 0, 0\n"
    "    lfd     6, 0x0b8+6*8(1)\n"
    "    psq_l   7, 0x1b8+7*8(1), 0, 0\n"
    "    lfd     7, 0x0b8+7*8(1)\n"
    "    psq_l   8, 0x1b8+8*8(1), 0, 0\n"
    "    lfd     8, 0x0b8+8*8(1)\n"
    "    psq_l   9, 0x1b8+9*8(1), 0, 0\n"
    "    lfd     9, 0x0b8+9*8(1)\n"
    "    psq_l   10, 0x1b8+10*8(1), 0, 0\n"
    "    lfd     10, 0x0b8+10*8(1)\n"
    "    psq_l   11, 0x1b8+11*8(1), 0, 0\n"
    "    lfd     11, 0x0b8+11*8(1)\n"
    "    psq_l   12, 0x1b8+12*8(1), 0, 0\n"
    "    lfd     12, 0x0b8+12*8(1)\n"
    "    psq_l   13, 0x1b8+13*8(1), 0, 0\n"
    "    lfd     13, 0x0b8+13*8(1)\n"
    "    psq_l   14, 0x1b8+14*8(1), 0, 0\n"
    "    lfd     14, 0x0b8+14*8(1)\n"
    "    psq_l   15, 0x1b8+15*8(1), 0, 0\n"
    "    lfd     15, 0x0b8+15*8(1)\n"
    "    psq_l   16, 0x1b8+16*8(1), 0, 0\n"
    "    lfd     16, 0x0b8+16*8(1)\n"
    "    psq_l   17, 0x1b8+17*8(1), 0, 0\n"
    "    lfd     17, 0x0b8+17*8(1)\n"
    "    psq_l   18, 0x1b8+18*8(1), 0, 0\n"
    "    lfd     18, 0x0b8+18*8(1)\n"
    "    psq_l   19, 0x1b8+19*8(1), 0, 0\n"
    "    lfd     19, 0x0b8+19*8(1)\n"
    "    psq_l   20, 0x1b8+20*8(1), 0, 0\n"
    "    lfd     20, 0x0b8+20*8(1)\n"
    "    psq_l   21, 0x1b8+21*8(1), 0, 0\n"
    "    lfd     21, 0x0b8+21*8(1)\n"
    "    psq_l   22, 0x1b8+22*8(1), 0, 0\n"
    "    lfd     22, 0x0b8+22*8(1)\n"
    "    psq_l   23, 0x1b8+23*8(1), 0, 0\n"
    "    lfd     23, 0x0b8+23*8(1)\n"
    "    psq_l   24, 0x1b8+24*8(1), 0, 0\n"
    "    lfd     24, 0x0b8+24*8(1)\n"
    "    psq_l   25, 0x1b8+25*8(1), 0, 0\n"
    "    lfd     25, 0x0b8+25*8(1)\n"
    "    psq_l   26, 0x1b8+26*8(1), 0, 0\n"
    "    lfd     26, 0x0b8+26*8(1)\n"
    "    psq_l   27, 0x1b8+27*8(1), 0, 0\n"
    "    lfd     27, 0x0b8+27*8(1)\n"
    "    psq_l   28, 0x1b8+28*8(1), 0, 0\n"
    "    lfd     28, 0x0b8+28*8(1)\n"
    "    psq_l   29, 0x1b8+29*8(1), 0, 0\n"
    "    lfd     29, 0x0b8+29*8(1)\n"
    "    psq_l   30, 0x1b8+30*8(1), 0, 0\n"
    "    lfd     30, 0x0b8+30*8(1)\n"
    "    psq_l   31, 0x1b8+31*8(1), 0, 0\n"
    "    lfd     31, 0x0b8+31*8(1)\n"
    "    lwz     0, 0x090(1)\n"
    "    mtsrr0  0\n"
    "    lwz     0, 0x094(1)\n"
    "    mtsrr1  0\n"
    "    lwz     0, 0x098(1)\n"
    "    mtcr    0\n"
    "    lwz     0, 0x09c(1)\n"
    "    mtlr    0\n"
    "    lwz     0, 0x0a0(1)\n"
    "    mtctr   0\n"
    "    lwz     0, 0x0a4(1)\n"
    "    mtxer   0\n"
    "    lwz     0, 0x010+0*4(1)\n"
    "    lmw     2, 0x010+2*4(1)\n"
    "    lwz     1, 0x010+1*4(1)\n"
    "    rfi\n"
    "    .previous\n");

void ps2wii_guest_fault_install(void) {
    if (g_installed) {
        return;
    }
    g_ps2wii_fault.previous = PPCExcptGetHandler(PPC_EXCPT_DSI);
    __asm__ volatile("sync" ::: "memory");
    PPCExcptSetHandler(PPC_EXCPT_DSI, ps2wii_guest_fault_entry);
    g_installed = 1;
}

void ps2wii_guest_fault_callbacks(const Ps2WiiGuestAccess *access) {
    if (access == NULL) {
        g_access_set = 0;
        return;
    }
    g_access = *access;
    g_access_set = g_access.ld8 && g_access.ld16 && g_access.ld32 && g_access.ld64 && g_access.st8 &&
                   g_access.st16 && g_access.st32 && g_access.st64;
}

uint32_t ps2wii_guest_fault_count(void) {
    return g_ps2wii_fault.faults;
}

// ---- The instruction ---------------------------------------------------------------------------------------------

enum {
    K_NONE,
    K_LOAD,   // width 1, 2, 4 into rt (F_SIGN: lha; F_REV: the byte-reversed forms)
    K_STORE,  // width 1, 2, 4 of rt
    K_LFS,
    K_LFD,
    K_STFS,
    K_STFD,
    K_STFIW,
    K_LMW,
    K_STMW,
};
#define F_UPDATE 1u
#define F_SIGN 2u
#define F_REV 4u

typedef struct {
    uint8_t kind, width, flags;
} Form;

// D-form, primary opcodes 32..55 (PEM chapter 8)
static const Form k_dform[24] = {
    {K_LOAD, 4, 0},  {K_LOAD, 4, F_UPDATE},  {K_LOAD, 1, 0},  {K_LOAD, 1, F_UPDATE},    // lwz lwzu lbz lbzu
    {K_STORE, 4, 0}, {K_STORE, 4, F_UPDATE}, {K_STORE, 1, 0}, {K_STORE, 1, F_UPDATE},   // stw stwu stb stbu
    {K_LOAD, 2, 0},  {K_LOAD, 2, F_UPDATE},  {K_LOAD, 2, F_SIGN}, {K_LOAD, 2, F_SIGN | F_UPDATE},  // lhz lhzu lha lhau
    {K_STORE, 2, 0}, {K_STORE, 2, F_UPDATE}, {K_LMW, 4, 0},   {K_STMW, 4, 0},           // sth sthu lmw stmw
    {K_LFS, 4, 0},   {K_LFS, 4, F_UPDATE},   {K_LFD, 8, 0},   {K_LFD, 8, F_UPDATE},     // lfs lfsu lfd lfdu
    {K_STFS, 4, 0},  {K_STFS, 4, F_UPDATE},  {K_STFD, 8, 0},  {K_STFD, 8, F_UPDATE},    // stfs stfsu stfd stfdu
};

// X-form, primary opcode 31, by extended opcode
static Form xform(uint32_t xo) {
    switch (xo) {
    case 23: return (Form){K_LOAD, 4, 0};                     // lwzx
    case 55: return (Form){K_LOAD, 4, F_UPDATE};              // lwzux
    case 87: return (Form){K_LOAD, 1, 0};                     // lbzx
    case 119: return (Form){K_LOAD, 1, F_UPDATE};             // lbzux
    case 279: return (Form){K_LOAD, 2, 0};                    // lhzx
    case 311: return (Form){K_LOAD, 2, F_UPDATE};             // lhzux
    case 343: return (Form){K_LOAD, 2, F_SIGN};               // lhax
    case 375: return (Form){K_LOAD, 2, F_SIGN | F_UPDATE};    // lhaux
    case 534: return (Form){K_LOAD, 4, F_REV};                // lwbrx
    case 790: return (Form){K_LOAD, 2, F_REV};                // lhbrx
    case 151: return (Form){K_STORE, 4, 0};                   // stwx
    case 183: return (Form){K_STORE, 4, F_UPDATE};            // stwux
    case 215: return (Form){K_STORE, 1, 0};                   // stbx
    case 247: return (Form){K_STORE, 1, F_UPDATE};            // stbux
    case 407: return (Form){K_STORE, 2, 0};                   // sthx
    case 439: return (Form){K_STORE, 2, F_UPDATE};            // sthux
    case 662: return (Form){K_STORE, 4, F_REV};               // stwbrx
    case 918: return (Form){K_STORE, 2, F_REV};               // sthbrx
    case 535: return (Form){K_LFS, 4, 0};                     // lfsx
    case 567: return (Form){K_LFS, 4, F_UPDATE};              // lfsux
    case 599: return (Form){K_LFD, 8, 0};                     // lfdx
    case 631: return (Form){K_LFD, 8, F_UPDATE};              // lfdux
    case 663: return (Form){K_STFS, 4, 0};                    // stfsx
    case 695: return (Form){K_STFS, 4, F_UPDATE};             // stfsux
    case 727: return (Form){K_STFD, 8, 0};                    // stfdx
    case 759: return (Form){K_STFD, 8, F_UPDATE};             // stfdux
    case 983: return (Form){K_STFIW, 4, 0};                   // stfiwx
    default: return (Form){K_NONE, 0, 0};
    }
}

// A single's bits as the double lfs makes of them (PEM 3.3.6.1, "Floating-Point Load Instructions": no rounding, no
// exception; a signalling NaN stays one; a denormal normalised)
static uint64_t single_to_double(uint32_t w) {
    const uint64_t sign = (uint64_t)(w >> 31) << 63;
    const uint32_t exp = (w >> 23) & 0xFFu;
    uint32_t frac = w & 0x7FFFFFu;
    if (exp == 0xFFu) {
        return sign | (0x7FFull << 52) | ((uint64_t)frac << 29);
    }
    if (exp != 0) {
        return sign | ((uint64_t)(exp - 127u + 1023u) << 52) | ((uint64_t)frac << 29);
    }
    if (frac == 0) {
        return sign;
    }
    int e = -126;
    while ((frac & 0x800000u) == 0) {
        frac <<= 1;
        e--;
    }
    return sign | ((uint64_t)(uint32_t)(e + 1023) << 52) | ((uint64_t)(frac & 0x7FFFFFu) << 29);
}

// A double's bits as stfs stores them (PEM 3.3.6.2, "Floating-Point Store Instructions": bits selected, a value
// below the single's range denormalised; no rounding)
static uint32_t double_to_single(uint64_t d) {
    const uint32_t exp = (uint32_t)(d >> 52) & 0x7FFu;
    if (exp > 896u || (d & 0x7FFFFFFFFFFFFFFFull) == 0) {
        return (uint32_t)((d >> 62) << 30) | (uint32_t)((d >> 29) & 0x3FFFFFFFu);
    }
    uint64_t frac = (1ull << 52) | (d & ((1ull << 52) - 1u));
    int e = (int)exp - 1023;
    while (e < -126) {
        frac >>= 1;
        e++;
    }
    return (uint32_t)((d >> 63) << 31) | (uint32_t)((frac >> 29) & 0x7FFFFFu);
}

static inline uint16_t swap16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }
static inline uint32_t swap32(uint32_t v) { return __builtin_bswap32(v); }
static inline uint64_t swap64(uint64_t v) { return __builtin_bswap64(v); }

void ps2wii_guest_fault(Ps2WiiFaultFrame *f) {
    const uint32_t pc = f->pc;
    const uint32_t w = *(const volatile uint32_t *)(uintptr_t)pc;  // (the program's code: under a block translation)
    const uint32_t op = w >> 26, rt = (w >> 21) & 31u, ra = (w >> 16) & 31u, rb = (w >> 11) & 31u;
    Form form = {K_NONE, 0, 0};
    uint32_t ea = ra ? f->gpr[ra] : 0u;
    if (op >= 32u && op <= 55u) {
        form = k_dform[op - 32u];
        ea += (uint32_t)(int32_t)(int16_t)(w & 0xFFFFu);
    } else if (op == 31u) {
        form = xform((w >> 1) & 0x3FFu);
        ea += f->gpr[rb];
    }
    // (the invalid forms, PEM: an update with rA = 0, a load's update into its own target, lmw over its base)
    if ((form.flags & F_UPDATE) != 0 &&
        (ra == 0 || (form.kind == K_LOAD && ra == rt))) {
        form.kind = K_NONE;
    }
    if (form.kind == K_LMW && ra >= rt) {
        form.kind = K_NONE;
    }
    if (form.kind == K_NONE || !g_access_set) {
        g_ps2wii_fault.unknown++;
        WL_LOG_E(kTag, "guest fault: pc %08x instruction %08x DAR %08x DSISR %08x: %s; the fault goes on to the crash report",
                 (unsigned)pc, (unsigned)w, (unsigned)f->dar, (unsigned)f->dsisr,
                 form.kind == K_NONE ? "not a load or store this handler does" : "no accesses set");
        g_ps2wii_fault.pass_pc = pc;  // (it runs again and faults again: the handler before takes it)
        return;
    }
    const uint32_t g = ea - (uint32_t)PS2WII_EE_RAM_AT;
    const Ps2WiiGuestAccess *const a = &g_access;
    switch (form.kind) {
    case K_LOAD: {
        uint32_t v;
        if (form.width == 1u) {
            v = a->ld8(g);
        } else if (form.width == 2u) {
            const uint16_t h = a->ld16(g);
            v = (form.flags & F_REV) ? h : swap16(h);
            if (form.flags & F_SIGN) {
                v = (uint32_t)(int32_t)(int16_t)v;
            }
        } else {
            const uint32_t x = a->ld32(g);
            v = (form.flags & F_REV) ? x : swap32(x);
        }
        f->gpr[rt] = v;
        break;
    }
    case K_STORE: {
        const uint32_t s = f->gpr[rt];
        if (form.width == 1u) {
            a->st8(g, (uint8_t)s);
        } else if (form.width == 2u) {
            a->st16(g, (form.flags & F_REV) ? (uint16_t)s : swap16((uint16_t)s));
        } else {
            a->st32(g, (form.flags & F_REV) ? s : swap32(s));
        }
        break;
    }
    case K_LFS: {
        // (both halves, as the Broadway's lfs: ps0 = ps1 = the single)
        const uint32_t bits = swap32(a->ld32(g));
        f->fpr[rt] = single_to_double(bits);
        f->ps[rt][0] = bits;
        f->ps[rt][1] = bits;
        break;
    }
    case K_LFD:
        f->fpr[rt] = swap64(a->ld64(g));  // (ps1 as it was)
        break;
    case K_STFS:
        a->st32(g, swap32(double_to_single(f->fpr[rt])));
        break;
    case K_STFD:
        a->st64(g, swap64(f->fpr[rt]));
        break;
    case K_STFIW:
        a->st32(g, swap32((uint32_t)f->fpr[rt]));
        break;
    case K_LMW:
        for (uint32_t r = rt; r < 32u; r++) {
            f->gpr[r] = swap32(a->ld32(g + (r - rt) * 4u));
        }
        break;
    case K_STMW:
        for (uint32_t r = rt; r < 32u; r++) {
            a->st32(g + (r - rt) * 4u, swap32(f->gpr[r]));
        }
        break;
    default:
        break;
    }
    if (form.flags & F_UPDATE) {
        f->gpr[ra] = ea;
    }
    g_ps2wii_fault.faults++;
    f->pc = pc + 4u;
}

// ---- The self-test (--fault-test) --------------------------------------------------------------------------------
//
// The probe (assembly): every GPR but r1, CR, XER, CTR and five FPRs (f1, f5, f6, f14, f31: both halves) loaded from
// an FtState, a stub of one instruction entered with blr (LR = the stub), its result stored back. A stub is the
// instruction, a branch back and a trap: resumed anywhere but the next instruction, it crashes or never comes back.
// Each case runs twice: against the guest's span (the instruction faults, the test callbacks do the access on a
// 256-byte array standing for guest 0x10000000..0x100000FF) and against a plain array in MEM1 with the same bytes
// (the processor's own result): registers and bytes must agree, and the faulting run's sentinels must be intact.

typedef struct {
    uint32_t gpr_in[32];        // 0x000
    uint32_t gpr_out[32];       // 0x080
    uint32_t cr_in, xer_in, ctr_in, pad;        // 0x100
    uint32_t cr_out, xer_out, ctr_out, lr_out;  // 0x110
    uint64_t f_in[5];           // 0x120 f1 f5 f6 f14 f31
    uint32_t ps_in[5][2];       // 0x148
    uint64_t f_out[5];          // 0x170
    uint32_t ps_out[5][2];      // 0x198
} FtState;
_Static_assert(offsetof(FtState, gpr_out) == 0x80 && offsetof(FtState, cr_in) == 0x100 &&
                   offsetof(FtState, cr_out) == 0x110 && offsetof(FtState, f_in) == 0x120 &&
                   offsetof(FtState, ps_in) == 0x148 && offsetof(FtState, f_out) == 0x170 &&
                   offsetof(FtState, ps_out) == 0x198,
               "the probe's offsets");

void ps2wii_ft_probe(FtState *s, const void *stub);

__asm__(
    "    .section .text.ps2wii_ft_probe,\"ax\",@progbits\n"
    "    .globl ps2wii_ft_probe\n"
    "ps2wii_ft_probe:\n"
    "    mflr    0\n"
    "    stwu    1, -128(1)\n"
    "    stw     0, 132(1)\n"
    "    stmw    13, 20(1)\n"
    "    stw     2, 96(1)\n"
    "    mfcr    0\n"
    "    stw     0, 100(1)\n"
    "    stw     3, 8(1)\n"
    "    mtlr    4\n"
    "    lwz     0, 0x100(3)\n"
    "    mtcr    0\n"
    "    lwz     0, 0x104(3)\n"
    "    mtxer   0\n"
    "    lwz     0, 0x108(3)\n"
    "    mtctr   0\n"
    "    psq_l   1, 0x148(3), 0, 0\n"
    "    lfd     1, 0x120(3)\n"
    "    psq_l   5, 0x150(3), 0, 0\n"
    "    lfd     5, 0x128(3)\n"
    "    psq_l   6, 0x158(3), 0, 0\n"
    "    lfd     6, 0x130(3)\n"
    "    psq_l   14, 0x160(3), 0, 0\n"
    "    lfd     14, 0x138(3)\n"
    "    psq_l   31, 0x168(3), 0, 0\n"
    "    lfd     31, 0x140(3)\n"
    "    lwz     0, 0(3)\n"
    "    lwz     2, 8(3)\n"
    "    lmw     4, 16(3)\n"
    "    lwz     3, 12(3)\n"
    "    blr\n"
    "    .globl ps2wii_ft_after\n"
    "ps2wii_ft_after:\n"
    "    stw     3, 12(1)\n"
    "    lwz     3, 8(1)\n"
    "    stw     0, 0x80(3)\n"
    "    stw     1, 0x84(3)\n"
    "    stw     2, 0x88(3)\n"
    "    stmw    4, 0x90(3)\n"
    "    lwz     4, 12(1)\n"
    "    stw     4, 0x8c(3)\n"
    "    mfcr    4\n"
    "    stw     4, 0x110(3)\n"
    "    mfxer   4\n"
    "    stw     4, 0x114(3)\n"
    "    mfctr   4\n"
    "    stw     4, 0x118(3)\n"
    "    mflr    4\n"
    "    stw     4, 0x11c(3)\n"
    "    stfd    1, 0x170(3)\n"
    "    psq_st  1, 0x198(3), 0, 0\n"
    "    stfd    5, 0x178(3)\n"
    "    psq_st  5, 0x1a0(3), 0, 0\n"
    "    stfd    6, 0x180(3)\n"
    "    psq_st  6, 0x1a8(3), 0, 0\n"
    "    stfd    14, 0x188(3)\n"
    "    psq_st  14, 0x1b0(3), 0, 0\n"
    "    stfd    31, 0x190(3)\n"
    "    psq_st  31, 0x1b8(3), 0, 0\n"
    "    lwz     0, 100(1)\n"
    "    mtcr    0\n"
    "    lwz     2, 96(1)\n"
    "    lmw     13, 20(1)\n"
    "    lwz     0, 132(1)\n"
    "    mtlr    0\n"
    "    addi    1, 1, 128\n"
    "    blr\n"
    "    .previous\n");

// The cases: base r7, index r8 = 0x10, a GPR's value in or out r5 (lmw/stmw r29-r31), an FPR's f5 (loads) or f6
// (stores). X(name, instruction, bytes a call, offset of the first access from r7, calls, flags)
#define T_LOAD 1u    // r5 the result
#define T_UPD 2u     // r7 = the address
#define T_FLOAD 4u   // f5 the result
#define T_MULTI 8u   // r29-r31 the result
#define FT_CASES(X)                                       \
    X(lbz, "lbz 5,3(7)", 1, 3, 1, T_LOAD)                 \
    X(lbzu, "lbzu 5,3(7)", 1, 3, 1, T_LOAD | T_UPD)       \
    X(lbzx, "lbzx 5,7,8", 1, 16, 1, T_LOAD)               \
    X(lbzux, "lbzux 5,7,8", 1, 16, 1, T_LOAD | T_UPD)     \
    X(lhz, "lhz 5,6(7)", 2, 6, 1, T_LOAD)                 \
    X(lhz_odd, "lhz 5,7(7)", 2, 7, 1, T_LOAD)             \
    X(lhzu, "lhzu 5,6(7)", 2, 6, 1, T_LOAD | T_UPD)       \
    X(lhzx, "lhzx 5,7,8", 2, 16, 1, T_LOAD)               \
    X(lhzux, "lhzux 5,7,8", 2, 16, 1, T_LOAD | T_UPD)     \
    X(lha, "lha 5,6(7)", 2, 6, 1, T_LOAD)                 \
    X(lhau, "lhau 5,6(7)", 2, 6, 1, T_LOAD | T_UPD)       \
    X(lhax, "lhax 5,7,8", 2, 16, 1, T_LOAD)               \
    X(lhaux, "lhaux 5,7,8", 2, 16, 1, T_LOAD | T_UPD)     \
    X(lhbrx, "lhbrx 5,7,8", 2, 16, 1, T_LOAD)             \
    X(lwz, "lwz 5,8(7)", 4, 8, 1, T_LOAD)                 \
    X(lwz_neg, "lwz 5,-4(7)", 4, -4, 1, T_LOAD)           \
    X(lwz_odd, "lwz 5,9(7)", 4, 9, 1, T_LOAD)             \
    X(lwzu, "lwzu 5,8(7)", 4, 8, 1, T_LOAD | T_UPD)       \
    X(lwzx, "lwzx 5,7,8", 4, 16, 1, T_LOAD)               \
    X(lwzux, "lwzux 5,7,8", 4, 16, 1, T_LOAD | T_UPD)     \
    X(lwbrx, "lwbrx 5,7,8", 4, 16, 1, T_LOAD)             \
    X(stb, "stb 5,3(7)", 1, 3, 1, 0)                      \
    X(stbu, "stbu 5,3(7)", 1, 3, 1, T_UPD)                \
    X(stbx, "stbx 5,7,8", 1, 16, 1, 0)                    \
    X(stbux, "stbux 5,7,8", 1, 16, 1, T_UPD)              \
    X(sth, "sth 5,6(7)", 2, 6, 1, 0)                      \
    X(sthu, "sthu 5,6(7)", 2, 6, 1, T_UPD)                \
    X(sthx, "sthx 5,7,8", 2, 16, 1, 0)                    \
    X(sthux, "sthux 5,7,8", 2, 16, 1, T_UPD)              \
    X(sthbrx, "sthbrx 5,7,8", 2, 16, 1, 0)                \
    X(stw, "stw 5,8(7)", 4, 8, 1, 0)                      \
    X(stw_odd, "stw 5,9(7)", 4, 9, 1, 0)                  \
    X(stwu, "stwu 5,8(7)", 4, 8, 1, T_UPD)                \
    X(stwx, "stwx 5,7,8", 4, 16, 1, 0)                    \
    X(stwux, "stwux 5,7,8", 4, 16, 1, T_UPD)              \
    X(stwbrx, "stwbrx 5,7,8", 4, 16, 1, 0)                \
    X(lfs, "lfs 5,8(7)", 4, 8, 1, T_FLOAD)                \
    X(lfsu, "lfsu 5,8(7)", 4, 8, 1, T_FLOAD | T_UPD)      \
    X(lfsx, "lfsx 5,7,8", 4, 16, 1, T_FLOAD)              \
    X(lfsux, "lfsux 5,7,8", 4, 16, 1, T_FLOAD | T_UPD)    \
    X(lfd, "lfd 5,8(7)", 8, 8, 1, T_FLOAD)                \
    X(lfdu, "lfdu 5,8(7)", 8, 8, 1, T_FLOAD | T_UPD)      \
    X(lfdx, "lfdx 5,7,8", 8, 16, 1, T_FLOAD)              \
    X(lfdux, "lfdux 5,7,8", 8, 16, 1, T_FLOAD | T_UPD)    \
    X(stfs, "stfs 6,8(7)", 4, 8, 1, 0)                    \
    X(stfsu, "stfsu 6,8(7)", 4, 8, 1, T_UPD)              \
    X(stfsx, "stfsx 6,7,8", 4, 16, 1, 0)                  \
    X(stfsux, "stfsux 6,7,8", 4, 16, 1, T_UPD)            \
    X(stfd, "stfd 6,8(7)", 8, 8, 1, 0)                    \
    X(stfdu, "stfdu 6,8(7)", 8, 8, 1, T_UPD)              \
    X(stfdx, "stfdx 6,7,8", 8, 16, 1, 0)                  \
    X(stfdux, "stfdux 6,7,8", 8, 16, 1, T_UPD)            \
    X(stfiwx, "stfiwx 6,7,8", 4, 16, 1, 0)                \
    X(lmw, "lmw 29,4(7)", 4, 4, 3, T_MULTI)               \
    X(stmw, "stmw 29,4(7)", 4, 4, 3, 0)

#define FT_ASM(name, text, w, off, n, fl) \
    "    .globl ps2wii_ft_s_" #name "\nps2wii_ft_s_" #name ":\n    " text "\n    b ps2wii_ft_after\n    trap\n"
#define FT_DECL(name, text, w, off, n, fl) extern const uint32_t ps2wii_ft_s_##name[];

__asm__("    .section .text.ps2wii_ft_stubs,\"ax\",@progbits\n" FT_CASES(FT_ASM)
        // (a thousand round trips: a load and a store a time, r9 the count)
        "    .globl ps2wii_ft_s_loop\n"
        "ps2wii_ft_s_loop:\n"
        "1:\n"
        "    lwz     5, 8(7)\n"
        "    stw     5, 12(7)\n"
        "    addi    9, 9, -1\n"
        "    cmpwi   9, 0\n"
        "    bne     1b\n"
        "    b       ps2wii_ft_after\n"
        "    trap\n"
        // (what the handler does not emulate)
        "    .globl ps2wii_ft_s_lwarx\n"
        "ps2wii_ft_s_lwarx:\n"
        "    lwarx   5, 7, 8\n"
        "    b       ps2wii_ft_after\n"
        "    trap\n"
        "    .previous\n");
FT_CASES(FT_DECL)
extern const uint32_t ps2wii_ft_s_loop[];
extern const uint32_t ps2wii_ft_s_lwarx[];

typedef struct {
    const char *name;
    const uint32_t *stub;
    int32_t off;
    uint8_t width, calls, flags;
} FtCase;

#define FT_ROW(name, text, w, off, n, fl) {#name, ps2wii_ft_s_##name, off, w, n, fl},
static const FtCase k_cases[] = {FT_CASES(FT_ROW)};

#define FT_G0 0x10000000u   // the test array's guest address
#define FT_AT 0x20u         // r7 points here in it
static uint8_t g_ft_mem[256] __attribute__((aligned(32)));
static uint8_t g_ft_ctl[256] __attribute__((aligned(32)));
static struct {
    uint32_t calls, bad, last_g, last_width, clobber;
    uint64_t last_value;
} g_ft;
// (the guest addresses that stand for the array: the test's own, one in segment 3 past the window's pages (no PTE)
// and one in the 64 KB below the window)
static uint32_t g_ft_alias = FT_G0;

static uint8_t *ft_at(uint32_t g, uint32_t width) {
    const uint32_t o = g - g_ft_alias;
    if (o > 256u - width) {
        g_ft.bad++;
        return NULL;
    }
    return &g_ft_mem[o];
}

// (f0 f1 f5 f6 f14 f31 loaded with junk, both halves: what the trampoline keeps of the interrupted code's must come
// back; GCC saves f14 and f31's first halves around this, never the second)
static void ft_clobber(void) {
    static const float junk[2] = {-1234.5f, 98765.25f};
    if (g_ft.clobber) {
        __asm__ volatile("psq_l 0,0(%0),0,0\n\tpsq_l 1,0(%0),0,0\n\tpsq_l 5,0(%0),0,0\n\t"
                         "psq_l 6,0(%0),0,0\n\tpsq_l 14,0(%0),0,0\n\tpsq_l 31,0(%0),0,0"
                         : : "b"(junk) : "fr0", "fr1", "fr5", "fr6", "fr14", "fr31", "memory");
    }
}

static void ft_note(uint32_t g, uint32_t width, uint64_t v) {
    g_ft.calls++;
    g_ft.last_g = g;
    g_ft.last_width = width;
    g_ft.last_value = v;
    ft_clobber();
}

static uint64_t ft_ld(uint32_t g, uint32_t width) {
    uint64_t v = 0;
    const uint8_t *const p = ft_at(g, width);
    for (uint32_t k = 0; p && k < width; k++) {
        v |= (uint64_t)p[k] << (8u * k);
    }
    ft_note(g, width, v);
    return v;
}

static void ft_st(uint32_t g, uint32_t width, uint64_t v) {
    uint8_t *const p = ft_at(g, width);
    for (uint32_t k = 0; p && k < width; k++) {
        p[k] = (uint8_t)(v >> (8u * k));
    }
    ft_note(g, width, v);
}

static uint8_t ft_ld8(uint32_t g) { return (uint8_t)ft_ld(g, 1); }
static uint16_t ft_ld16(uint32_t g) { return (uint16_t)ft_ld(g, 2); }
static uint32_t ft_ld32(uint32_t g) { return (uint32_t)ft_ld(g, 4); }
static uint64_t ft_ld64(uint32_t g) { return ft_ld(g, 8); }
static void ft_st8(uint32_t g, uint8_t v) { ft_st(g, 1, v); }
static void ft_st16(uint32_t g, uint16_t v) { ft_st(g, 2, v); }
static void ft_st32(uint32_t g, uint32_t v) { ft_st(g, 4, v); }
static void ft_st64(uint32_t g, uint64_t v) { ft_st(g, 8, v); }

static const Ps2WiiGuestAccess k_ft_access = {ft_ld8, ft_ld16, ft_ld32, ft_ld64, ft_st8, ft_st16, ft_st32, ft_st64};

static const uint64_t k_f_in[5] = {0x400921FB54442D18ull, 0x3FF3C0CA428C59FBull, 0x400921FB54442D18ull,
                                   0x4005BF0A8B145769ull, 0xC09F400000000123ull};
static const uint32_t k_ps1_in[5] = {0x40490FDBu, 0x3F000001u, 0xC2F60000u, 0x3DCCCCCDu, 0x447A0000u};
static const char *const k_f_name[5] = {"f1", "f5", "f6", "f14", "f31"};

static void ft_state(FtState *s, uint32_t base) {
    memset(s, 0, sizeof *s);
    for (uint32_t k = 0; k < 32u; k++) {
        s->gpr_in[k] = 0xA5000000u | (k << 16) | (k * 0x0101u);
    }
    s->gpr_in[5] = 0x89ABCDEFu;
    s->gpr_in[7] = base;
    s->gpr_in[8] = 0x10u;
    s->cr_in = 0x13579BDFu & 0x0FFFFFFFu;
    s->cr_in |= 0x40000000u;
    s->xer_in = 0x20000000u;  // (CA; SO and OV clear: a compare copies SO into CR0)
    s->ctr_in = 0xC0DE1234u;
    for (uint32_t k = 0; k < 5u; k++) {
        s->f_in[k] = k_f_in[k];
        s->ps_in[k][0] = 0x3F800000u;
        s->ps_in[k][1] = k_ps1_in[k];
    }
}

static void ft_fill(void) {
    for (uint32_t k = 0; k < 256u; k++) {
        g_ft_mem[k] = (uint8_t)(k * 0x3Bu + 0x91u);
    }
}

static uint32_t g_ft_passed, g_ft_failed;
static uint32_t g_ft_case_bad;
static const char *g_ft_case_name;

static void ft_fail(const char *what, uint32_t got, uint32_t want) {
    if (g_ft_case_bad < 4u) {
        WL_LOG_E(kTag, "fault test: %s: %s %08x, expected %08x", g_ft_case_name, what, (unsigned)got, (unsigned)want);
    }
    g_ft_case_bad++;
}

static void ft_check(const char *what, uint32_t got, uint32_t want) {
    if (got != want) {
        ft_fail(what, got, want);
    }
}

// The checks common to a run: the special registers, the sentinel FPRs.
static void ft_check_rest(const FtState *s, const uint32_t *stub, uint32_t cr_want, const char *run, uint32_t fload) {
    char what[40];
    snprintf(what, sizeof what, "%s CR", run);
    ft_check(what, s->cr_out, cr_want);
    snprintf(what, sizeof what, "%s XER", run);
    ft_check(what, s->xer_out, s->xer_in);
    snprintf(what, sizeof what, "%s CTR", run);
    ft_check(what, s->ctr_out, s->ctr_in);
    snprintf(what, sizeof what, "%s LR", run);
    ft_check(what, s->lr_out, (uint32_t)(uintptr_t)stub);
    for (uint32_t k = 0; k < 5u; k++) {
        if (k == 1u && fload) {
            continue;
        }
        snprintf(what, sizeof what, "%s %s high", run, k_f_name[k]);
        ft_check(what, (uint32_t)(s->f_out[k] >> 32), (uint32_t)(s->f_in[k] >> 32));
        snprintf(what, sizeof what, "%s %s low", run, k_f_name[k]);
        ft_check(what, (uint32_t)s->f_out[k], (uint32_t)s->f_in[k]);
        snprintf(what, sizeof what, "%s %s ps1", run, k_f_name[k]);
        ft_check(what, s->ps_out[k][1], s->ps_in[k][1]);
    }
}

// One case: the faulting run, the plain run, the comparison. `preset` (8 bytes at the access, or NULL) and `f6`
// (the stored FPR's double, or 0) vary a case's data.
static void ft_case(const FtCase *c, uint32_t alias, const uint8_t *preset, uint64_t f6, const char *label) {
    static FtState sf, sc;
    const uint32_t at = FT_AT + (uint32_t)c->off;
    char name[48];
    snprintf(name, sizeof name, "%s%s", c->name, label);
    g_ft_case_name = name;
    g_ft_case_bad = 0;

    ft_fill();
    if (preset != NULL) {
        memcpy(&g_ft_mem[at], preset, 8);
    }
    memcpy(g_ft_ctl, g_ft_mem, sizeof g_ft_ctl);
    g_ft_alias = alias;
    memset(&g_ft, 0, sizeof g_ft);
    g_ft.clobber = 1;

    // the faulting run
    const uint32_t fbase = (uint32_t)PS2WII_EE_RAM_AT + alias + FT_AT;
    ft_state(&sf, fbase);
    if (f6 != 0) {
        sf.f_in[2] = f6;
    }
    const uint32_t faults = g_ps2wii_fault.faults;
    ps2wii_ft_probe(&sf, c->stub);
    // the plain run
    const uint32_t cbase = (uint32_t)(uintptr_t)g_ft_ctl + FT_AT;
    ft_state(&sc, cbase);
    if (f6 != 0) {
        sc.f_in[2] = f6;
    }
    ps2wii_ft_probe(&sc, c->stub);

    // the accesses
    ft_check("callback calls", g_ft.calls, c->calls);
    ft_check("faults", g_ps2wii_fault.faults - faults, 1u);
    ft_check("callback out of the array", g_ft.bad, 0u);
    ft_check("last address", g_ft.last_g, alias + at + (uint32_t)(c->calls - 1u) * c->width);
    ft_check("last width", g_ft.last_width, c->width);
    // the GPRs
    for (uint32_t k = 0; k < 32u; k++) {
        char what[24];
        if (k == 1u) {
            continue;
        }
        if (k == 7u) {
            const uint32_t step = (c->flags & T_UPD) ? (uint32_t)c->off : 0u;
            ft_check("fault r7", sf.gpr_out[7], fbase + step);
            ft_check("plain r7", sc.gpr_out[7], cbase + step);
            continue;
        }
        const int target = ((c->flags & T_LOAD) && k == 5u) || ((c->flags & T_MULTI) && k >= 29u);
        snprintf(what, sizeof what, target ? "r%u (fault/plain)" : "fault r%u", (unsigned)k);
        if (target) {
            ft_check(what, sf.gpr_out[k], sc.gpr_out[k]);
        } else {
            ft_check(what, sf.gpr_out[k], sf.gpr_in[k]);
            snprintf(what, sizeof what, "plain r%u", (unsigned)k);
            ft_check(what, sc.gpr_out[k], sc.gpr_in[k]);
        }
    }
    ft_check_rest(&sf, c->stub, sf.cr_in, "fault", c->flags & T_FLOAD);
    ft_check_rest(&sc, c->stub, sc.cr_in, "plain", c->flags & T_FLOAD);
    if (c->flags & T_FLOAD) {
        ft_check("f5 high (fault/plain)", (uint32_t)(sf.f_out[1] >> 32), (uint32_t)(sc.f_out[1] >> 32));
        ft_check("f5 low (fault/plain)", (uint32_t)sf.f_out[1], (uint32_t)sc.f_out[1]);
        ft_check("f5 ps0 (fault/plain)", sf.ps_out[1][0], sc.ps_out[1][0]);
        ft_check("f5 ps1 (fault/plain)", sf.ps_out[1][1], sc.ps_out[1][1]);
    }
    // the bytes
    for (uint32_t k = 0; k < 256u; k++) {
        if (g_ft_mem[k] != g_ft_ctl[k]) {
            char what[40];
            snprintf(what, sizeof what, "byte %u (fault/plain)", (unsigned)k);
            ft_fail(what, g_ft_mem[k], g_ft_ctl[k]);
        }
    }
    if (g_ft_case_bad == 0) {
        g_ft_passed++;
        WL_LOG_I(kTag, "fault test: %s ok (%u call%s, last %u bytes at %08x, r5 %08x)", name, (unsigned)g_ft.calls,
                 g_ft.calls == 1u ? "" : "s", (unsigned)g_ft.last_width, (unsigned)g_ft.last_g, (unsigned)sf.gpr_out[5]);
    } else {
        g_ft_failed++;
        WL_LOG_E(kTag, "fault test: %s FAILED (%u mismatches)", name, (unsigned)g_ft_case_bad);
    }
    g_ft_alias = FT_G0;
}

// A thousand faulting loads and stores in one run of the probe, the callbacks loading junk into f0 f1 f5 f6 f14
// f31 each time.
static void ft_loop(void) {
    static FtState s;
    g_ft_case_name = "1000 faults";
    g_ft_case_bad = 0;
    ft_fill();
    g_ft_alias = FT_G0;
    memset(&g_ft, 0, sizeof g_ft);
    g_ft.clobber = 1;
    ft_state(&s, (uint32_t)PS2WII_EE_RAM_AT + FT_G0 + FT_AT);
    s.gpr_in[9] = 1000u;
    const uint32_t faults = g_ps2wii_fault.faults;
    const uint32_t t0 = (uint32_t)wl_platform_time_us();
    ps2wii_ft_probe(&s, ps2wii_ft_s_loop);
    const uint32_t us = (uint32_t)wl_platform_time_us() - t0;
    ft_check("callback calls", g_ft.calls, 2000u);
    ft_check("faults", g_ps2wii_fault.faults - faults, 2000u);
    ft_check("r9", s.gpr_out[9], 0u);
    {
        const uint32_t word = (uint32_t)g_ft_mem[FT_AT + 8] << 24 | (uint32_t)g_ft_mem[FT_AT + 9] << 16 |
                              (uint32_t)g_ft_mem[FT_AT + 10] << 8 | g_ft_mem[FT_AT + 11];
        ft_check("r5", s.gpr_out[5], word);
        ft_check("bytes 12..15", memcmp(&g_ft_mem[FT_AT + 12], &g_ft_mem[FT_AT + 8], 4) == 0 ? 1u : 0u, 1u);
    }
    for (uint32_t k = 0; k < 32u; k++) {
        if (k == 1u || k == 5u || k == 9u) {
            continue;
        }
        char what[16];
        snprintf(what, sizeof what, "r%u", (unsigned)k);
        ft_check(what, s.gpr_out[k], s.gpr_in[k]);
    }
    ft_check_rest(&s, ps2wii_ft_s_loop, (s.cr_in & 0x0FFFFFFFu) | 0x20000000u, "loop", 0);
    if (g_ft_case_bad == 0) {
        g_ft_passed++;
        WL_LOG_I(kTag, "fault test: 1000 faults ok (2000 accesses in %u us: %u ns a fault; f1 f14 f31 both halves kept)",
                 (unsigned)us, (unsigned)(us * 1000u / 2000u));
    } else {
        g_ft_failed++;
        WL_LOG_E(kTag, "fault test: 1000 faults FAILED (%u mismatches)", (unsigned)g_ft_case_bad);
    }
}

// A fault 300 calls deep: each frame keeps a value it reads back after the fault's return.
static uint32_t __attribute__((noinline)) ft_deep(uint32_t n, uint32_t *bottom_sp) {
    volatile uint32_t keep[12];
    for (uint32_t k = 0; k < 12u; k++) {
        keep[k] = n * 31u + k;
    }
    uint32_t r = 0;
    if (n == 0) {
        uint32_t sp;
        __asm__ volatile("mr %0, 1" : "=r"(sp));
        *bottom_sp = sp;
        ft_case(&k_cases[14], FT_G0, NULL, 0, " (300 calls deep)");  // (lwz)
    } else {
        r = ft_deep(n - 1u, bottom_sp);
    }
    for (uint32_t k = 0; k < 12u; k++) {
        if (keep[k] != n * 31u + k) {
            r++;
        }
    }
    return r;
}

uint32_t ps2wii_guest_fault_selftest(uint32_t then) {
    static const uint8_t denormal[8] = {0x00, 0x12, 0x34, 0x56, 0, 0, 0, 0};       // a single's denormal (BE)
    static const uint8_t snan[8] = {0x7F, 0x80, 0x00, 0x01, 0, 0, 0, 0};           // a signalling NaN
    static const uint8_t negative[8] = {0xC2, 0x8F, 0x5C, 0x29, 0, 0, 0, 0};       // -71.68
    const uint32_t ncases = (uint32_t)(sizeof k_cases / sizeof k_cases[0]);
    uint32_t sp0;
    __asm__ volatile("mr %0, 1" : "=r"(sp0));
    ps2wii_guest_fault_install();
    ps2wii_guest_fault_callbacks(&k_ft_access);
    WL_LOG_I(kTag, "fault test: %u instruction forms against guest %08x (host %08x), the DSI handler before at %08x",
             (unsigned)ncases, (unsigned)(FT_G0 + FT_AT), (unsigned)((uint32_t)PS2WII_EE_RAM_AT + FT_G0 + FT_AT),
             (unsigned)(uintptr_t)g_ps2wii_fault.previous);
    g_ft_passed = g_ft_failed = 0;
    for (uint32_t k = 0; k < ncases; k++) {
        ft_case(&k_cases[k], FT_G0, NULL, 0, "");
    }
    // other places of the span: segment 3 past the window's pages (no PTE), the 64 KB below the window
    for (uint32_t k = 0; k < ncases; k++) {
        if (strcmp(k_cases[k].name, "lwz") == 0 || strcmp(k_cases[k].name, "stw") == 0 ||
            strcmp(k_cases[k].name, "lfd") == 0 || strcmp(k_cases[k].name, "stmw") == 0) {
            ft_case(&k_cases[k], 0x02100000u, NULL, 0, " (segment 3, no PTE)");
            ft_case(&k_cases[k], 0xFFFF0000u, NULL, 0, " (below the window)");
            ft_case(&k_cases[k], 0x7FFFFF00u, NULL, 0, " (segment 0xB)");
        }
    }
    // a single's special values loaded, a double stored as a single without being one, and one below its range
    {
        double tiny = 1.0e-40, pi_ish = 3.14159265358979, minus = -71.68;
        uint64_t b_tiny, b_pi, b_minus;
        memcpy(&b_tiny, &tiny, 8);
        memcpy(&b_pi, &pi_ish, 8);
        memcpy(&b_minus, &minus, 8);
        for (uint32_t k = 0; k < ncases; k++) {
            if (strcmp(k_cases[k].name, "lfs") == 0) {
                ft_case(&k_cases[k], FT_G0, denormal, 0, " (denormal)");
                ft_case(&k_cases[k], FT_G0, snan, 0, " (signalling NaN)");
                ft_case(&k_cases[k], FT_G0, negative, 0, " (negative)");
            }
            if (strcmp(k_cases[k].name, "stfs") == 0) {
                ft_case(&k_cases[k], FT_G0, NULL, b_tiny, " (1e-40)");
                ft_case(&k_cases[k], FT_G0, NULL, b_pi, " (pi as a double)");
                ft_case(&k_cases[k], FT_G0, NULL, b_minus, " (-71.68)");
            }
        }
    }
    ft_loop();
    {
        uint32_t bottom = 0;
        const uint32_t bad = ft_deep(300u, &bottom);
        if (bad != 0) {
            g_ft_failed++;
            WL_LOG_E(kTag, "fault test: the deep chain's frames changed: %u values", (unsigned)bad);
        } else {
            WL_LOG_I(kTag, "fault test: the deep chain's frames kept their values (the fault %u bytes below the test's frame)",
                     (unsigned)(sp0 - bottom));
        }
    }
    WL_LOG_I(kTag, "fault test: %u passed, %u failed", (unsigned)g_ft_passed, (unsigned)g_ft_failed);
    if (then == 1u) {
        WL_LOG_I(kTag, "fault test: a read of host address 0x00000010 next (not the guest's): the crash report must follow");
        wl_platform_log_flush();
        wl_platform_thread_sleep_ms(3000);
        (void)*(volatile uint32_t *)(uintptr_t)0x10u;
        WL_LOG_E(kTag, "fault test: the read of host address 0x00000010 came back");
    } else if (then == 2u) {
        static FtState s;
        WL_LOG_I(kTag, "fault test: lwarx on the guest's span next (not emulated): its line, then the crash report");
        wl_platform_log_flush();
        wl_platform_thread_sleep_ms(1000);
        ft_state(&s, (uint32_t)PS2WII_EE_RAM_AT + FT_G0 + FT_AT);
        ps2wii_ft_probe(&s, ps2wii_ft_s_lwarx);
        WL_LOG_E(kTag, "fault test: the lwarx came back");
    }
    return g_ft_failed;
}

#endif
