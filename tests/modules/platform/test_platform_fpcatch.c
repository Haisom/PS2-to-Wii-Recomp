// SPDX-License-Identifier: MIT
// The floating-point catcher (wl/platform/fpcatch.h). On every host: the FPSCR's decode into kinds,
// the record (the first events of each site kept, every one counted, sites beyond the table counted),
// the log's lines and that nothing is armed off the Wii. Where the processor is a 32-bit PowerPC (the
// ppc-be build under qemu, which models FPSCR[VE] and the precise mode: a SIGFPE at the excepting
// instruction, its target register unchanged): wl_fpcatch_fpscr_take's read and clear after each
// kind of invalid operation, and the console handler's round trip on a real trap (enabled with
// feenableexcept, glibc's prctl(PR_SET_FPEXC, precise)): the address, the kind, the target left as it
// was, and the retry with VE clear giving the default result.
#define _GNU_SOURCE
#include <stdint.h>
#include <string.h>

#include "greatest.h"
#include "wl/platform/fpcatch.h"

static char g_lines[16][320];
static unsigned g_line_count;

static void sink(void *user, WlLogLevel level, const char *tag, const char *line) {
    (void)user;
    (void)level;
    (void)tag;
    if (strncmp(line, "fpcatch:", 8) != 0 && strstr(line, "fpcatch:") == NULL) {
        return;
    }
    if (g_line_count < 16u) {
        snprintf(g_lines[g_line_count], sizeof g_lines[0], "%s", line);
    }
    g_line_count++;
}

static void capture(void) {
    g_line_count = 0;
    wl_log_set_sink(sink, NULL);
}

static void release(void) {
    wl_log_set_sink(NULL, NULL);
}

TEST kinds_follow_the_fpscr_bits(void) {
    ASSERT_EQ_FMT(WL_FPCATCH_K_ISI, wl_fpcatch_kinds(0xe0800080u), "%x"); // (qemu's after fsub inf,inf)
    ASSERT_EQ_FMT(WL_FPCATCH_K_IMZ, wl_fpcatch_kinds(WL_FPSCR_VX | WL_FPSCR_VXIMZ), "%x");
    ASSERT_EQ_FMT(WL_FPCATCH_K_ZDZ, wl_fpcatch_kinds(WL_FPSCR_VXZDZ), "%x");
    ASSERT_EQ_FMT(WL_FPCATCH_K_IDI, wl_fpcatch_kinds(WL_FPSCR_VXIDI), "%x");
    ASSERT_EQ_FMT(WL_FPCATCH_K_SQRT, wl_fpcatch_kinds(WL_FPSCR_VXSQRT), "%x");
    ASSERT_EQ_FMT(WL_FPCATCH_K_CVI | WL_FPCATCH_K_SNAN, wl_fpcatch_kinds(WL_FPSCR_VXCVI | WL_FPSCR_VXSNAN), "%x");
    ASSERT_EQ_FMT(WL_FPCATCH_K_VC, wl_fpcatch_kinds(WL_FPSCR_VXVC), "%x");
    ASSERT_EQ_FMT(WL_FPCATCH_K_SOFT, wl_fpcatch_kinds(WL_FPSCR_VXSOFT), "%x");
    // ZX is this operation's only with ZE set; OX, UX, XX never are
    ASSERT_EQ_FMT(0u, wl_fpcatch_kinds(WL_FPSCR_ZX | WL_FPSCR_OX | WL_FPSCR_UX | WL_FPSCR_XX | WL_FPSCR_FX), "%x");
    ASSERT_EQ_FMT(WL_FPCATCH_K_ZX, wl_fpcatch_kinds(WL_FPSCR_ZX | WL_FPSCR_ZE | WL_FPSCR_VE), "%x");
    PASS();
}

TEST kind_names_join_and_fit(void) {
    char b[64];
    ASSERT_EQ(7u, wl_fpcatch_kind_name(WL_FPCATCH_K_ISI, b, sizeof b));
    ASSERT_STR_EQ("inf-inf", b);
    (void)wl_fpcatch_kind_name(WL_FPCATCH_K_SNAN | WL_FPCATCH_K_IMZ, b, sizeof b);
    ASSERT_STR_EQ("snan+0*inf", b);
    (void)wl_fpcatch_kind_name(0, b, sizeof b);
    ASSERT_STR_EQ("none", b);
    (void)wl_fpcatch_kind_name(WL_FPCATCH_K_CVI | WL_FPCATCH_K_ZX, b, sizeof b);
    ASSERT_STR_EQ("to-int+x/0", b);
    char small[6];
    (void)wl_fpcatch_kind_name(WL_FPCATCH_K_ZDZ | WL_FPCATCH_K_SQRT, small, sizeof small);
    ASSERT_STR_EQ("0/0", small); // (what fits, whole names only)
    PASS();
}

TEST event_line_names_the_site_and_its_callers(void) {
    WlFpcatchEvent e = {.pc = 0x800a1234u, .fpscr = 0xe0800080u, .flags = 0, .thread = 0x80123450u, .chain_n = 3,
                        .chain = {0x800a1100u, 0x800b2000u, 0x800c3000u}};
    char line[256];
    (void)wl_fpcatch_event_line(&e, 1, 7, line, sizeof line);
    ASSERT_STR_EQ("pc 800a1234 inf-inf (fpscr e0800080) #1 of 7 here, thread 80123450; callers 800a1100 800b2000 800c3000",
                  line);
    e.flags = WL_FPCATCH_F_LATE;
    e.chain_n = 0;
    e.fpscr = WL_FPSCR_VXZDZ | WL_FPSCR_VX;
    (void)wl_fpcatch_event_line(&e, 2, 2, line, sizeof line);
    ASSERT_STR_EQ("pc 800a1234 0/0 (fpscr 20200000, late) #2 of 2 here, thread 80123450; callers none", line);
    char tiny[24];
    size_t n = wl_fpcatch_event_line(&e, 2, 2, tiny, sizeof tiny);
    ASSERT(n < sizeof tiny);
    ASSERT_EQ(n, strlen(tiny));
    PASS();
}

TEST record_keeps_the_first_of_each_site_and_counts_all(void) {
    wl_fpcatch_reset();
    uint32_t chain[2] = {0x80001000u, 0x80002000u};
    for (uint32_t i = 0; i < 10u; i++) {
        wl_fpcatch_record(0x80010000u, WL_FPSCR_VX | WL_FPSCR_VXISI, 0, 1, chain, 2);
    }
    wl_fpcatch_record(0x80020000u, WL_FPSCR_VX | WL_FPSCR_VXIMZ, 0, 2, chain, 1);
    wl_fpcatch_record(0x80020000u, WL_FPSCR_VX | WL_FPSCR_VXZDZ, 0, 2, chain, 1);
    WlFpcatchStats st;
    wl_fpcatch_stats(&st);
    ASSERT_EQ(12u, st.events);
    ASSERT_EQ(2u, st.sites);
    ASSERT_EQ(0u, st.beyond);
    capture();
    wl_fpcatch_log("t", false);
    release();
    // 4 of the first site, 2 of the second, then the counts (the busiest first)
    ASSERT_EQ(WL_FPCATCH_PER_SITE + 2u + 1u, g_line_count);
    ASSERT(strstr(g_lines[0], "pc 80010000 inf-inf") != NULL);
    ASSERT(strstr(g_lines[0], "#1 of 10 here") != NULL);
    ASSERT(strstr(g_lines[3], "#4 of 10 here") != NULL);
    ASSERT(strstr(g_lines[4], "pc 80020000 0*inf") != NULL);
    ASSERT(strstr(g_lines[5], "pc 80020000 0/0") != NULL);
    ASSERT(strstr(g_lines[6], "12 invalid operations at 2 sites (0 beyond the table)") != NULL);
    ASSERT(strstr(g_lines[6], "by site: 80010000 x10 inf-inf 80020000 x2 0/0+0*inf") != NULL);
    // nothing new: nothing logged; one more at a full site: the counts line alone
    capture();
    wl_fpcatch_log("t", false);
    ASSERT_EQ(0u, g_line_count);
    wl_fpcatch_record(0x80010000u, WL_FPSCR_VX | WL_FPSCR_VXISI, 0, 1, chain, 2);
    wl_fpcatch_log("t", false);
    release();
    ASSERT_EQ(1u, g_line_count);
    ASSERT(strstr(g_lines[0], "13 invalid operations at 2 sites") != NULL);
    PASS();
}

TEST sites_beyond_the_table_are_counted(void) {
    wl_fpcatch_reset();
    for (uint32_t i = 0; i < WL_FPCATCH_SITES + 5u; i++) {
        wl_fpcatch_record(0x80100000u + i * 4u, WL_FPSCR_VXCVI, 0, 0, NULL, 0);
    }
    WlFpcatchStats st;
    wl_fpcatch_stats(&st);
    ASSERT_EQ(WL_FPCATCH_SITES + 5u, st.events);
    ASSERT_EQ(WL_FPCATCH_SITES, st.sites);
    ASSERT_EQ(5u, st.beyond);
    capture();
    wl_fpcatch_log("t", false);
    release();
    ASSERT_EQ(WL_FPCATCH_SITES + 1u, g_line_count);
    wl_fpcatch_reset();
    PASS();
}

TEST nothing_is_armed_off_the_wii(void) {
#if !defined(__wii__)
    ASSERT_EQ(WL_ERR_UNSUPPORTED, wl_fpcatch_install(WL_FPCATCH_VE));
    ASSERT_EQ(0u, wl_fpcatch_enables());
    wl_fpcatch_thread_arm(); // (nothing)
    WlFpcatchStats st;
    wl_fpcatch_stats(&st);
    ASSERT_EQ(0u, st.threads_armed);
#endif
    ASSERT_EQ(WL_OK, wl_fpcatch_install(0));
    // off and nothing caught: the status report's call logs nothing, the final one too
    wl_fpcatch_reset();
    capture();
    wl_fpcatch_log("t", false);
    wl_fpcatch_log("t", true);
    release();
    ASSERT_EQ(0u, g_line_count);
    PASS();
}

#if defined(__powerpc__) && !defined(__powerpc64__) && !defined(__wii__)
#include <fenv.h>
#include <signal.h>
#include <ucontext.h>

// One instruction each, at the function's first address (the excepting instruction's)
double fpc_sub(double a, double b);
double fpc_mul(double a, double b);
double fpc_div(double a, double b);
double fpc_add(double a, double b);
double fpc_toint(double a, double b);
double fpc_rsqrte(double a, double b);
__asm__(".text\n"
        ".globl fpc_sub\n fpc_sub:\n fsub 1,1,2\n blr\n"
        ".globl fpc_mul\n fpc_mul:\n fmul 1,1,2\n blr\n"
        ".globl fpc_div\n fpc_div:\n fdiv 1,1,2\n blr\n"
        ".globl fpc_add\n fpc_add:\n fadd 1,1,2\n blr\n"
        ".globl fpc_toint\n fpc_toint:\n fctiwz 1,1\n blr\n"
        ".globl fpc_rsqrte\n fpc_rsqrte:\n frsqrte 1,1\n blr\n");

typedef double (*Op)(double, double);

static uint64_t bits(double d) {
    uint64_t u;
    memcpy(&u, &d, 8);
    return u;
}

static double from_bits(uint64_t u) {
    double d;
    memcpy(&d, &u, 8);
    return d;
}

static uint32_t fpscr_now(void) {
    double d;
    __asm__ volatile("mffs %0" : "=f"(d));
    return (uint32_t)bits(d);
}

static void fpscr_zero(void) {
    __asm__ volatile("mtfsf 0xff,%0" : : "f"(0.0));
}

static const struct {
    Op op;
    const char *name;
    uint64_t a, b;
    uint32_t kinds;
    uint64_t retry; // the default result (fctiwz: the integer image in the low word)
} k_ops[] = {
    {fpc_sub, "sub", 0x7ff0000000000000ull, 0x7ff0000000000000ull, WL_FPCATCH_K_ISI, 0x7ff8000000000000ull},
    {fpc_mul, "mul", 0x0000000000000000ull, 0x7ff0000000000000ull, WL_FPCATCH_K_IMZ, 0x7ff8000000000000ull},
    {fpc_div, "div0", 0x0000000000000000ull, 0x8000000000000000ull, WL_FPCATCH_K_ZDZ, 0x7ff8000000000000ull},
    {fpc_div, "divinf", 0xfff0000000000000ull, 0x7ff0000000000000ull, WL_FPCATCH_K_IDI, 0x7ff8000000000000ull},
    {fpc_add, "snan", 0x7ff4000000000000ull, 0x3ff0000000000000ull, WL_FPCATCH_K_SNAN, 0x7ffc000000000000ull},
    {fpc_toint, "toint", 0x7ff8000000000000ull, 0, WL_FPCATCH_K_CVI, 0x80000000ull},
    {fpc_rsqrte, "rsqrte", 0xbff0000000000000ull, 0, WL_FPCATCH_K_SQRT, 0x7ff8000000000000ull},
};

TEST take_reads_each_kind_and_clears_it(void) {
    for (size_t i = 0; i < WL_ARRAY_COUNT(k_ops); i++) {
        fpscr_zero();
        volatile double third = 1.0 / 3.0; // (XX, inexact: a sticky bit take keeps)
        (void)third;
        uint32_t before = fpscr_now();
        double r = k_ops[i].op(from_bits(k_ops[i].a), from_bits(k_ops[i].b));
        if ((k_ops[i].retry >> 32) != 0) {
            ASSERT_EQ_FMTm(k_ops[i].name, k_ops[i].retry, bits(r), "%llx");
        } else {
            ASSERT_EQ_FMTm(k_ops[i].name, k_ops[i].retry, bits(r) & 0xffffffffull, "%llx");
        }
        uint32_t image = wl_fpcatch_fpscr_take();
        uint32_t after = fpscr_now();
        ASSERT_EQ_FMTm(k_ops[i].name, k_ops[i].kinds, wl_fpcatch_kinds(image), "%x");
        ASSERTm(k_ops[i].name, (image & (WL_FPSCR_FX | WL_FPSCR_VX)) == (WL_FPSCR_FX | WL_FPSCR_VX));
        ASSERT_EQ_FMTm(k_ops[i].name, 0u, image & 0x0000f00fu, "%x"); // (fields 4 and 7 not read)
        // after: every VX bit and FX clear, FEX and VX 0; XX kept if the operation or the third set it
        ASSERT_EQ_FMTm(k_ops[i].name, 0u,
                       after & (WL_FPSCR_FX | WL_FPSCR_FEX | WL_FPSCR_VX | 0x01f80000u | WL_FPSCR_VXSOFT |
                                WL_FPSCR_VXSQRT | WL_FPSCR_VXCVI),
                       "%x");
        ASSERT_EQ_FMTm(k_ops[i].name, (image | before) & WL_FPSCR_XX, after & WL_FPSCR_XX, "%x");
    }
    fpscr_zero();
    PASS();
}

// The console handler's round trip, in a signal handler: the trap's address and kind recorded, the
// target found unchanged, VE and the VX bits cleared in the saved FPSCR, the instruction run again
static volatile uint32_t g_trap_pc, g_trap_fpscr, g_traps;
static volatile uint64_t g_trap_f1;

static void on_fpe(int sig, siginfo_t *si, void *uc_) {
    ucontext_t *uc = uc_;
    (void)sig;
    (void)si;
    uint32_t nip = (uint32_t)uc->uc_mcontext.uc_regs->gregs[32];
    uint64_t fpscr;
    memcpy(&fpscr, &uc->uc_mcontext.uc_regs->fpregs.fpscr, 8);
    g_trap_pc = nip;
    g_trap_fpscr = (uint32_t)fpscr;
    g_trap_f1 = bits(uc->uc_mcontext.uc_regs->fpregs.fpregs[1]);
    g_traps++;
    uint32_t chain[1] = {(uint32_t)uc->uc_mcontext.uc_regs->gregs[36]}; // (LR)
    wl_fpcatch_record(nip, (uint32_t)fpscr, 0, 0, chain, 1);
    // what the console's program entry does: the exception bits cleared (take), VE and ZE off
    fpscr &= ~(uint64_t)(WL_FPSCR_FX | WL_FPSCR_FEX | WL_FPSCR_VX | 0x01f80000u | WL_FPSCR_VXSOFT |
                         WL_FPSCR_VXSQRT | WL_FPSCR_VXCVI | WL_FPSCR_VE | WL_FPSCR_ZE);
    memcpy(&uc->uc_mcontext.uc_regs->fpregs.fpscr, &fpscr, 8);
}

TEST a_real_trap_names_the_instruction_and_the_retry_gives_the_default(void) {
    struct sigaction sa, old;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fpe;
    sa.sa_flags = SA_SIGINFO;
    ASSERT_EQ(0, sigaction(SIGFPE, &sa, &old));
    wl_fpcatch_reset();
    for (size_t i = 0; i < WL_ARRAY_COUNT(k_ops); i++) {
        fpscr_zero();
        ASSERT(feenableexcept(FE_INVALID) != -1); // (VE and the precise mode)
        ASSERT((fpscr_now() & WL_FPSCR_VE) != 0u);
        g_traps = 0;
        double r = k_ops[i].op(from_bits(k_ops[i].a), from_bits(k_ops[i].b));
        uint32_t ve = fpscr_now() & WL_FPSCR_VE;
        (void)fedisableexcept(FE_ALL_EXCEPT);
        ASSERT_EQ_FMTm(k_ops[i].name, 1u, g_traps, "%u");
        ASSERT_EQ_FMTm(k_ops[i].name, (uint32_t)(uintptr_t)k_ops[i].op, g_trap_pc, "%x");
        ASSERT_EQ_FMTm(k_ops[i].name, k_ops[i].kinds, wl_fpcatch_kinds(g_trap_fpscr), "%x");
        ASSERTm(k_ops[i].name, (g_trap_fpscr & (WL_FPSCR_FEX | WL_FPSCR_VE)) == (WL_FPSCR_FEX | WL_FPSCR_VE));
        ASSERT_EQ_FMTm(k_ops[i].name, k_ops[i].a, g_trap_f1, "%llx"); // (VE = 1: frD unchanged, PEM table 3-12)
        if ((k_ops[i].retry >> 32) != 0) {
            ASSERT_EQ_FMTm(k_ops[i].name, k_ops[i].retry, bits(r), "%llx");
        } else {
            ASSERT_EQ_FMTm(k_ops[i].name, k_ops[i].retry, bits(r) & 0xffffffffull, "%llx");
        }
        ASSERT_EQ_FMTm(k_ops[i].name, 0u, ve, "%x"); // (the retry ran with VE off)
    }
    fpscr_zero();
    ASSERT_EQ(0, sigaction(SIGFPE, &old, NULL));
    WlFpcatchStats st;
    wl_fpcatch_stats(&st);
    ASSERT_EQ(WL_ARRAY_COUNT(k_ops), st.events);
    ASSERT_EQ(WL_ARRAY_COUNT(k_ops) - 1u, st.sites); // (two divisions at one site)
    capture();
    wl_fpcatch_log("t", false);
    release();
    ASSERT(strstr(g_lines[0], "inf-inf") != NULL);
    wl_fpcatch_reset();
    PASS();
}
#endif

SUITE(fpcatch_suite) {
    RUN_TEST(kinds_follow_the_fpscr_bits);
    RUN_TEST(kind_names_join_and_fit);
    RUN_TEST(event_line_names_the_site_and_its_callers);
    RUN_TEST(record_keeps_the_first_of_each_site_and_counts_all);
    RUN_TEST(sites_beyond_the_table_are_counted);
    RUN_TEST(nothing_is_armed_off_the_wii);
#if defined(__powerpc__) && !defined(__powerpc64__) && !defined(__wii__)
    RUN_TEST(take_reads_each_kind_and_clears_it);
    RUN_TEST(a_real_trap_names_the_instruction_and_the_retry_gives_the_default);
#endif
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(fpcatch_suite);
    GREATEST_MAIN_END();
}
