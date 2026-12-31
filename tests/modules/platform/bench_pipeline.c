// SPDX-License-Identifier: MIT
// What stalls the console's processor (the 750CL): small instruction patterns timed in loops, each
// the shape of something the recompiled code or the draw path does a lot. On the Wii (a DOL of its
// own, tests/console/CMakeLists.txt) it prints the processor's cycles per operation on the screen
// and to sd:/wl_pipeline.txt (a line at a time, so a hang shows where), then returns to the
// Homebrew Channel; the kernels take a few seconds and the screen stays up 8 s more. On ppc-be
// (qemu) and the host the same loops run as a ctest, and the times mean nothing there (the host
// runs C stand-ins for the PowerPC assembly):
//     bench_pipeline [iterations] [output file]
//
// How it is timed. The time base is read as the manual says (mftbu, mftb, mftbu until the upper
// half held); on the Wii it ticks at 60.75 MHz, a twelfth of the 729 MHz clock, so a tick is 12
// cycles exactly. Each kernel runs with the interrupts off (Wii), once to warm the caches and the
// branch history, then best of 3. The loop's own cost is taken out by running each kernel twice:
// with its body R times an iteration and with it 2R times; "net/op" is the difference divided by
// the operations the second run added, so the loop branch, the counter and the call cancel
// exactly. "raw/op" is the R run's whole time over its operations (the loop included), "cyc/iter"
// its time per iteration. The code kernels run generated code, one call around thousands of lines
// (under 1/500 of a run): their net is their raw.
//
// The kernels ("op" is the unit net/op counts):
//   add_chain     addi on one register: an integer op's latency (1 on the 750)
//   add_pairs     two independent addi chains: the 750 dispatches two a cycle (0.5)
//   lwz_chain     a pointer chase in the L1 (lwz of the address it loaded): load-use latency (2)
//   lwbrx_chain   the same with lwbrx (the guest's little-endian loads)
//   st_ld_same    stw r; lwz r from the same word; addi r: an x86 register kept in a global, read
//                 back at once (op = the three)
//   st_ld_other   stw r; lwz r through a pointer to another word; addi r: the same chain (a load
//                 and an add on it) without the alias: same - other = a reload's store-to-load cost
//   st_lbz        stw r; lbz r from the word's low byte (al after eax)
//   stwbrx_lwbrx  stwbrx r; lwbrx r from the same word (guest memory written and read back)
//   le_float      lwbrx r; stw r; lfs f from it; fadds into 4 sums: a float from guest memory
//   lfs_plain     lfs; fadds into 4 sums: the same without the trip through a GPR (load-bound, 1)
//   fctiwz        fctiwz; stfd; lwz the low word; add: a float to an integer (x87 fist)
//   adde_chain    adde on one register (carry in and out: x86 adc, the lifter's flags)
//   ctr_move      mtctr r; mfctr r; addi r (GCC parks a value in CTR in the recompiled code)
//   divw_chain    divw on one register (x86 div)
//   sync, eieio, isync   one barrier (op = the barrier)
//   bl_direct     bl to a leaf that returns (op = the call and the return)
//   bctrl_reg     mtctr from a register, bctrl to the leaf (an indirect call, target ready)
//   bctrl_table   lwz the target from a table, mtctr, bctrl (the recompiler's indirect call)
//   x86_globals   eax += ebx; ecx ^= eax; edx = ecx with every x86 register in a global (lwz the
//                 sources, stw the result: 9 loads/stores and 3 ops; op = an x86 instruction)
//   x86_regs      the same three in registers
//   chase_l1      a dependent load chain over 16 KB (in the L1; one load a 32-byte line, random order)
//   chase_l2      over 192 KB (in the 256 KB L2: the L1 miss)
//   chase_mem     over 8 MB of MEM1 (the L2 miss: the 1T-SRAM)
//   chase_mem2    over 8 MB of MEM2 (the GDDR3, where the title's guest memory is)
//   st_burst_l1   8 stw to one line in the L1 (op = a store: the store pipe's rate)
//   st_miss_mem   one stw a line over 4 MB (op = a store that misses: the store queue full)
//   st_line_mem   8 stw filling each line over 4 MB (op = a line: write-allocate reads it first)
//   dcbz_line_mem dcbz, then 8 stw a line over 4 MB (op = a line: no read)
//   dcbz_l1       dcbz a line of 16 KB (op = a line, in the L1)
//   dcbf_dirty    dcbz then dcbf a line of 16 KB (op = a line written back: wl_gpu_buffer_commit)
//   dcbf_clean    dcbf a line of 16 KB not in the caches (op = a line)
//   code_seq_16k  generated code, 8 instructions a 32-byte line (seven addi on two chains and a
//                 branch to the next line), 16 KB of it in a row (in the L1I; op = a line)
//   code_seq_192k 192 KB in a row: every line from the L2 (the L1I's miss, fetched in order)
//   code_seq_4m   4 MB in a row: every line from MEM1 (past the 256 KB L2)
//   code_rnd_16k, code_rnd_192k, code_rnd_4m: the same lines, each branching to a random other,
//                 so no fetch runs ahead: the miss's whole latency, as calls spread over megabytes
//                 of recompiled code meet it. A line from the L2 = code_rnd_192k - code_rnd_16k.
//   code_dcbt_0 .. code_dcbt_4  4 MB of straight code as code_seq_4m, each line starting with a dcbt of
//                 the line k lines ahead (k = 0: a nop in its place), then addi r11 (the line's
//                 address), five addi and the branch (op = a line). The L2 is unified (Broadway
//                 manual 9.1.1.1 p315), so a dcbt brings a code line into it for the I-fetch miss to
//                 find: code_dcbt_k under code_dcbt_0 says code prefetch pays (cpu-core G7)
//   miss_hits_0 .. miss_hits_8  chase_mem's missing load followed by n independent loads that hit the
//                 L1 (op = the miss and its n hits). The manual says both that the L1 serves hits
//                 under a miss (1.2.x p30) and that a missing load blocks later accesses during the
//                 refill (6.4.5 p232): a slope near 0 cycles a hit says the first, near 1 the second
//                 (the six-entry completion queue caps how many can wait behind the miss: n over 5)
//
// Arguments (any order, before or after the numbers; on the Wii the app's meta.xml arguments):
// l2fast (the L2's fast mode: 64-byte fetch, miss-under-miss, by wl_platform_cpu_tune), l2bco (and
// HID4's reserved bit 5), l2libogc (by libogc's L2Enhance), dcfa0 (HID0's flush assist cleared),
// spd0 (HID0[SPD] cleared): the kernels then run in that configuration, printed first.
#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE // mmap's MAP_ANONYMOUS under -std=c11
#endif
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__)
#include <sys/mman.h>
#endif
#if defined(__wii__)
#include <ogc/irq.h>
#endif

#include "wl/platform/hwcount.h"
#include "wl/platform/platform.h"
#include "wl/platform/stop.h"

#define TAG "pipe"

#if defined(__PPC__) || defined(__powerpc__)
#define BENCH_PPC 1
// cycles a time base tick: Broadway's 729 MHz over the 60.75 MHz time base (12 exactly; qemu's
// time base runs at some other rate, so ppc-be's numbers are not cycles)
#define CYCLES_PER_TICK 12u
#else
#define BENCH_PPC 0
#define CYCLES_PER_TICK 729u // the host counts microseconds: cycles as if at 729 MHz
#endif

typedef struct {
    const char *name;
    uint32_t ops;        // operations an iteration of the R run (the 2R run adds as many)
    uint32_t div;        // iterations are divided by this (the slow kernels run fewer)
    uint32_t twice;      // 1: run R and 2R and take the difference; 0: net = raw
    void (*setup)(void); // NULL, or what the kernel needs first (code generated, lines flushed)
    void (*run)(uint32_t n, uint32_t x2);
} Kernel;

// scratch words: [0] the L1 chase's self pointer, [1] lwbrx's (byte-reversed), [2..] stores and
// loads, [4..7] floats, [8..9] a double for fctiwz, [16] the call table
static _Alignas(32) uint32_t g_mem[64];
static _Alignas(32) uint32_t g_line[8];    // st_burst_l1's line
static _Alignas(32) uint32_t g_globals[8]; // eax, ecx, edx, ebx as the recompiled code keeps them
static uint32_t *g_chase[4];               // each chase's start (a ring of pointers)
static uint8_t *g_ring_raw[3];             // the MEM1 rings' allocations
static uint32_t g_rings;
#define BIG_BYTES (4u << 20)    // the stores' and the generated code's buffer
#define SMALL_BYTES (16u << 10) // the dcb kernels' (its first 16 KB)
static uint8_t *g_big;          // 128-byte aligned (a dcbz line on any PowerPC qemu models)
static volatile uint32_t g_sink;
static volatile float g_fsink;

// The time base (ticks), or the host's microseconds.
static uint64_t ticks_now(void) {
#if BENCH_PPC
    uint32_t upper, lower, check;
    do {
        __asm__ volatile("mftbu %0" : "=r"(upper));
        __asm__ volatile("mftb %0" : "=r"(lower));
        __asm__ volatile("mftbu %0" : "=r"(check));
    } while (upper != check);
    return ((uint64_t)upper << 32) | lower;
#else
    return wl_platform_time_us();
#endif
}

#if BENCH_PPC
// the call kernels' callee: returns at once
__asm__(".text\n\t.align 2\n\t.globl bench_pipeline_leaf\n\t.type bench_pipeline_leaf,@function\n"
        "bench_pipeline_leaf:\n\tblr\n\t.size bench_pipeline_leaf,.-bench_pipeline_leaf\n");
void bench_pipeline_leaf(void);

// `n` iterations counted in CTR, the body R times in each (the loop head on a fetch line of its own)
#define CTR_LOOP(R, body) "mtctr %[n]\n.balign 32\n1:\n.rept " #R "\n" body ".endr\nbdnz 1b\n"
// the same counted in %[c] (for kernels that use CTR themselves)
#define CNT_LOOP(R, body) ".balign 32\n1:\n.rept " #R "\n" body ".endr\naddic. %[c],%[c],-1\nbne 1b\n"
// the body over a buffer [base, end) a line at a time, %[p] back to base at the end
#define WRAP_LOOP(R, body)                                                                               \
    "mr %[p],%[base]\nmtctr %[n]\n.balign 32\n1:\n.rept " #R "\n" body ".endr\n"                         \
    "cmplw %[p],%[end]\nblt 2f\nmr %[p],%[base]\n2:\nbdnz 1b\n"
// eight stw of %[v] over the line at p
#define STW8(p) ".irp o,0,4,8,12,16,20,24,28\nstw %[v],\\o(" p ")\n.endr\n"
// the kernel's asm K with its body R times, or 2R times for the second run
#define PICK(K, R)                                                                                       \
    do {                                                                                                 \
        if (x2) {                                                                                        \
            K(2 * R);                                                                                    \
        } else {                                                                                         \
            K(R);                                                                                        \
        }                                                                                                \
    } while (0)

static void k_add_chain(uint32_t n, uint32_t x2) {
    uint32_t a = 0;
#define K(R) __asm__ volatile(CTR_LOOP(R, "addi %[a],%[a],1\n") : [a] "+r"(a) : [n] "r"(n) : "ctr")
    PICK(K, 8);
#undef K
    g_sink = a;
}
static void k_add_pairs(uint32_t n, uint32_t x2) {
    uint32_t a = 0, b = 0;
#define K(R)                                                                                             \
    __asm__ volatile(CTR_LOOP(R, "addi %[a],%[a],1\naddi %[b],%[b],1\n") : [a] "+r"(a), [b] "+r"(b)       \
                     : [n] "r"(n) : "ctr")
    PICK(K, 8);
#undef K
    g_sink = a + b;
}
static void k_lwz_chain(uint32_t n, uint32_t x2) {
    uint32_t *p = &g_mem[0];
#define K(R) __asm__ volatile(CTR_LOOP(R, "lwz %[p],0(%[p])\n") : [p] "+b"(p) : [n] "r"(n) : "ctr", "memory")
    PICK(K, 8);
#undef K
    g_sink = (uint32_t)(uintptr_t)p;
}
static void k_lwbrx_chain(uint32_t n, uint32_t x2) {
    uint32_t *p = &g_mem[1];
#define K(R) __asm__ volatile(CTR_LOOP(R, "lwbrx %[p],0,%[p]\n") : [p] "+r"(p) : [n] "r"(n) : "ctr", "memory")
    PICK(K, 8);
#undef K
    g_sink = (uint32_t)(uintptr_t)p;
}
static void k_st_ld_same(uint32_t n, uint32_t x2) {
    uint32_t a = 0;
#define K(R)                                                                                             \
    __asm__ volatile(CTR_LOOP(R, "stw %[a],8(%[g])\nlwz %[a],8(%[g])\naddi %[a],%[a],1\n")               \
                     : [a] "+r"(a) : [g] "b"(g_mem), [n] "r"(n) : "ctr", "memory")
    PICK(K, 8);
#undef K
    g_sink = a;
}
// p = &g_mem[0], which holds itself: the load's address comes from the chain, its word is not the
// one just stored, and addi 0 keeps the pointer (the 750 has no move elimination: still an add)
static void k_st_ld_other(uint32_t n, uint32_t x2) {
    uint32_t *p = &g_mem[0];
#define K(R)                                                                                             \
    __asm__ volatile(CTR_LOOP(R, "stw %[p],8(%[g])\nlwz %[p],0(%[p])\naddi %[p],%[p],0\n")               \
                     : [p] "+b"(p) : [g] "b"(g_mem), [n] "r"(n) : "ctr", "memory")
    PICK(K, 8);
#undef K
    g_sink = (uint32_t)(uintptr_t)p;
}
static void k_st_lbz(uint32_t n, uint32_t x2) {
    uint32_t a = 0;
#define K(R)                                                                                             \
    __asm__ volatile(CTR_LOOP(R, "stw %[a],8(%[g])\nlbz %[a],11(%[g])\naddi %[a],%[a],1\n")              \
                     : [a] "+r"(a) : [g] "b"(g_mem), [n] "r"(n) : "ctr", "memory")
    PICK(K, 8);
#undef K
    g_sink = a;
}
static void k_stwbrx_lwbrx(uint32_t n, uint32_t x2) {
    uint32_t a = 0;
#define K(R)                                                                                             \
    __asm__ volatile(CTR_LOOP(R, "stwbrx %[a],0,%[q]\nlwbrx %[a],0,%[q]\naddi %[a],%[a],1\n")            \
                     : [a] "+r"(a) : [q] "r"(&g_mem[2]), [n] "r"(n) : "ctr", "memory")
    PICK(K, 8);
#undef K
    g_sink = a;
}
#define FLOAT4_INIT "lfs 1,16(%[g])\nfmr 2,1\nfmr 3,1\nfmr 4,1\n"
#define FLOAT4_SUM "fadds 1,1,2\nfadds 3,3,4\nfadds 1,1,3\nfmr %[s],1\n"
static void k_le_float(uint32_t n, uint32_t x2) {
    uint32_t t;
    float s;
#define LE1(off, f) "lwbrx %[t],0,%[src]\nstw %[t]," off "(%[g])\nlfs 0," off "(%[g])\nfadds " f "," f ",0\n"
#define K(R)                                                                                             \
    __asm__ volatile(FLOAT4_INIT CTR_LOOP(R, LE1("16", "1") LE1("20", "2") LE1("24", "3") LE1("28", "4"))   \
                         FLOAT4_SUM                                                                     \
                     : [t] "=&r"(t), [s] "=f"(s) : [src] "r"(&g_mem[3]), [n] "r"(n), [g] "b"(g_mem)         \
                     : "ctr", "memory", "fr0", "fr1", "fr2", "fr3", "fr4")
    PICK(K, 4);
#undef K
#undef LE1
    g_fsink = s;
    g_sink = t;
}
static void k_lfs_plain(uint32_t n, uint32_t x2) {
    float s;
#define K(R)                                                                                             \
    __asm__ volatile(FLOAT4_INIT CTR_LOOP(R, "lfs 0,16(%[g])\nfadds 1,1,0\nlfs 0,20(%[g])\nfadds 2,2,0\n"   \
                                             "lfs 0,24(%[g])\nfadds 3,3,0\nlfs 0,28(%[g])\nfadds 4,4,0\n")  \
                         FLOAT4_SUM                                                                     \
                     : [s] "=f"(s) : [g] "b"(g_mem), [n] "r"(n) : "ctr", "memory", "fr0", "fr1", "fr2", "fr3", \
                       "fr4")
    PICK(K, 4);
#undef K
    g_fsink = s;
}
static void k_fctiwz(uint32_t n, uint32_t x2) {
    uint32_t acc = 0, t;
    double v = 3.0;
#define K(R)                                                                                             \
    __asm__ volatile(CTR_LOOP(R, "fctiwz 0,%[v]\nstfd 0,32(%[g])\nlwz %[t],36(%[g])\nadd %[a],%[a],%[t]\n") \
                     : [a] "+r"(acc), [t] "=&r"(t) : [v] "f"(v), [g] "b"(g_mem), [n] "r"(n)              \
                     : "ctr", "memory", "fr0")
    PICK(K, 8);
#undef K
    g_sink = acc;
}
static void k_adde_chain(uint32_t n, uint32_t x2) {
    uint32_t a = 0, b = 0x80000000u;
#define K(R)                                                                                             \
    __asm__ volatile("addic %[a],%[a],0\n" CTR_LOOP(R, "adde %[a],%[a],%[b]\n") : [a] "+r"(a)            \
                     : [b] "r"(b), [n] "r"(n) : "ctr", "xer")
    PICK(K, 8);
#undef K
    g_sink = a;
}
static void k_ctr_move(uint32_t n, uint32_t x2) {
    uint32_t a = 0, c = n;
#define K(R)                                                                                             \
    __asm__ volatile(CNT_LOOP(R, "mtctr %[a]\nmfctr %[a]\naddi %[a],%[a],1\n") : [a] "+r"(a), [c] "+r"(c) \
                     : : "ctr", "xer", "cr0")
    PICK(K, 8);
#undef K
    g_sink = a;
}
static void k_divw_chain(uint32_t n, uint32_t x2) {
    uint32_t a = 1000, b = 1;
#define K(R) __asm__ volatile(CTR_LOOP(R, "divw %[a],%[a],%[b]\n") : [a] "+r"(a) : [b] "r"(b), [n] "r"(n) : "ctr")
    PICK(K, 8);
#undef K
    g_sink = a;
}
static void k_sync(uint32_t n, uint32_t x2) {
#define K(R) __asm__ volatile(CTR_LOOP(R, "sync\n") : : [n] "r"(n) : "ctr", "memory")
    PICK(K, 1);
#undef K
}
static void k_eieio(uint32_t n, uint32_t x2) {
#define K(R) __asm__ volatile(CTR_LOOP(R, "eieio\n") : : [n] "r"(n) : "ctr", "memory")
    PICK(K, 1);
#undef K
}
static void k_isync(uint32_t n, uint32_t x2) {
#define K(R) __asm__ volatile(CTR_LOOP(R, "isync\n") : : [n] "r"(n) : "ctr", "memory")
    PICK(K, 1);
#undef K
}
static void k_bl_direct(uint32_t n, uint32_t x2) {
    uint32_t c = n;
#define K(R) __asm__ volatile(CNT_LOOP(R, "bl bench_pipeline_leaf\n") : [c] "+r"(c) : : "lr", "xer", "cr0")
    PICK(K, 1);
#undef K
    g_sink = c;
}
static void k_bctrl_reg(uint32_t n, uint32_t x2) {
    uint32_t c = n;
#define K(R)                                                                                             \
    __asm__ volatile(CNT_LOOP(R, "mtctr %[f]\nbctrl\n") : [c] "+r"(c) : [f] "r"(bench_pipeline_leaf)       \
                     : "lr", "ctr", "xer", "cr0")
    PICK(K, 1);
#undef K
    g_sink = c;
}
static void k_bctrl_table(uint32_t n, uint32_t x2) {
    uint32_t c = n, t;
#define K(R)                                                                                             \
    __asm__ volatile(CNT_LOOP(R, "lwz %[t],64(%[g])\nmtctr %[t]\nbctrl\n") : [c] "+r"(c), [t] "=&r"(t)    \
                     : [g] "b"(g_mem) : "lr", "ctr", "xer", "cr0", "memory")
    PICK(K, 1);
#undef K
    g_sink = c;
}
// eax += ebx; ecx ^= eax; edx = ecx, each register a word of g_globals (0 eax, 4 ecx, 8 edx, 12 ebx)
static void k_x86_globals(uint32_t n, uint32_t x2) {
    uint32_t a, b;
#define K(R)                                                                                             \
    __asm__ volatile(CTR_LOOP(R, "lwz %[a],0(%[g])\nlwz %[b],12(%[g])\nadd %[a],%[a],%[b]\nstw %[a],0(%[g])\n" \
                                 "lwz %[a],4(%[g])\nlwz %[b],0(%[g])\nxor %[a],%[a],%[b]\nstw %[a],4(%[g])\n"  \
                                 "lwz %[a],4(%[g])\nstw %[a],8(%[g])\n")                                \
                     : [a] "=&r"(a), [b] "=&r"(b) : [g] "b"(g_globals), [n] "r"(n) : "ctr", "memory")
    PICK(K, 1);
#undef K
    g_sink = a + b;
}
static void k_x86_regs(uint32_t n, uint32_t x2) {
    uint32_t a = 1, c = 2, d = 3, b = 4;
#define K(R)                                                                                             \
    __asm__ volatile(CTR_LOOP(R, "add %[a],%[a],%[b]\nxor %[c],%[c],%[a]\nmr %[d],%[c]\n")               \
                     : [a] "+r"(a), [c] "+r"(c), [d] "+r"(d) : [b] "r"(b), [n] "r"(n) : "ctr")
    PICK(K, 1);
#undef K
    g_sink = a + c + d;
}
static void chase(uint32_t which, uint32_t n, uint32_t x2) {
    uint32_t *p = g_chase[which];
#define K(R) __asm__ volatile(CTR_LOOP(R, "lwz %[p],0(%[p])\n") : [p] "+b"(p) : [n] "r"(n) : "ctr", "memory")
    PICK(K, 8);
#undef K
    g_sink = (uint32_t)(uintptr_t)p;
}
// a kernel over [g_big, g_big + bytes) a line at a time; the sizes are multiples of 2R lines
#define WRAP_OPERANDS(bytes)                                                                             \
    : [p] "=&b"(p) : [base] "b"(g_big), [end] "r"(g_big + (bytes)), [n] "r"(n), [v] "r"(v)               \
    : "ctr", "cr0", "memory"
static void k_st_burst_l1(uint32_t n, uint32_t x2) {
    uint32_t v = 1;
#define K(R) __asm__ volatile(CTR_LOOP(R, STW8("%[g]")) : : [g] "b"(g_line), [n] "r"(n), [v] "r"(v) : "ctr", "memory")
    PICK(K, 1);
#undef K
}
static void k_st_miss_mem(uint32_t n, uint32_t x2) {
    uint8_t *p;
    uint32_t v = 1;
#define K(R) __asm__ volatile(WRAP_LOOP(R, "stw %[v],0(%[p])\naddi %[p],%[p],32\n") WRAP_OPERANDS(BIG_BYTES))
    PICK(K, 8);
#undef K
}
static void k_st_line_mem(uint32_t n, uint32_t x2) {
    uint8_t *p;
    uint32_t v = 1;
#define K(R) __asm__ volatile(WRAP_LOOP(R, STW8("%[p]") "addi %[p],%[p],32\n") WRAP_OPERANDS(BIG_BYTES))
    PICK(K, 4);
#undef K
}
static void k_dcbz_line_mem(uint32_t n, uint32_t x2) {
    uint8_t *p;
    uint32_t v = 1;
#define K(R)                                                                                             \
    __asm__ volatile(WRAP_LOOP(R, "dcbz 0,%[p]\n" STW8("%[p]") "addi %[p],%[p],32\n") WRAP_OPERANDS(BIG_BYTES))
    PICK(K, 4);
#undef K
}
static void k_dcbz_l1(uint32_t n, uint32_t x2) {
    uint8_t *p;
    uint32_t v = 0;
#define K(R) __asm__ volatile(WRAP_LOOP(R, "dcbz 0,%[p]\naddi %[p],%[p],32\n") WRAP_OPERANDS(SMALL_BYTES))
    PICK(K, 8);
#undef K
}
static void k_dcbf_dirty(uint32_t n, uint32_t x2) {
    uint8_t *p;
    uint32_t v = 0;
#define K(R)                                                                                             \
    __asm__ volatile(WRAP_LOOP(R, "dcbz 0,%[p]\ndcbf 0,%[p]\naddi %[p],%[p],32\n") WRAP_OPERANDS(SMALL_BYTES))
    PICK(K, 8);
#undef K
}
static void k_dcbf_clean(uint32_t n, uint32_t x2) {
    uint8_t *p;
    uint32_t v = 0;
#define K(R) __asm__ volatile(WRAP_LOOP(R, "dcbf 0,%[p]\naddi %[p],%[p],32\n") WRAP_OPERANDS(SMALL_BYTES))
    PICK(K, 8);
#undef K
}
// dcbf_clean's lines out of the caches first
static void setup_flushed(void) {
    for (uint32_t o = 0; o < SMALL_BYTES; o += 32u) __asm__ volatile("dcbf 0,%0" : : "r"(g_big + o) : "memory");
    __asm__ volatile("sync" : : : "memory");
}

// Generated code: `bytes` of 32-byte lines in g_big, each seven addi (r11 and r12 in turn: two
// chains the 750 runs side by side) and a b to the next line, in order or in a random one; the last
// line returns. r11 and r12 are volatile in both ABIs, so a plain C call runs it.
static void (*volatile g_code_fn)(void);
static void code_make(uint32_t bytes, int scattered) {
    uint32_t lines = bytes / 32u;
    uint32_t *order = malloc(lines * sizeof *order);
    uint32_t *w = (uint32_t *)(void *)g_big;
    g_code_fn = NULL;
    if (order == NULL) {
        return;
    }
    for (uint32_t i = 0; i < lines; i++) order[i] = i;
    uint32_t seed = 54321u;
    for (uint32_t i = lines - 1u; scattered && i > 0; i--) {
        seed = seed * 1664525u + 1013904223u;
        uint32_t j = (seed >> 8) % (i + 1u);
        uint32_t t = order[i];
        order[i] = order[j];
        order[j] = t;
    }
    for (uint32_t k = 0; k < lines; k++) {
        uint32_t *line = w + order[k] * 8u;
        for (uint32_t i = 0; i < 7u; i++) line[i] = (i & 1u) ? 0x398C0001u : 0x396B0001u; // addi r12/r11,+1
        if (k + 1u < lines) {
            int32_t rel = (int32_t)(order[k + 1u] * 32u) - (int32_t)(order[k] * 32u + 28u);
            line[7] = 0x48000000u | ((uint32_t)rel & 0x03FFFFFCu); // b rel
        } else {
            line[7] = 0x4E800020u; // blr
        }
    }
    // the new instructions out of the data cache, the old ones out of the instruction cache
    for (uint32_t o = 0; o < bytes; o += 32u) __asm__ volatile("dcbst 0,%0" : : "r"(g_big + o) : "memory");
    __asm__ volatile("sync" : : : "memory");
    for (uint32_t o = 0; o < bytes; o += 32u) __asm__ volatile("icbi 0,%0" : : "r"(g_big + o) : "memory");
    __asm__ volatile("sync\nisync" : : : "memory");
    g_code_fn = (void (*)(void))(void *)(w + order[0] * 8u);
    free(order);
}
static void k_code(uint32_t n, uint32_t x2) {
    (void)x2;
    for (uint32_t i = 0; i < n && g_code_fn != NULL; i++) g_code_fn();
}
// code_dcbt_k's code: a first line that sets r11 to line 1's address and r12 to k * 32, then lines of
// [dcbt r11,r12 (or a nop)] [addi r11,r11,32] [five addi on r10 and r9 in turn] [b to the next line]
static void code_make_dcbt(uint32_t bytes, uint32_t k) {
    uint32_t lines = bytes / 32u;
    uint32_t *w = (uint32_t *)(void *)g_big;
    uint32_t first = (uint32_t)(uintptr_t)(w + 8);
    w[0] = 0x3D600000u | (first >> 16);         // lis r11,first@h
    w[1] = 0x616B0000u | (first & 0xFFFFu);     // ori r11,r11,first@l
    w[2] = 0x39800000u | ((k * 32u) & 0x7FFFu); // li r12,k*32
    for (uint32_t i = 3; i < 8u; i++) w[i] = 0x60000000u; // nop (falls into line 1)
    for (uint32_t l = 1; l < lines; l++) {
        uint32_t *line = w + l * 8u;
        line[0] = k != 0u ? 0x7C0B622Cu : 0x60000000u; // dcbt r11,r12 / nop
        line[1] = 0x396B0020u;                          // addi r11,r11,32
        for (uint32_t i = 2; i < 7u; i++) line[i] = (i & 1u) ? 0x39290001u : 0x394A0001u; // addi r9/r10,+1
        line[7] = l + 1u < lines ? 0x48000004u : 0x4E800020u; // b next / blr
    }
    for (uint32_t o = 0; o < bytes; o += 32u) __asm__ volatile("dcbst 0,%0" : : "r"(g_big + o) : "memory");
    __asm__ volatile("sync" : : : "memory");
    for (uint32_t o = 0; o < bytes; o += 32u) __asm__ volatile("icbi 0,%0" : : "r"(g_big + o) : "memory");
    __asm__ volatile("sync\nisync" : : : "memory");
    g_code_fn = (void (*)(void))(void *)w;
}
// miss_hits_n: chase_mem's dependent load (an L1 and L2 miss), then n loads from g_mem (L1 hits, none
// depending on the miss), each into a register of its own
#define HITS0 ""
#define HITS1 HITS0 "lwz %[t0],8(%[g])\n"
#define HITS2 HITS1 "lwz %[t1],12(%[g])\n"
#define HITS3 HITS2 "lwz %[t2],16(%[g])\n"
#define HITS4 HITS3 "lwz %[t3],20(%[g])\n"
#define HITS5 HITS4 "lwz %[t4],24(%[g])\n"
#define HITS6 HITS5 "lwz %[t5],28(%[g])\n"
#define HITS7 HITS6 "lwz %[t6],32(%[g])\n"
#define HITS8 HITS7 "lwz %[t7],36(%[g])\n"
#define MISS_HITS(N)                                                                                     \
    static void k_miss_hits_##N(uint32_t n, uint32_t x2) {                                               \
        uint32_t *p = g_chase[2];                                                                        \
        uint32_t t0 = 0, t1 = 0, t2 = 0, t3 = 0, t4 = 0, t5 = 0, t6 = 0, t7 = 0;                         \
        if (x2) {                                                                                        \
            __asm__ volatile(CTR_LOOP(16, "lwz %[p],0(%[p])\n" HITS##N)                                  \
                             : [p] "+b"(p), [t0] "+r"(t0), [t1] "+r"(t1), [t2] "+r"(t2), [t3] "+r"(t3),   \
                               [t4] "+r"(t4), [t5] "+r"(t5), [t6] "+r"(t6), [t7] "+r"(t7)                 \
                             : [g] "b"(g_mem), [n] "r"(n)                                                 \
                             : "ctr", "memory");                                                          \
        } else {                                                                                         \
            __asm__ volatile(CTR_LOOP(8, "lwz %[p],0(%[p])\n" HITS##N)                                   \
                             : [p] "+b"(p), [t0] "+r"(t0), [t1] "+r"(t1), [t2] "+r"(t2), [t3] "+r"(t3),   \
                               [t4] "+r"(t4), [t5] "+r"(t5), [t6] "+r"(t6), [t7] "+r"(t7)                 \
                             : [g] "b"(g_mem), [n] "r"(n)                                                 \
                             : "ctr", "memory");                                                          \
        }                                                                                                \
        g_sink = (uint32_t)(uintptr_t)p + t0 + t1 + t2 + t3 + t4 + t5 + t6 + t7;                         \
    }
#else
// The host's stand-ins: the same amount of work in C, through volatile memory where the PowerPC
// version goes through memory. Their times say nothing about the console.
static void bench_pipeline_leaf(void) {
    g_sink++;
}
static void (*volatile g_leaf)(void) = bench_pipeline_leaf;
#define TIMES(x2) ((x2) ? 2u : 1u)
static void k_add_chain(uint32_t n, uint32_t x2) {
    volatile uint32_t a = 0;
    for (uint32_t i = 0; i < n * 8u * TIMES(x2); i++) a = a + 1u;
}
static void k_add_pairs(uint32_t n, uint32_t x2) {
    volatile uint32_t a = 0, b = 0;
    for (uint32_t i = 0; i < n * 8u * TIMES(x2); i++) {
        a = a + 1u;
        b = b + 1u;
    }
}
static void k_lwz_chain(uint32_t n, uint32_t x2) {
    volatile uint32_t i = 6; // g_mem[6] is 6
    for (uint32_t k = 0; k < n * 8u * TIMES(x2); k++) i = g_mem[i];
}
static void k_lwbrx_chain(uint32_t n, uint32_t x2) {
    volatile uint32_t v = 0;
    for (uint32_t i = 0; i < n * 8u * TIMES(x2); i++) v = __builtin_bswap32(g_mem[2] + v);
}
static void mem_loop(uint32_t n, uint32_t load_index) {
    volatile uint32_t *m = g_mem;
    uint32_t a = 0;
    for (uint32_t i = 0; i < n * 8u; i++) {
        m[2] = a;
        a = m[load_index] + 1u;
    }
    g_sink = a;
}
static void k_st_ld_same(uint32_t n, uint32_t x2) {
    mem_loop(n * TIMES(x2), 2);
}
static void k_st_ld_other(uint32_t n, uint32_t x2) {
    mem_loop(n * TIMES(x2), 4);
}
static void k_st_lbz(uint32_t n, uint32_t x2) {
    mem_loop(n * TIMES(x2), 2);
}
static void k_stwbrx_lwbrx(uint32_t n, uint32_t x2) {
    mem_loop(n * TIMES(x2), 2);
}
static void k_le_float(uint32_t n, uint32_t x2) {
    volatile uint32_t *m = g_mem;
    float s = 0.0f;
    for (uint32_t i = 0; i < n * 16u * TIMES(x2); i++) {
        uint32_t w = __builtin_bswap32(m[3]);
        float f;
        memcpy(&f, &w, sizeof f);
        s += f;
    }
    g_fsink = s;
}
static void k_lfs_plain(uint32_t n, uint32_t x2) {
    volatile float *m = (volatile float *)&g_mem[4];
    float s = 0.0f;
    for (uint32_t i = 0; i < n * 16u * TIMES(x2); i++) s += *m;
    g_fsink = s;
}
static void k_fctiwz(uint32_t n, uint32_t x2) {
    volatile double v = 3.0;
    uint32_t acc = 0;
    for (uint32_t i = 0; i < n * 8u * TIMES(x2); i++) acc += (uint32_t)(int32_t)v;
    g_sink = acc;
}
static void k_adde_chain(uint32_t n, uint32_t x2) {
    volatile uint64_t a = 0;
    for (uint32_t i = 0; i < n * 8u * TIMES(x2); i++) a = a + 0x80000000u;
}
static void k_ctr_move(uint32_t n, uint32_t x2) {
    k_add_chain(n, x2);
}
static void k_divw_chain(uint32_t n, uint32_t x2) {
    volatile uint32_t a = 1000, b = 1;
    for (uint32_t i = 0; i < n * 8u * TIMES(x2); i++) a = a / b;
}
static void k_sync(uint32_t n, uint32_t x2) {
    for (uint32_t i = 0; i < n * TIMES(x2); i++) __atomic_thread_fence(__ATOMIC_SEQ_CST);
}
static void k_eieio(uint32_t n, uint32_t x2) {
    k_sync(n, x2);
}
static void k_isync(uint32_t n, uint32_t x2) {
    k_sync(n, x2);
}
static void k_bl_direct(uint32_t n, uint32_t x2) {
    for (uint32_t i = 0; i < n * TIMES(x2); i++) bench_pipeline_leaf();
}
static void k_bctrl_reg(uint32_t n, uint32_t x2) {
    for (uint32_t i = 0; i < n * TIMES(x2); i++) g_leaf();
}
static void k_bctrl_table(uint32_t n, uint32_t x2) {
    k_bctrl_reg(n, x2);
}
static void k_x86_globals(uint32_t n, uint32_t x2) {
    volatile uint32_t *g = g_globals;
    for (uint32_t i = 0; i < n * TIMES(x2); i++) {
        g[0] = g[0] + g[3];
        g[1] = g[1] ^ g[0];
        g[2] = g[1];
    }
}
static void k_x86_regs(uint32_t n, uint32_t x2) {
    volatile uint32_t sink;
    uint32_t a = 1, c = 2, d = 3;
    for (uint32_t i = 0; i < n * TIMES(x2); i++) {
        a += 4u;
        c ^= a;
        d = c;
    }
    sink = a + c + d;
    (void)sink;
}
static void chase(uint32_t which, uint32_t n, uint32_t x2) {
    const uint32_t *ring = g_chase[which];
    volatile uint32_t i = 0;
    for (uint32_t k = 0; k < n * 8u * TIMES(x2); k++) i = ring[i];
}
// `count` stores of a word, one every `stride` bytes around [g_big, g_big + bytes)
static void store_loop(uint32_t count, uint32_t bytes, uint32_t stride) {
    volatile uint32_t *w = (volatile uint32_t *)(void *)g_big;
    uint32_t o = 0;
    for (uint32_t i = 0; i < count; i++) {
        w[o / 4u] = i;
        o = o + stride < bytes ? o + stride : 0u;
    }
}
static void k_st_burst_l1(uint32_t n, uint32_t x2) {
    volatile uint32_t *l = g_line;
    for (uint32_t i = 0; i < n * 8u * TIMES(x2); i++) l[i & 7u] = i;
}
static void k_st_miss_mem(uint32_t n, uint32_t x2) {
    store_loop(n * 8u * TIMES(x2), BIG_BYTES, 32u);
}
static void k_st_line_mem(uint32_t n, uint32_t x2) {
    store_loop(n * 32u * TIMES(x2), BIG_BYTES, 4u);
}
static void k_dcbz_line_mem(uint32_t n, uint32_t x2) {
    store_loop(n * 32u * TIMES(x2), BIG_BYTES, 4u);
}
static void k_dcbz_l1(uint32_t n, uint32_t x2) {
    store_loop(n * 8u * TIMES(x2), SMALL_BYTES, 32u);
}
static void k_dcbf_dirty(uint32_t n, uint32_t x2) {
    k_dcbz_l1(n, x2);
}
static void k_dcbf_clean(uint32_t n, uint32_t x2) {
    k_dcbz_l1(n, x2);
}
#define setup_flushed NULL
static uint32_t g_code_lines;
static void code_make(uint32_t bytes, int scattered) {
    (void)scattered;
    g_code_lines = bytes / 32u;
}
static void k_code(uint32_t n, uint32_t x2) {
    (void)x2;
    volatile uint32_t a = 0;
    for (uint32_t i = 0; i < n * g_code_lines * 8u; i++) a = a + 1u;
}
static void code_make_dcbt(uint32_t bytes, uint32_t k) {
    (void)k;
    code_make(bytes, 0);
}
#define MISS_HITS(N)                                                                                     \
    static void k_miss_hits_##N(uint32_t n, uint32_t x2) {                                               \
        chase(2, n, x2);                                                                                 \
        for (uint32_t i = 0; i < n * 8u * (x2 ? 2u : 1u) * (N); i++) g_sink += g_mem[2u + (i & 7u)];     \
    }
#endif
MISS_HITS(0)
MISS_HITS(1)
MISS_HITS(2)
MISS_HITS(3)
MISS_HITS(4)
MISS_HITS(5)
MISS_HITS(6)
MISS_HITS(7)
MISS_HITS(8)

static void k_chase_l1(uint32_t n, uint32_t x2) {
    chase(0, n, x2);
}
static void k_chase_l2(uint32_t n, uint32_t x2) {
    chase(1, n, x2);
}
static void k_chase_mem(uint32_t n, uint32_t x2) {
    chase(2, n, x2);
}
static void k_chase_mem2(uint32_t n, uint32_t x2) {
    chase(3, n, x2);
}
static void setup_seq_16k(void) {
    code_make(16u << 10, 0);
}
static void setup_seq_192k(void) {
    code_make(192u << 10, 0);
}
static void setup_seq_4m(void) {
    code_make(BIG_BYTES, 0);
}
static void setup_rnd_16k(void) {
    code_make(16u << 10, 1);
}
static void setup_rnd_192k(void) {
    code_make(192u << 10, 1);
}
static void setup_rnd_4m(void) {
    code_make(BIG_BYTES, 1);
}
static void setup_dcbt_0(void) {
    code_make_dcbt(BIG_BYTES, 0);
}
static void setup_dcbt_1(void) {
    code_make_dcbt(BIG_BYTES, 1);
}
static void setup_dcbt_2(void) {
    code_make_dcbt(BIG_BYTES, 2);
}
static void setup_dcbt_3(void) {
    code_make_dcbt(BIG_BYTES, 3);
}
static void setup_dcbt_4(void) {
    code_make_dcbt(BIG_BYTES, 4);
}

// At the default 250000 iterations, iterations / div keeps a run at a few ms on the console (the
// slowest, code_*_4m, one pass of 4 MB: a few tens of ms), so the interrupts are never off long.
static const Kernel g_kernels[] = {
    {"add_chain", 8, 1, 1, NULL, k_add_chain},
    {"add_pairs", 16, 1, 1, NULL, k_add_pairs},
    {"lwz_chain", 8, 1, 1, NULL, k_lwz_chain},
    {"lwbrx_chain", 8, 1, 1, NULL, k_lwbrx_chain},
    {"st_ld_same", 8, 2, 1, NULL, k_st_ld_same},
    {"st_ld_other", 8, 2, 1, NULL, k_st_ld_other},
    {"st_lbz", 8, 2, 1, NULL, k_st_lbz},
    {"stwbrx_lwbrx", 8, 2, 1, NULL, k_stwbrx_lwbrx},
    {"le_float", 16, 2, 1, NULL, k_le_float},
    {"lfs_plain", 16, 2, 1, NULL, k_lfs_plain},
    {"fctiwz", 8, 2, 1, NULL, k_fctiwz},
    {"adde_chain", 8, 1, 1, NULL, k_adde_chain},
    {"ctr_move", 8, 2, 1, NULL, k_ctr_move},
    {"divw_chain", 8, 8, 1, NULL, k_divw_chain},
    {"sync", 1, 4, 1, NULL, k_sync},
    {"eieio", 1, 4, 1, NULL, k_eieio},
    {"isync", 1, 4, 1, NULL, k_isync},
    {"bl_direct", 1, 1, 1, NULL, k_bl_direct},
    {"bctrl_reg", 1, 1, 1, NULL, k_bctrl_reg},
    {"bctrl_table", 1, 1, 1, NULL, k_bctrl_table},
    {"x86_globals", 3, 1, 1, NULL, k_x86_globals},
    {"x86_regs", 3, 1, 1, NULL, k_x86_regs},
    {"chase_l1", 8, 1, 1, NULL, k_chase_l1},
    {"chase_l2", 8, 4, 1, NULL, k_chase_l2},
    {"chase_mem", 8, 64, 1, NULL, k_chase_mem},
    {"chase_mem2", 8, 64, 1, NULL, k_chase_mem2},
    {"st_burst_l1", 8, 1, 1, NULL, k_st_burst_l1},
    {"st_miss_mem", 8, 64, 1, NULL, k_st_miss_mem},
    {"st_line_mem", 4, 32, 1, NULL, k_st_line_mem},
    {"dcbz_line_mem", 4, 32, 1, NULL, k_dcbz_line_mem},
    {"dcbz_l1", 8, 2, 1, NULL, k_dcbz_l1},
    {"dcbf_dirty", 8, 64, 1, NULL, k_dcbf_dirty},
    {"dcbf_clean", 8, 8, 1, setup_flushed, k_dcbf_clean},
    {"code_seq_16k", 512, 256, 0, setup_seq_16k, k_code},
    {"code_seq_192k", 6144, 16384, 0, setup_seq_192k, k_code},
    {"code_seq_4m", 131072, 1u << 20, 0, setup_seq_4m, k_code},
    {"code_rnd_16k", 512, 256, 0, setup_rnd_16k, k_code},
    {"code_rnd_192k", 6144, 16384, 0, setup_rnd_192k, k_code},
    {"code_rnd_4m", 131072, 1u << 20, 0, setup_rnd_4m, k_code},
    {"code_dcbt_0", 131072, 1u << 20, 0, setup_dcbt_0, k_code},
    {"code_dcbt_1", 131072, 1u << 20, 0, setup_dcbt_1, k_code},
    {"code_dcbt_2", 131072, 1u << 20, 0, setup_dcbt_2, k_code},
    {"code_dcbt_3", 131072, 1u << 20, 0, setup_dcbt_3, k_code},
    {"code_dcbt_4", 131072, 1u << 20, 0, setup_dcbt_4, k_code},
    {"miss_hits_0", 8, 64, 1, NULL, k_miss_hits_0},
    {"miss_hits_1", 8, 64, 1, NULL, k_miss_hits_1},
    {"miss_hits_2", 8, 64, 1, NULL, k_miss_hits_2},
    {"miss_hits_3", 8, 64, 1, NULL, k_miss_hits_3},
    {"miss_hits_4", 8, 64, 1, NULL, k_miss_hits_4},
    {"miss_hits_5", 8, 64, 1, NULL, k_miss_hits_5},
    {"miss_hits_6", 8, 64, 1, NULL, k_miss_hits_6},
    {"miss_hits_7", 8, 64, 1, NULL, k_miss_hits_7},
    {"miss_hits_8", 8, 64, 1, NULL, k_miss_hits_8},
};

// A ring of pointers over `bytes` at `buf` (32-byte aligned), one a 32-byte line, in a random order
// (an LCG's shuffle), so neither the next line nor a stride is predictable.
static int make_ring(uint32_t *buf, uint32_t bytes) {
    uint32_t lines = bytes / 32u;
    uint32_t *order = malloc(lines * sizeof *order);
    if (order == NULL) {
        return 0;
    }
    for (uint32_t i = 0; i < lines; i++) order[i] = i;
    uint32_t seed = 12345u;
    for (uint32_t i = lines - 1u; i > 0; i--) {
        seed = seed * 1664525u + 1013904223u;
        uint32_t j = (seed >> 8) % (i + 1u);
        uint32_t t = order[i];
        order[i] = order[j];
        order[j] = t;
    }
    for (uint32_t i = 0; i < lines; i++) {
        uint32_t from = order[i], to = order[(i + 1u) % lines];
#if BENCH_PPC
        buf[from * 8u] = (uint32_t)(uintptr_t)&buf[to * 8u];
#else
        buf[from * 8u] = to * 8u; // the host's pointers do not fit a word: the next line's index
#endif
    }
    free(order);
    return 1;
}
static uint32_t *ring_alloc(uint32_t bytes) {
    uint8_t *raw = malloc(bytes + 32u);
    if (raw == NULL) {
        return NULL;
    }
    g_ring_raw[g_rings++] = raw;
    uint32_t *buf = (uint32_t *)(void *)(raw + (32u - ((uintptr_t)raw & 31u)));
    return make_ring(buf, bytes) ? buf : NULL;
}

// The stores' and the generated code's buffer: executable (Linux maps it so; the Wii's MEM1 is
// all executable), kept to the end of the run.
static uint8_t *big_alloc(void) {
#if defined(__linux__)
    void *m = mmap(NULL, BIG_BYTES, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return m == MAP_FAILED ? NULL : m;
#else
    uint8_t *raw = malloc(BIG_BYTES + 128u);
    return raw == NULL ? NULL : raw + (128u - ((uintptr_t)raw & 127u));
#endif
}

static FILE *g_out;
static void emit(const char *fmt, ...) {
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    fputs(line, stdout);
    fflush(stdout);
    if (g_out != NULL) {
        fputs(line, g_out);
        fflush(g_out);
    }
}

// The kernel's best of 3 runs of n iterations (after one of n/8 to warm up), in cycles. The Wii
// runs it with the interrupts off: no retrace or IPC handler in the time or in the caches.
static uint64_t time_kernel(const Kernel *k, uint32_t n, uint32_t x2) {
    k->run(n / 8u > 0u ? n / 8u : 1u, x2);
    uint64_t best = UINT64_MAX;
    for (int rep = 0; rep < 3; rep++) {
#if defined(__wii__)
        uint32_t level = IRQ_Disable();
#endif
        uint64_t t0 = ticks_now();
        k->run(n, x2);
        uint64_t t = ticks_now() - t0;
#if defined(__wii__)
        IRQ_Restore(level);
#endif
        best = t < best ? t : best;
    }
    return best * CYCLES_PER_TICK;
}

static int finish(int code) {
    if (g_out != NULL) {
        fclose(g_out);
        g_out = NULL;
    }
#if defined(__wii__)
    wl_platform_log_flush();
    uint64_t until = wl_platform_time_ms() + 8000u; // time to read the screen
    while (wl_platform_time_ms() < until) {
    }
    wl_platform_exit(WL_EXIT_LOADER);
#endif
    return code;
}

int main(int argc, char **argv) {
    wl_platform_system_init();
#if defined(__wii__)
    wl_platform_log_init(NULL);
    (void)wl_platform_console_start();
#endif
    // the configuration words out of the way of the two positional arguments
    WlCpuTune tune = {.dcfa_keep = true};
    bool tuning = false;
    const char *pos[2] = {NULL, NULL};
    uint32_t npos = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        bool *flag = strcmp(a, "l2fast") == 0     ? &tune.l2_fast
                     : strcmp(a, "l2bco") == 0    ? &tune.l2_bco
                     : strcmp(a, "l2libogc") == 0 ? &tune.l2_libogc
                     : strcmp(a, "spd0") == 0     ? &tune.spd0
                                                  : NULL;
        if (flag != NULL) {
            *flag = true;
            tuning = true;
        } else if (strcmp(a, "dcfa0") == 0) {
            tune.dcfa_keep = false;
            tuning = true;
        } else if (npos < 2u) {
            pos[npos++] = a;
        }
    }
    if (tune.l2_bco || tune.l2_libogc) {
        tune.l2_fast = true;
    }
    uint32_t iters = pos[0] != NULL ? (uint32_t)strtoul(pos[0], NULL, 10) : 250000u;
    if (iters < 64u || iters > 100000000u) {
        fprintf(stderr, "usage: %s [iterations 64..1e8] [output file] [l2fast l2bco l2libogc dcfa0 spd0]\n", argv[0]);
        return finish(2);
    }
    const char *out_path = pos[1];
#if defined(__wii__)
    if (wl_platform_fs_mount(WL_DEVICE_SD) == WL_OK) {
        out_path = "sd:/wl_pipeline.txt";
    }
#endif
    if (out_path != NULL) {
        g_out = fopen(out_path, "w");
    }
    g_mem[0] = (uint32_t)(uintptr_t)&g_mem[0];
    g_mem[1] = __builtin_bswap32((uint32_t)(uintptr_t)&g_mem[1]);
    g_mem[3] = 0x0000803Fu; // 1.0f, little-endian
    g_mem[4] = 0x3F800000u;
    g_mem[5] = 0x3F800000u;
#if BENCH_PPC
    g_mem[6] = 0x3F800000u;
    g_mem[7] = 0x3F800000u;
    g_mem[16] = (uint32_t)(uintptr_t)bench_pipeline_leaf;
#else
    g_mem[6] = 6u;
#endif
    // the big buffer first, then the MEM1 rings (malloc: MEM1 while it lasts), then MEM2's from
    // the top of its arena (wl_platform_mem_region; the bottom 16 MB stays malloc's spill)
    g_big = big_alloc();
    static const uint32_t ring_bytes[3] = {16u << 10, 192u << 10, 8u << 20};
    for (uint32_t i = 0; i < 3 && g_big != NULL; i++) {
        g_chase[i] = ring_alloc(ring_bytes[i]);
    }
    void *mem2 = NULL;
    size_t mem2_size = 0;
    (void)wl_platform_mem_region_limit(WL_MEM2, 16u << 20);
    if (wl_platform_mem_region(WL_MEM2, &mem2, &mem2_size) == WL_OK && mem2_size >= (8u << 20) + 32u) {
        uint32_t *buf = (uint32_t *)(void *)((uint8_t *)mem2 + ((32u - ((uintptr_t)mem2 & 31u)) & 31u));
        g_chase[3] = make_ring(buf, 8u << 20) ? buf : NULL;
    }
    if (g_big == NULL || g_chase[0] == NULL || g_chase[1] == NULL || g_chase[2] == NULL || g_chase[3] == NULL) {
        emit("bench_pipeline: no memory for the buffers (big %p, rings %p %p %p, MEM2 %p)\n", (void *)g_big,
             (void *)g_chase[0], (void *)g_chase[1], (void *)g_chase[2], (void *)g_chase[3]);
        return finish(1);
    }

    emit("bench_pipeline: %u iterations, %s, %u cycles a time base tick\n", (unsigned)iters,
         BENCH_PPC ? "PowerPC" : "C stand-ins", (unsigned)CYCLES_PER_TICK);
    if (tuning) {
        WlCpuTuneReport tuned;
        char text[480];
        (void)wl_platform_cpu_tune(&tune, &tuned);
        wl_cpu_tune_text(&tune, &tuned, text, sizeof text);
        emit("%.150s\n", text);
        if (strlen(text) > 150u) {
            emit("  %.150s\n", text + 150);
        }
        if (strlen(text) > 300u) {
            emit("  %.150s\n", text + 300);
        }
    }
    emit("buffers: code/stores %p, rings %p %p %p, MEM2 ring %p\n", (void *)g_big, (void *)g_chase[0],
         (void *)g_chase[1], (void *)g_chase[2], (void *)g_chase[3]);
    emit("a 750 reads add_chain 1.00, add_pairs 0.50, lwz_chain 2.00 net/op\n");
    emit("%-14s %13s %9s %9s\n", "kernel", "cyc/iter", "raw/op", "net/op");
    size_t count = sizeof g_kernels / sizeof g_kernels[0];
    for (size_t i = 0; i < count; i++) {
        const Kernel *k = &g_kernels[i];
        uint32_t n = iters / k->div > 0u ? iters / k->div : 1u;
        if (k->setup != NULL) {
            k->setup();
        }
        uint64_t c1 = time_kernel(k, n, 0);
        uint64_t c2 = k->twice ? time_kernel(k, n, 1) : 0u;
        // hundredths of a cycle
        uint64_t per_iter = c1 * 100u / n;
        uint64_t raw = per_iter / k->ops;
        uint64_t net = !k->twice ? raw : c2 > c1 ? (c2 - c1) * 100u / n / k->ops : 0u;
        emit("%-14s %10u.%02u %6u.%02u %6u.%02u\n", k->name, (unsigned)(per_iter / 100u), (unsigned)(per_iter % 100u),
             (unsigned)(raw / 100u), (unsigned)(raw % 100u), (unsigned)(net / 100u), (unsigned)(net % 100u));
    }
    emit("done: %u kernels\n", (unsigned)count);
    for (uint32_t i = 0; i < g_rings; i++) free(g_ring_raw[i]);
    return finish(0);
}
