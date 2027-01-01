// SPDX-License-Identifier: MIT
// The crash report: when a CPU exception reaches libogc's panic handler (a data or instruction
// access fault, an alignment or program exception), the exception, the registers and the return
// addresses up the stack are written to the EXI UART (SYS_Report: Dolphin's OSREPORT log), and
// the last lines of the log ring after them, before libogc's own panic screen. Without it a crash
// under Dolphin's batch mode shows nothing: the panic screen reloads, and Dolphin exits with the
// emulation. Feed the addresses to addr2line (or the ELF's map) for the functions.
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <ogc/cache.h>
#include <ogc/system.h>
#include <tuxedo/ppc/exception.h>

#include "wl/platform/backtrace.h"
#include "wl/platform/net_stream.h"
#include "wl/platform/platform.h"

#define CALLER_DEPTH 24u
#define LOG_TAIL 12u

static PPCExcptPanicFn g_previous;

// The mailbox: "WLCRASH1", the text's length (a word), the text (wl_platform_crash_mailbox)
#define MAILBOX_HEAD 12u
static char *g_box;
static uint32_t g_box_bytes, g_box_used;

void __reload(void); // (libogc: to the loader's stub, or a reset)

// one piece of the report: to the UART (Dolphin's OSREPORT) and into the mailbox
static void say(const char *fmt, ...) {
    char piece[256];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(piece, sizeof piece, fmt, args);
    va_end(args);
    if (n < 0) {
        return;
    }
    if ((size_t)n >= sizeof piece) {
        n = (int)sizeof piece - 1;
    }
    SYS_Report("%s", piece);
    if (g_box != NULL && g_box_used + (uint32_t)n < g_box_bytes - MAILBOX_HEAD) {
        memcpy(g_box + MAILBOX_HEAD + g_box_used, piece, (size_t)n);
        g_box_used += (uint32_t)n;
    }
}

void wl_platform_crash_mailbox(void *at, uint32_t bytes) {
    g_box = bytes > MAILBOX_HEAD + 64u ? (char *)at : NULL;
    g_box_bytes = bytes;
}

uint32_t wl_platform_crash_mailbox_take(void *at, uint32_t bytes, char *out, uint32_t size) {
    const char *box = (const char *)at;
    uint32_t n;
    if (out != NULL && size != 0u) {
        out[0] = '\0';
    }
    if (box == NULL || bytes <= MAILBOX_HEAD || memcmp(box, "WLCRASH1", 8) != 0) {
        return 0u;
    }
    memcpy(&n, box + 8, 4);
    if (n > bytes - MAILBOX_HEAD) {
        n = bytes - MAILBOX_HEAD;
    }
    if (out != NULL && size != 0u) {
        uint32_t k = n < size - 1u ? n : size - 1u;
        memcpy(out, box + MAILBOX_HEAD, k);
        out[k] = '\0';
    }
    memset((void *)box, 0, 8); // (the mark: taken)
    DCFlushRange((void *)box, 32);
    return n;
}

static const char *exception_name(unsigned exid) {
    switch (exid) {
    case PPC_EXCPT_RESET: return "reset";
    case PPC_EXCPT_MCHK: return "machine check";
    case PPC_EXCPT_DSI: return "data access (DSI)";
    case PPC_EXCPT_ISI: return "instruction access (ISI)";
    case PPC_EXCPT_ALIGN: return "alignment";
    case PPC_EXCPT_UNDEF: return "program";
    case PPC_EXCPT_FPU: return "floating point unavailable";
    case PPC_EXCPT_TRACE: return "trace";
    case PPC_EXCPT_BKPT: return "breakpoint";
    default: return "exception";
    }
}

static void crash_report(unsigned exid, PPCContext *ctx) {
    uint32_t dar, dsisr;
    const char *lines[LOG_TAIL];
    uint32_t count, index;
    uint32_t callers[CALLER_DEPTH + 1u];

    __asm__ volatile("mfspr %0, 19" : "=r"(dar));
    __asm__ volatile("mfspr %0, 18" : "=r"(dsisr));
    g_box_used = 0;
    say("\n*** CRASH: %s exception (%u) at %08x\n", exception_name(exid), exid, (unsigned)ctx->pc);
    say("  lr %08x  msr %08x  cr %08x  ctr %08x  dar %08x  dsisr %08x\n", (unsigned)ctx->lr,
        (unsigned)ctx->msr, (unsigned)ctx->cr, (unsigned)ctx->ctr, (unsigned)dar, (unsigned)dsisr);
    for (index = 0; index < 32; index += 4)
        say("  r%-2u %08x %08x %08x %08x\n", (unsigned)index, (unsigned)ctx->gpr[index],
            (unsigned)ctx->gpr[index + 1], (unsigned)ctx->gpr[index + 2], (unsigned)ctx->gpr[index + 3]);
    // the callers: the link register, then the return addresses up the frame chain
    count = wl_platform_backtrace_from(ctx->gpr[1], ctx->lr, callers, CALLER_DEPTH + 1u);
    say("  callers:");
    for (index = 0; index < count; index++)
        say(" %08x", (unsigned)callers[index]);
    say("\n");
    count = wl_platform_log_tail(lines, LOG_TAIL);
    if (count) {
        say("  the log's last %u lines:\n", (unsigned)count);
        for (index = 0; index < count; index++)
            say("    %s\n", lines[index]);
    }
    if (g_box != NULL) {
        memcpy(g_box, "WLCRASH1", 8);
        memcpy(g_box + 8, &g_box_used, 4);
        DCFlushRange(g_box, MAILBOX_HEAD + g_box_used);
        // a run watched over the network: back to the loader for the next one, the report in the mailbox
        if (wl_net_stream_active())
            __reload();
    }
    if (g_previous)
        g_previous(exid, ctx);
}

void wl_platform_crash_report_install(void) {
    if (PPCExcptCurPanicFn == crash_report)
        return;
    g_previous = PPCExcptCurPanicFn;
    PPCExcptCurPanicFn = crash_report;
}
