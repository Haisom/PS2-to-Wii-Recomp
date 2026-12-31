// SPDX-License-Identifier: MIT
// The floating-point catcher's record, its decode and its log (fpcatch.h), the same C on every target;
// the console's handlers are wii/fpcatch_wii.c. wl_fpcatch_record runs in the Wii's exception context
// (xbox/tools/check_exception_path.py: this object is one it allows): no floating point, no lock, no call
// through a register, and its state blocks over 8 bytes, so that GCC keeps them out of the small-data
// section (no r13 access). One processor and the exception's interrupts off: the record is never
// interrupted, and it publishes a site or an event (its count) after filling it, so that the log,
// which the record may interrupt anywhere, reads only what is whole.
#include "wl/platform/fpcatch.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    volatile uint32_t pc;
    volatile uint32_t count;
    volatile uint32_t kinds; // every kind seen here
    volatile uint32_t kept;  // events kept (published after each is filled)
    WlFpcatchEvent ev[WL_FPCATCH_PER_SITE];
} Site;

static struct {
    volatile uint32_t sites; // published after each site is filled
    volatile uint32_t events;
    volatile uint32_t beyond;
    volatile uint32_t beyond_kinds;
    volatile uint32_t enables;
    volatile uint32_t armed;
    Site site[WL_FPCATCH_SITES];
} g_fpc;

// the log's own (thread context)
static struct {
    uint32_t logged[WL_FPCATCH_SITES]; // events of each site logged
    uint32_t events_logged;            // g_fpc.events at the last counts line
    uint32_t busy;
} g_fpc_log;

uint32_t wl_fpcatch_kinds(uint32_t fpscr) {
    uint32_t k = 0;
    k |= (fpscr & WL_FPSCR_VXSNAN) != 0u ? WL_FPCATCH_K_SNAN : 0u;
    k |= (fpscr & WL_FPSCR_VXISI) != 0u ? WL_FPCATCH_K_ISI : 0u;
    k |= (fpscr & WL_FPSCR_VXIDI) != 0u ? WL_FPCATCH_K_IDI : 0u;
    k |= (fpscr & WL_FPSCR_VXZDZ) != 0u ? WL_FPCATCH_K_ZDZ : 0u;
    k |= (fpscr & WL_FPSCR_VXIMZ) != 0u ? WL_FPCATCH_K_IMZ : 0u;
    k |= (fpscr & WL_FPSCR_VXVC) != 0u ? WL_FPCATCH_K_VC : 0u;
    k |= (fpscr & WL_FPSCR_VXSOFT) != 0u ? WL_FPCATCH_K_SOFT : 0u;
    k |= (fpscr & WL_FPSCR_VXSQRT) != 0u ? WL_FPCATCH_K_SQRT : 0u;
    k |= (fpscr & WL_FPSCR_VXCVI) != 0u ? WL_FPCATCH_K_CVI : 0u;
    // (ZX is sticky and not an exception unless ZE is set: only then is it this operation's)
    k |= (fpscr & WL_FPSCR_ZX) != 0u && (fpscr & WL_FPSCR_ZE) != 0u ? WL_FPCATCH_K_ZX : 0u;
    return k;
}

static const char *const k_kind_names[] = {"snan", "inf-inf", "inf/inf", "0/0", "0*inf",
                                           "cmp-nan", "soft", "sqrt<0", "to-int", "x/0"};

size_t wl_fpcatch_kind_name(uint32_t kinds, char *out, size_t size) {
    size_t used = 0;
    if (size == 0) {
        return 0;
    }
    out[0] = '\0';
    for (uint32_t i = 0; i < WL_ARRAY_COUNT(k_kind_names); i++) {
        if ((kinds & (1u << i)) != 0u) {
            size_t need = strlen(k_kind_names[i]) + (used != 0 ? 1u : 0u);
            if (used + need >= size) {
                break; // (whole names only)
            }
            if (used != 0) {
                out[used++] = '+';
            }
            memcpy(out + used, k_kind_names[i], strlen(k_kind_names[i]) + 1u);
            used += strlen(k_kind_names[i]);
        }
    }
    if (used == 0 && kinds == 0 && size > 4u) {
        memcpy(out, "none", 5);
        used = 4;
    }
    return used;
}

// (exception context: field by field, no structure copy that might become a call or FP moves)
static void fill(WlFpcatchEvent *e, uint32_t pc, uint32_t fpscr, uint32_t flags, uint32_t thread,
                 const uint32_t *chain, uint32_t chain_n) {
    volatile WlFpcatchEvent *v = e;
    v->pc = pc;
    v->fpscr = fpscr;
    v->flags = flags;
    v->thread = thread;
    if (chain_n > WL_FPCATCH_CHAIN) {
        chain_n = WL_FPCATCH_CHAIN;
    }
    for (uint32_t i = 0; i < chain_n; i++) {
        v->chain[i] = chain[i];
    }
    v->chain_n = chain_n;
}

void wl_fpcatch_record(uint32_t pc, uint32_t fpscr, uint32_t flags, uint32_t thread, const uint32_t *chain,
                       uint32_t chain_n) {
    uint32_t kinds = wl_fpcatch_kinds(fpscr);
    uint32_t n = g_fpc.sites;
    g_fpc.events = g_fpc.events + 1u;
    for (uint32_t i = 0; i < n; i++) {
        Site *s = &g_fpc.site[i];
        if (s->pc == pc) {
            s->count = s->count + 1u;
            s->kinds = s->kinds | kinds;
            uint32_t k = s->kept;
            if (k < WL_FPCATCH_PER_SITE) {
                fill(&s->ev[k], pc, fpscr, flags, thread, chain, chain_n);
                s->kept = k + 1u;
            }
            return;
        }
    }
    if (n >= WL_FPCATCH_SITES) {
        g_fpc.beyond = g_fpc.beyond + 1u;
        g_fpc.beyond_kinds = g_fpc.beyond_kinds | kinds;
        return;
    }
    Site *s = &g_fpc.site[n];
    s->pc = pc;
    s->count = 1u;
    s->kinds = kinds;
    fill(&s->ev[0], pc, fpscr, flags, thread, chain, chain_n);
    s->kept = 1u;
    g_fpc.sites = n + 1u;
}

void wl_fpcatch_stats(WlFpcatchStats *out) {
    out->events = g_fpc.events;
    out->sites = g_fpc.sites;
    out->beyond = g_fpc.beyond;
    out->threads_armed = __atomic_load_n(&g_fpc.armed, __ATOMIC_ACQUIRE);
    out->enables = g_fpc.enables;
}

bool wl_fpcatch_site(uint32_t index, uint32_t *pc, uint32_t *count, uint32_t *kinds) {
    if (index >= g_fpc.sites) {
        return false;
    }
    *pc = g_fpc.site[index].pc;
    *count = g_fpc.site[index].count;
    *kinds = g_fpc.site[index].kinds;
    return true;
}

uint32_t wl_fpcatch_enables(void) {
    return g_fpc.enables;
}

void wl_fpcatch_reset(void) {
    g_fpc.sites = 0;
    g_fpc.events = 0;
    g_fpc.beyond = 0;
    g_fpc.beyond_kinds = 0;
    for (uint32_t i = 0; i < WL_FPCATCH_SITES; i++) {
        g_fpc.site[i].kept = 0;
        g_fpc.site[i].count = 0;
        g_fpc_log.logged[i] = 0;
    }
    g_fpc_log.events_logged = 0;
}

size_t wl_fpcatch_event_line(const WlFpcatchEvent *e, uint32_t nth, uint32_t site_count, char *out, size_t size) {
    char kind[64];
    size_t used = 0;
    int n;
    if (size == 0) {
        return 0;
    }
    (void)wl_fpcatch_kind_name(wl_fpcatch_kinds(e->fpscr), kind, sizeof kind);
    n = snprintf(out, size, "pc %08x %s (fpscr %08x%s) #%u of %u here, thread %08x; callers", (unsigned)e->pc, kind,
                 (unsigned)e->fpscr, (e->flags & WL_FPCATCH_F_LATE) != 0u ? ", late" : "", (unsigned)nth,
                 (unsigned)site_count, (unsigned)e->thread);
    if (n < 0) {
        out[0] = '\0';
        return 0;
    }
    used = (size_t)n < size ? (size_t)n : size - 1u;
    for (uint32_t i = 0; i < e->chain_n && i < WL_FPCATCH_CHAIN && used + 1u < size; i++) {
        n = snprintf(out + used, size - used, " %08x", (unsigned)e->chain[i]);
        if (n < 0) {
            break;
        }
        used += (size_t)n < size - used ? (size_t)n : size - used - 1u;
    }
    if (e->chain_n == 0 && used + 1u < size) {
        n = snprintf(out + used, size - used, " none");
        used += n > 0 && (size_t)n < size - used ? (size_t)n : 0u;
    }
    return used;
}

void wl_fpcatch_log(const char *tag, bool final) {
    if (g_fpc.events == 0u && (g_fpc.enables == 0u || !final)) {
        return; // (off, or nothing yet)
    }
    if (__atomic_exchange_n(&g_fpc_log.busy, 1u, __ATOMIC_ACQ_REL) != 0u) {
        return;
    }
    char line[256];
    uint32_t n = g_fpc.sites;
    for (uint32_t i = 0; i < n; i++) {
        const Site *s = &g_fpc.site[i];
        uint32_t kept = s->kept;
        for (uint32_t j = g_fpc_log.logged[i]; j < kept; j++) {
            WlFpcatchEvent e;
            memcpy(&e, (const void *)&s->ev[j], sizeof e);
            (void)wl_fpcatch_event_line(&e, j + 1u, s->count, line, sizeof line);
            WL_LOG_W(tag, "fpcatch: %s", line);
        }
        g_fpc_log.logged[i] = kept;
    }
    uint32_t events = g_fpc.events;
    if (events != g_fpc_log.events_logged || final) {
        g_fpc_log.events_logged = events;
        // the counts: the busiest sites first (up to six), the rest summed
        uint32_t order[WL_FPCATCH_SITES];
        for (uint32_t i = 0; i < n; i++) {
            order[i] = i;
        }
        for (uint32_t i = 1; i < n; i++) {
            uint32_t v = order[i], j = i;
            while (j > 0 && g_fpc.site[order[j - 1u]].count < g_fpc.site[v].count) {
                order[j] = order[j - 1u];
                j--;
            }
            order[j] = v;
        }
        size_t used = 0;
        line[0] = '\0';
        for (uint32_t i = 0; i < n && i < 6u && used + 40u < sizeof line; i++) {
            const Site *s = &g_fpc.site[order[i]];
            char kind[64];
            (void)wl_fpcatch_kind_name(s->kinds, kind, sizeof kind);
            int w = snprintf(line + used, sizeof line - used, " %08x x%u %s", (unsigned)s->pc, (unsigned)s->count, kind);
            if (w < 0 || (size_t)w >= sizeof line - used) {
                break;
            }
            used += (size_t)w;
        }
        WL_LOG_W(tag, "fpcatch: %u invalid operations at %u sites (%u beyond the table), %u threads armed%s%s",
                 (unsigned)events, (unsigned)n, (unsigned)g_fpc.beyond,
                 (unsigned)__atomic_load_n(&g_fpc.armed, __ATOMIC_ACQUIRE), n != 0 ? "; by site:" : "", line);
    }
    __atomic_store_n(&g_fpc_log.busy, 0u, __ATOMIC_RELEASE);
}

// The platform's half (wii/fpcatch_wii.c on the console)
#if defined(__wii__)
WlResult wl_fpcatch_wii_install(uint32_t enables);
void wl_fpcatch_wii_arm(uint32_t enables);
void wl_fpcatch_wii_disarm(void);
#endif

WlResult wl_fpcatch_install(uint32_t enables) {
    enables &= WL_FPCATCH_VE | WL_FPCATCH_ZE;
    if (enables == 0) {
        return WL_OK;
    }
#if defined(__wii__)
    if (g_fpc.enables != 0) {
        return WL_ERR_STATE;
    }
    WlResult r = wl_fpcatch_wii_install(enables);
    if (r == WL_OK) {
        g_fpc.enables = enables;
    }
    return r;
#else
    return WL_ERR_UNSUPPORTED;
#endif
}

void wl_fpcatch_thread_arm(void) {
    uint32_t enables = g_fpc.enables;
    if (enables == 0) {
        return;
    }
#if defined(__wii__)
    wl_fpcatch_wii_arm(enables);
    __atomic_add_fetch(&g_fpc.armed, 1u, __ATOMIC_ACQ_REL);
#endif
}

void wl_fpcatch_thread_disarm(void) {
    if (g_fpc.enables == 0) {
        return;
    }
#if defined(__wii__)
    wl_fpcatch_wii_disarm();
#endif
}

#if (defined(__PPC__) || defined(__powerpc__)) && !defined(__powerpc64__)
// wl_fpcatch_fpscr_take (fpcatch.h): six mcrfs copy FPSCR fields 0-3, 5 and 6 into the same CR fields
// and clear the exception bits among them (PEM 8 mcrfs: FX, OX, UX, ZX, XX and the VX bits); mfcr reads
// them as one word. OX, UX, XX and (ZE clear) ZX are set again as they were: no catch is theirs (the
// catcher never enables them, and ZX is an exception only with ZE). Registers by number: the
// assembler is not given -mregnames.
__asm__(
    "    .section .text.wl_fpcatch_fpscr_take,\"ax\",@progbits\n"
    "    .globl wl_fpcatch_fpscr_take\n"
    "    .type wl_fpcatch_fpscr_take,@function\n"
    "wl_fpcatch_fpscr_take:\n"
    "    mfcr    4\n"
    "    mcrfs   0, 0\n"
    "    mcrfs   1, 1\n"
    "    mcrfs   2, 2\n"
    "    mcrfs   3, 3\n"
    "    mcrfs   5, 5\n"
    "    mcrfs   6, 6\n"
    "    mfcr    3\n"
    "    lis     0, 0xffff\n"
    "    ori     0, 0, 0x0ff0\n"
    "    and     3, 3, 0\n" // (fields 4 and 7 were not read)
    "    andis.  0, 3, 0x1000\n" // OX
    "    beq     1f\n"
    "    mtfsb1  3\n"
    "1:\n"
    "    andis.  0, 3, 0x0800\n" // UX
    "    beq     2f\n"
    "    mtfsb1  4\n"
    "2:\n"
    "    andis.  0, 3, 0x0200\n" // XX
    "    beq     3f\n"
    "    mtfsb1  6\n"
    "3:\n"
    "    andis.  0, 3, 0x0400\n" // ZX, unless ZE made it this operation's
    "    beq     4f\n"
    "    andi.   0, 3, 0x0010\n"
    "    bne     4f\n"
    "    mtfsb1  5\n"
    "4:\n"
    "    mtcrf   0xff, 4\n"
    "    blr\n"
    "    .size wl_fpcatch_fpscr_take,.-wl_fpcatch_fpscr_take\n"
    "    .previous\n");
#endif
