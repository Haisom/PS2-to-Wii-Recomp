// SPDX-License-Identifier: MIT
// A GX recording played again on a GX (gx_replay.h). Register layouts as gx_record.c reads them; the state sent as
// libogc's gx.c sends it (GX_SetTevColor's BG register written three times, GX_InvalidateTexAll's two writes between
// texture-state flushes of BP 0x0F, GX_LoadTlut's 0x64/0x65 pair) and the BP registers that do something when
// written (0x45 draw done, 0x47/0x48 tokens, 0x52 the EFB copy, 0x55/0x56 the bounding box, 0x57 and 0x67 the
// counters, 0x63 the preload, 0x65 the TLUT load, 0x66 the invalidate: Dolphin's BPMemory names them) left out of the
// state, which only sets.
#include "wl/platform/gx_replay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/endian.h"

#define GUARD 342u // (GX's scissor and its offset count from -342: libogc's GX_SetScissor)

// ---- options ----------------------------------------------------------------------------------------------------

static bool digits(const char **s, uint32_t *v) {
    const char *p = *s;
    uint32_t x = 0;

    if (*p < '0' || *p > '9') {
        return false;
    }
    while (*p >= '0' && *p <= '9') {
        if (x > 100000000u) {
            return false;
        }
        x = x * 10u + (uint32_t)(*p++ - '0');
    }
    *s = p;
    *v = x;
    return true;
}

bool wl_gx_replay_parse_draws(WlGxReplayOptions *o, const char *text) {
    const char *s = text;

    while (*s != '\0') {
        uint32_t a, b;

        if (!digits(&s, &a)) {
            return false;
        }
        b = a;
        if (*s == '-') {
            s++;
            if (!digits(&s, &b) || b < a) {
                return false;
            }
        }
        if (o->leaves == WL_GX_REPLAY_RANGES) {
            return false;
        }
        o->leave[o->leaves].first = a;
        o->leave[o->leaves].last = b;
        o->leaves++;
        if (*s == ',') {
            s++;
            if (*s == '\0') {
                return false;
            }
        } else if (*s != '\0') {
            return false;
        }
    }
    return o->leaves != 0u;
}

bool wl_gx_replay_left_out(const WlGxReplayOptions *o, uint32_t index) {
    bool in = false;

    if (o->leaves == 0u) {
        return false;
    }
    for (uint32_t i = 0; i < o->leaves && !in; i++) {
        in = index >= o->leave[i].first && index <= o->leave[i].last;
    }
    return o->only ? !in : in;
}

bool wl_gx_replay_parse_option(WlGxReplayOptions *o, const char *word) {
    const char *s;
    uint32_t v;

    if (strncmp(word, "stop=", 5) == 0) {
        s = word + 5;
        if (!digits(&s, &v) || *s != '\0' || v == 0u) {
            return false;
        }
        o->stop_after = v;
        return true;
    }
    if (strncmp(word, "leave=", 6) == 0 || strncmp(word, "only=", 5) == 0) {
        bool only = word[0] == 'o';

        if (o->leaves != 0u && o->only != only) {
            return false; // (leave= and only= are not one list)
        }
        o->only = only;
        return wl_gx_replay_parse_draws(o, word + (only ? 5 : 6));
    }
    if (strcmp(word, "sync") == 0) {
        o->sync = true;
        return true;
    }
    if (strcmp(word, "inval") == 0) {
        o->invalidate = true;
        return true;
    }
    if (strcmp(word, "nohold") == 0) {
        o->no_hold = true;
        return true;
    }
    return false;
}

// `text` after what `out` holds (cut at its end)
static void append(char *out, size_t cap, size_t *at, const char *text) {
    while (*text != '\0' && *at + 1u < cap) {
        out[(*at)++] = *text++;
    }
    out[*at] = '\0';
}

void wl_gx_replay_options_text(const WlGxReplayOptions *o, char *out, size_t cap) {
    size_t at = 0;
    char n[32];

    if (cap == 0u) {
        return;
    }
    out[0] = '\0';
    if (o->stop_after != 0u) {
        snprintf(n, sizeof n, "stop=%u", (unsigned)o->stop_after);
        append(out, cap, &at, n);
    }
    if (o->leaves != 0u) {
        append(out, cap, &at, at ? " " : "");
        append(out, cap, &at, o->only ? "only=" : "leave=");
        for (uint32_t i = 0; i < o->leaves; i++) {
            if (o->leave[i].first == o->leave[i].last) {
                snprintf(n, sizeof n, "%s%u", i ? "," : "", (unsigned)o->leave[i].first);
            } else {
                snprintf(n, sizeof n, "%s%u-%u", i ? "," : "", (unsigned)o->leave[i].first,
                         (unsigned)o->leave[i].last);
            }
            append(out, cap, &at, n);
        }
    }
    if (o->sync) {
        append(out, cap, &at, at ? " sync" : "sync");
    }
    if (o->invalidate) {
        append(out, cap, &at, at ? " inval" : "inval");
    }
    if (o->no_hold) {
        append(out, cap, &at, at ? " nohold" : "nohold");
    }
}

// ---- the plan's ranges and the pool -----------------------------------------------------------------------------

static void plan_range(WlGxReplay *rp, uint32_t start, uint32_t bytes) {
    uint32_t s, e;

    if (bytes == 0u) {
        return;
    }
    if (bytes > (64u << 20) || start > 0xFFFFFFFFu - bytes - 31u) {
        rp->stats.too_large++;
        return;
    }
    s = start & ~31u;
    e = (start + bytes + 31u) & ~31u;
    if (rp->ext_n != 0u && rp->ext[rp->ext_n - 1u].start == s && rp->ext[rp->ext_n - 1u].end == e) {
        return; // (the same range again: a draw after a draw of the same arrays)
    }
    if (rp->ext_n == rp->ext_cap) {
        uint32_t cap = rp->ext_cap ? rp->ext_cap * 2u : 1024u;
        WlGxReplayExtent *grown = realloc(rp->ext, cap * sizeof *grown);

        if (grown == NULL) {
            rp->stats.too_large++;
            return;
        }
        rp->ext = grown;
        rp->ext_cap = cap;
    }
    rp->ext[rp->ext_n].start = s;
    rp->ext[rp->ext_n].end = e;
    rp->ext[rp->ext_n].pool = 0;
    rp->ext_n++;
    rp->stats.ranges++;
}

static int by_start(const void *a, const void *b) {
    const WlGxReplayExtent *x = a, *y = b;
    return x->start < y->start ? -1 : x->start > y->start ? 1 : (x->end < y->end ? -1 : x->end > y->end);
}

// the extent holding `a` (-1: none)
static int find(const WlGxReplay *rp, uint32_t a) {
    uint32_t lo = 0, hi = rp->ext_n;

    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;

        if (a < rp->ext[mid].start) {
            hi = mid;
        } else if (a >= rp->ext[mid].end) {
            lo = mid + 1u;
        } else {
            return (int)mid;
        }
    }
    return -1;
}

uint32_t wl_gx_replay_address(const WlGxReplay *rp, uint32_t recorded) {
    int i = find(rp, recorded);

    if (i < 0) {
        return rp->pool_phys + rp->void_at + (recorded & 31u);
    }
    return rp->pool_phys + rp->ext[i].pool + (recorded - rp->ext[i].start);
}

uint8_t *wl_gx_replay_cpu(const WlGxReplay *rp, uint32_t recorded, uint32_t bytes) {
    int i = find(rp, recorded);

    if (i < 0 || rp->pool == NULL || bytes > rp->ext[i].end - recorded) {
        return NULL;
    }
    return rp->pool + rp->ext[i].pool + (recorded - rp->ext[i].start);
}

static uint32_t move(WlGxReplay *rp, uint32_t recorded) {
    if (find(rp, recorded) < 0) {
        rp->stats.unmapped++;
    } else {
        rp->stats.relocated++;
    }
    return wl_gx_replay_address(rp, recorded);
}

// ---- what the plan notes from the commands (the parser's hooks) ---------------------------------------------------

static void plan_textures(WlGxReplay *rp) {
    const WlGxRegs *r = &rp->regs;
    uint32_t genmode = r->bp[0], stages = ((genmode >> 10) & 15u) + 1u, ind = (genmode >> 16) & 7u, s;
    uint32_t maps = 0, address = 0, bytes;

    for (s = 0; s < stages; s++) {
        uint32_t t = r->bp[0x28u + s / 2u] >> ((s & 1u) ? 12u : 0u);

        if ((t >> 6) & 1u) {
            maps |= 1u << (t & 7u);
        }
    }
    for (s = 0; s < ind; s++) {
        maps |= 1u << ((r->bp[0x27] >> (6u * s)) & 7u);
    }
    for (unsigned m = 0; m < 8u; m++) {
        if ((maps >> m) & 1u) {
            bytes = wl_gx_regs_texture_bytes(r, m, &address);
            plan_range(rp, address, bytes);
        }
    }
}

// an EFB copy's destination: a texture's bytes by its rectangle, format and stride (gx_record.c's), a display copy's
// lines by its stride, the vertical scale and the field mode (generous: the lines a scale up to 2 makes)
static void plan_copy(WlGxReplay *rp, uint32_t v) {
    static const uint8_t bits[16] = {4, 8, 8, 16, 16, 16, 32, 8, 8, 8, 8, 16, 16, 0, 0, 0};
    const WlGxRegs *r = &rp->regs;
    uint32_t wh = r->bp[0x4A], w = (wh & 0x3FFu) + 1u, h = ((wh >> 10) & 0x3FFu) + 1u;
    uint32_t start = (r->bp[0x4B] & 0xFFFFFFu) << 5, stride = r->bp[0x4D] & 0x3FFu;

    if ((v >> 14) & 1u) {
        uint32_t lines = h, row = stride * 32u > w * 2u ? stride * 32u : w * 2u;

        if ((v >> 10) & 1u) {
            uint32_t sc = r->bp[0x4E] & 0x1FFu;
            lines = sc != 0u ? (h * 256u + sc - 1u) / sc + 1u : h * 2u;
        }
        if ((v >> 12) & 3u) {
            lines *= 2u;
        }
        plan_range(rp, start, row * (lines > 2048u ? 2048u : lines));
    } else {
        uint32_t format = ((v >> 4) & 7u) | (v & 8u), bpp = bits[format] ? bits[format] : 32u;
        bool half = (v >> 9) & 1u;
        uint32_t ow = half ? (w > 1u ? w / 2u : 1u) : w, oh = half ? (h > 1u ? h / 2u : 1u) : h;
        uint32_t tw = bpp == 4u || bpp == 8u ? 8u : 4u, th = bpp == 4u ? 8u : 4u;
        uint32_t need = (ow + tw - 1u) / tw * (bpp == 32u ? 2u : 1u);

        plan_range(rp, start, (stride > need ? stride : need) * 32u * ((oh + th - 1u) / th));
    }
}

static void on_bp(void *user, uint32_t reg, uint32_t old, uint32_t v) {
    WlGxReplay *rp = user;

    (void)old;
    if (reg == 0x65u) {
        plan_range(rp, (rp->regs.bp[0x64] & 0xFFFFFFu) << 5, ((v >> 10) & 0x7FFu) * 32u);
    } else if (reg == 0x52u) {
        plan_copy(rp, v);
    }
}

static void on_indexed(void *user, unsigned array, uint32_t lo, uint32_t hi, uint32_t element) {
    WlGxReplay *rp = user;
    uint32_t base = rp->regs.cp[0xA0u + array] & 0x3FFFFFFFu, stride = rp->regs.cp[0xB0u + array] & 0xFFFu;

    // (from the array's base, not its first element read: the base register is moved as one address, and the
    // elements must stay where the base puts them)
    (void)lo;
    plan_range(rp, base, hi * stride + element);
}

static void on_command(void *user, uint8_t opcode, uint32_t a, uint32_t b) {
    (void)a;
    (void)b;
    if (opcode >= 0x80u) {
        plan_textures(user);
    }
}

// ---- sending ----------------------------------------------------------------------------------------------------

static bool ended(const WlGxReplay *rp) {
    return rp->stats.stopped || rp->stats.lost || rp->stats.hung;
}

static void emit(WlGxReplay *rp, const uint8_t *b, uint32_t n) {
    if (!rp->playing || n == 0u) {
        return;
    }
    if (rp->sink.fifo != NULL) {
        rp->sink.fifo(rp->sink.user, b, n);
    }
    rp->stats.fifo_bytes += n;
    rp->since_drain += n;
    rp->pending = true;
}

// the held command's bytes sent (whole, or what there is of one too large to hold)
static void release(WlGxReplay *rp) {
    uint32_t n = rp->hold_n;

    rp->holding = false;
    rp->hold_n = 0;
    if (n > rp->stats.held_max) {
        rp->stats.held_max = n;
    }
    emit(rp, rp->hold, n);
}

// a command's bytes from the walker: held while its command is open (gx_replay.h), else sent
static void emit_command(WlGxReplay *rp, const uint8_t *b, uint32_t n) {
    if (!rp->playing || n == 0u) {
        return;
    }
    if (rp->holding && rp->hold_n + n > rp->hold_cap) {
        uint32_t cap = rp->hold_cap != 0u ? rp->hold_cap : 4096u;
        uint8_t *grown = NULL;

        while (cap < rp->hold_n + n && cap <= WL_GX_REPLAY_HOLD_MAX / 2u) {
            cap *= 2u;
        }
        if (cap >= rp->hold_n + n) {
            grown = realloc(rp->hold, cap);
        }
        if (grown == NULL) {
            rp->stats.unheld++;
            release(rp); // (too large, or no memory: what is held sent, the rest as it comes)
        } else {
            rp->hold = grown;
            rp->hold_cap = cap;
        }
    }
    if (!rp->holding) {
        emit(rp, b, n);
        return;
    }
    memcpy(rp->hold + rp->hold_n, b, n);
    rp->hold_n += n;
}

static void emit_bp(WlGxReplay *rp, uint32_t reg, uint32_t v) {
    uint8_t c[5] = {0x61, (uint8_t)reg, (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    emit(rp, c, 5);
}

static void emit_cp(WlGxReplay *rp, uint32_t reg, uint32_t v) {
    uint8_t c[6] = {0x08, (uint8_t)reg, (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    emit(rp, c, 6);
}

static void emit_xf(WlGxReplay *rp, uint32_t address, const uint32_t *words, uint32_t n) {
    uint8_t c[5 + 64];
    uint32_t head = ((n - 1u) << 16) | (address & 0xFFFFu);

    c[0] = 0x10;
    wl_wr_be32(c + 1, head);
    for (uint32_t i = 0; i < n; i++) {
        wl_wr_be32(c + 5u + 4u * i, words[i]);
    }
    emit(rp, c, 5u + 4u * n);
}

static bool drain(WlGxReplay *rp) {
    if (!rp->playing || rp->stats.hung) {
        return !rp->stats.hung;
    }
    rp->stats.drains++;
    rp->since_drain = 0;
    rp->pending = false;
    if (rp->sink.drain != NULL && !rp->sink.drain(rp->sink.user)) {
        rp->stats.hung = true;
        rp->stats.hung_to = rp->stats.draws > rp->stats.hung_from ? rp->stats.draws - 1u : rp->stats.hung_from;
        return false;
    }
    rp->stats.hung_from = rp->stats.draws;
    return true;
}

static void feed(WlGxReplay *rp, const uint8_t *b, uint32_t n) {
    if (!wl_gx_parser_feed(&rp->parser, b, n)) {
        rp->stats.lost = true;
    }
}

// the caches invalidated (GX_InvVtxCache, GX_InvalidateTexAll between flushes of the texture state)
static void invalidate(WlGxReplay *rp) {
    static const uint8_t vc = 0x48;
    bool imask = wl_gx_regs_bp_known(&rp->regs, 0x0F);

    emit(rp, &vc, 1);
    if (imask) {
        emit_bp(rp, 0x0F, rp->regs.bp[0x0F]);
    }
    emit_bp(rp, 0x66, 0x001000);
    emit_bp(rp, 0x66, 0x001100);
    if (imask) {
        emit_bp(rp, 0x0F, rp->regs.bp[0x0F]);
    }
}

static bool bp_moved(uint32_t reg) {
    return reg == 0x4Bu || reg == 0x60u || reg == 0x64u || (reg >= 0x94u && reg <= 0x97u) ||
           (reg >= 0xB4u && reg <= 0xB7u);
}

static bool bp_action(uint32_t reg) {
    switch (reg) {
    case 0x23: // (the counters' selections)
    case 0x24:
    case 0x45: // draw done
    case 0x46:
    case 0x47: // tokens
    case 0x48:
    case 0x52: // the EFB copy
    case 0x55: // the bounding box
    case 0x56:
    case 0x57:
    case 0x63: // the preload
    case 0x64: // (the TLUT load's source: set after the TLUTs are loaded)
    case 0x65: // the TLUT load
    case 0x66: // the invalidate
    case 0x67:
    case 0x69:
    case 0xFE: return true;
    default: return reg >= 0xE0u && reg < 0xE8u; // (the TEV's registers: their two sets apart)
    }
}

// the register file at the frame's start sent, the EFB first cleared as the display copy before the frame left it
// (the whole EFB, as the host player's frame begins)
static void send_state(WlGxReplay *rp) {
    const WlGxRegs *s = &rp->snap;
    uint32_t w = WL_GX_REPLAY_EFB_WIDTH, h = WL_GX_REPLAY_EFB_HEIGHT, reg, i, run[16], run_n = 0, run_at = 0;

    invalidate(rp);
    emit_bp(rp, 0x43, wl_gx_regs_bp_known(s, 0x43) ? s->bp[0x43] : 0u);
    emit_bp(rp, 0x20, GUARD | GUARD << 12);
    emit_bp(rp, 0x21, (h - 1u + GUARD) | (w - 1u + GUARD) << 12);
    emit_bp(rp, 0x59, (GUARD >> 1) | (GUARD >> 1) << 10);
    emit_bp(rp, 0x40, 1u | 7u << 1 | 1u << 4); // (compare always, update)
    emit_bp(rp, 0x41, 1u << 3 | 1u << 4);       // (colour and alpha update)
    emit_bp(rp, 0x4F, s->bp[0x4F]);
    emit_bp(rp, 0x50, s->bp[0x50]);
    emit_bp(rp, 0x51, 0xFFFFFFu);
    emit_bp(rp, 0x49, 0);
    emit_bp(rp, 0x4A, (w - 1u) | (h - 1u) << 10);
    emit_bp(rp, 0x4B, ((rp->pool_phys + rp->clear_at) >> 5) & 0xFFFFFFu);
    emit_bp(rp, 0x4D, (w + 3u) / 4u * 2u);
    emit_bp(rp, 0x52, 3u | 6u << 4 | 1u << 11); // (an RGBA8 copy, clamped, the rectangle cleared)
    // CP: the matrix indices, the vertex descriptor and formats, the arrays (moved) and strides
    for (reg = 0x30; reg < 0xC0u; reg++) {
        if (wl_gx_regs_cp_known(s, reg)) {
            emit_cp(rp, reg, reg >= 0xA0u && reg < 0xB0u ? move(rp, s->cp[reg] & 0x3FFFFFFFu) : s->cp[reg]);
        }
    }
    // XF: memory (matrices, lights) and the registers that set state, a load a run of known words
    for (i = 0; i <= WL_GX_XF_WORDS; i++) {
        bool take = i < WL_GX_XF_WORDS && wl_gx_regs_xf_known(s, i) &&
                    !(i == 0x1000u || i == 0x1001u || i == 0x1004u || i == 0x1006u || i == 0x1007u);

        if (take && run_n != 0u && run_at + run_n == i && run_n < 16u) {
            run[run_n++] = s->xf[i];
            continue;
        }
        if (run_n != 0u) {
            emit_xf(rp, run_at, run, run_n);
            run_n = 0;
        }
        if (take) {
            run_at = i;
            run[run_n++] = s->xf[i];
        }
    }
    // BP: everything that only sets, the addresses moved
    for (reg = 0; reg < 0xFFu; reg++) {
        if (!wl_gx_regs_bp_known(s, reg) || bp_action(reg)) {
            continue;
        }
        emit_bp(rp, reg, bp_moved(reg) ? (move(rp, (s->bp[reg] & 0xFFFFFFu) << 5) >> 5) & 0xFFFFFFu : s->bp[reg]);
    }
    // the TEV's colour registers and konsts (BG three times, as GX_SetTevColor: the hardware takes it so)
    for (i = 0; i < 4u; i++) {
        uint32_t ra = 0xE0u + 2u * i, bg = ra + 1u;

        if (!wl_gx_regs_bp_known(s, ra) && !wl_gx_regs_bp_known(s, bg)) {
            continue;
        }
        emit_bp(rp, ra, s->tev_konst[2u * i] | 1u << 23);
        emit_bp(rp, bg, s->tev_konst[2u * i + 1u] | 1u << 23);
        emit_bp(rp, ra, s->tev_reg[2u * i] & ~(1u << 23));
        emit_bp(rp, bg, s->tev_reg[2u * i + 1u] & ~(1u << 23));
        emit_bp(rp, bg, s->tev_reg[2u * i + 1u] & ~(1u << 23));
        emit_bp(rp, bg, s->tev_reg[2u * i + 1u] & ~(1u << 23));
    }
    rp->state_done = true;
}

// after the TLUTs: the TLUT source register as the frame began, the texture state flushed
static void restore(WlGxReplay *rp) {
    if (!rp->playing || rp->restored) {
        return;
    }
    rp->restored = true;
    if (wl_gx_regs_bp_known(&rp->snap, 0x64)) {
        emit_bp(rp, 0x64, (move(rp, (rp->snap.bp[0x64] & 0xFFFFFFu) << 5) >> 5) & 0xFFFFFFu);
    }
    if (wl_gx_regs_bp_known(&rp->snap, 0x0F)) {
        emit_bp(rp, 0x0F, rp->snap.bp[0x0F]);
    }
}

// ---- the walker ---------------------------------------------------------------------------------------------------

static void walk(WlGxReplay *rp, const uint8_t *b, uint32_t n, unsigned depth);

// a command's first bytes (0: GX knows no such command)
static uint32_t head_need(uint8_t op) {
    switch (op) {
    case 0x00:
    case 0x44:
    case 0x48: return 1;
    case 0x61:
    case 0x10:
    case 0x20:
    case 0x28:
    case 0x30:
    case 0x38: return 5;
    case 0x08: return 6;
    case 0x40: return 9;
    default: return op >= 0x80u && op < 0xC0u ? 3u : 0u;
    }
}

static void command_end(WlGxReplay *rp) {
    if (rp->holding) {
        release(rp);
    }
    if (rp->pass_prim) {
        rp->pass_prim = false;
        if (rp->prim_count != 0u) {
            uint32_t index = rp->stats.draws;

            if (!rp->playing) {
                rp->stats.frame_draws++;
            } else {
                rp->stats.draws++;
                if (rp->prim_sent) {
                    rp->stats.sent++;
                    if (rp->opt.sync) {
                        (void)drain(rp);
                    }
                } else {
                    rp->stats.left_out++;
                }
                if (rp->sink.draw != NULL && !rp->stats.hung) {
                    rp->sink.draw(rp->sink.user, index, rp->prim_op, rp->prim_count, rp->prim_sent);
                }
                if (rp->opt.stop_after != 0u && rp->stats.draws >= rp->opt.stop_after) {
                    rp->stats.stopped = true;
                }
            }
        }
    }
    if (rp->playing && rp->since_drain >= WL_GX_REPLAY_DRAIN_BYTES && !ended(rp)) {
        (void)drain(rp);
    }
}

static void call_list(WlGxReplay *rp, uint32_t address, uint32_t size, unsigned depth) {
    uint8_t *cpu;

    if (!rp->playing) {
        plan_range(rp, address, size);
        rp->stats.lists_unplanned++; // (its bytes are not the plan's to read: what it draws is not planned)
        return;
    }
    if (depth != 0u) {
        rp->stats.lists_nested++;
        return;
    }
    cpu = wl_gx_replay_cpu(rp, address, size);
    if (cpu == NULL) {
        rp->stats.lists_nested++;
        return;
    }
    rp->stats.lists++;
    walk(rp, cpu, size, depth + 1u);
    if (rp->head_n != 0u || rp->pass_left != 0u) {
        rp->stats.lost = true; // (the list ends inside a command)
    }
}

static void command(WlGxReplay *rp, const uint8_t *h, uint32_t len, unsigned depth) {
    uint8_t op = h[0];

    if (op == 0x61) {
        uint32_t reg = h[1], mask = rp->regs.bp_mask;

        feed(rp, h, len);
        if (!rp->playing) {
            return;
        }
        if (bp_moved(reg)) {
            if (mask != 0xFFFFFFu) {
                emit_bp(rp, 0xFE, 0xFFFFFFu); // (the masked write sent whole, moved)
            }
            emit_bp(rp, reg, (move(rp, (rp->regs.bp[reg] & 0xFFFFFFu) << 5) >> 5) & 0xFFFFFFu);
        } else {
            emit(rp, h, len);
        }
    } else if (op == 0x08) {
        uint32_t reg = h[1];

        feed(rp, h, len);
        if (reg >= 0xA0u && reg < 0xB0u) {
            if (rp->playing) {
                emit_cp(rp, reg, move(rp, rp->regs.cp[reg] & 0x3FFFFFFFu));
            }
        } else {
            emit(rp, h, len);
        }
    } else if (op == 0x10) {
        feed(rp, h, len);
        rp->holding = rp->playing && !rp->opt.no_hold;
        emit_command(rp, h, len);
        rp->pass_left = 4u * (((wl_rd_be32(h + 1) >> 16) & 15u) + 1u);
        rp->pass_emit = true;
        rp->pass_prim = false;
        return; // (its words follow)
    } else if (op == 0x40) {
        feed(rp, h, len); // (the parser counts it; its bytes are walked here, in its place)
        call_list(rp, wl_rd_be32(h + 1), wl_rd_be32(h + 5), depth);
    } else if (op >= 0x80u && op < 0xC0u) {
        uint32_t count = wl_rd_be16(h + 1), vsize;
        bool numbered = count != 0u;

        feed(rp, h, len);
        vsize = wl_gx_regs_vertex_bytes(&rp->regs, op & 7u);
        if (vsize == 0u || rp->stats.lost) {
            rp->stats.lost = true;
            return;
        }
        rp->prim_op = op;
        rp->prim_count = count;
        rp->prim_sent = !(rp->playing && numbered && wl_gx_replay_left_out(&rp->opt, rp->stats.draws));
        rp->holding = rp->playing && rp->prim_sent && count != 0u && !rp->opt.no_hold;
        if (rp->prim_sent) {
            emit_command(rp, h, len);
        }
        rp->pass_left = count * vsize;
        rp->pass_emit = rp->prim_sent;
        rp->pass_prim = true;
        if (rp->pass_left != 0u) {
            return;
        }
    } else {
        feed(rp, h, len);
        emit(rp, h, len);
    }
    command_end(rp);
}

static void walk(WlGxReplay *rp, const uint8_t *b, uint32_t n, unsigned depth) {
    uint32_t at = 0;

    while (at < n && !ended(rp)) {
        uint32_t need;

        if (rp->pass_left != 0u) {
            uint32_t take = n - at < rp->pass_left ? n - at : rp->pass_left;

            if (rp->pass_emit) {
                emit_command(rp, b + at, take);
            }
            feed(rp, b + at, take);
            at += take;
            rp->pass_left -= take;
            if (rp->pass_left == 0u) {
                command_end(rp);
            }
            continue;
        }
        rp->head[rp->head_n++] = b[at++];
        need = head_need(rp->head[0]);
        if (need == 0u) {
            rp->stats.lost = true;
            break;
        }
        if (rp->head_n < need) {
            continue;
        }
        rp->head_n = 0;
        command(rp, rp->head, need, depth);
    }
}

// ---- the records ------------------------------------------------------------------------------------------------

void wl_gx_replay_init(WlGxReplay *rp, const WlGxReplayOptions *opt, const WlGxReplaySink *sink) {
    WlGxParseHooks hooks;

    memset(rp, 0, sizeof *rp);
    if (opt != NULL) {
        rp->opt = *opt;
    }
    if (sink != NULL) {
        rp->sink = *sink;
    }
    rp->fb_width = 640;
    rp->efb_height = 480;
    rp->band_rows = 16;
    wl_gx_regs_init(&rp->regs);
    wl_gx_regs_init(&rp->snap);
    memset(&hooks, 0, sizeof hooks);
    hooks.user = rp;
    hooks.bp = on_bp;
    hooks.indexed = on_indexed;
    hooks.command = on_command;
    wl_gx_parser_init(&rp->parser, &rp->regs, &hooks);
}

void wl_gx_replay_free(WlGxReplay *rp) {
    wl_gx_parser_free(&rp->parser);
    free(rp->hold);
    rp->hold = NULL;
    rp->hold_n = rp->hold_cap = 0;
    rp->holding = false;
    free(rp->ext);
    rp->ext = NULL;
    rp->ext_n = rp->ext_cap = 0;
}

static void load_state(WlGxRegs *r, const uint8_t *b, uint32_t n) {
    uint32_t at = 0;
    uint32_t *parts[8] = {r->bp, r->cp, r->xf, r->bp_known, r->cp_known, r->xf_known, r->tev_reg, r->tev_konst};
    const uint32_t counts[8] = {256u, 256u, WL_GX_XF_WORDS, 8u, 8u, WL_GX_XF_KNOWN_WORDS, 8u, 8u};

    wl_gx_regs_init(r);
    for (unsigned i = 0; i < 8u; i++) {
        uint32_t c = counts[i];

        if (i < 3u) {
            if (at + 4u > n) {
                return;
            }
            c = wl_rd_le32(b + at);
            at += 4u;
            c = c > counts[i] ? counts[i] : c;
        }
        for (uint32_t k = 0; k < c && at + 4u <= n; k++, at += 4u) {
            parts[i][k] = wl_rd_le32(b + at);
        }
    }
}

static void read_info(WlGxReplay *rp, const uint8_t *b, uint32_t n) {
    char line[96];
    uint32_t at = 0;

    while (at < n) {
        uint32_t k = 0;
        unsigned v;

        while (at < n && b[at] != '\n') {
            if (k + 1u < sizeof line) {
                line[k++] = (char)b[at];
            }
            at++;
        }
        at++;
        line[k] = '\0';
        if (sscanf(line, "fb_width %u", &v) == 1 && v >= 16u && v <= 1024u) {
            rp->fb_width = v;
        } else if (sscanf(line, "efb_height %u", &v) == 1 && v >= 16u && v <= 1024u) {
            rp->efb_height = v;
        } else if (sscanf(line, "band_rows %u", &v) == 1 && v >= 1u && v <= 1024u) {
            rp->band_rows = v;
        }
    }
}

void wl_gx_replay_commands(WlGxReplay *rp, const uint8_t *b, uint32_t n) {
    if (rp->playing) {
        restore(rp);
    }
    if (ended(rp)) {
        return;
    }
    walk(rp, b, n, 0);
}

uint8_t *wl_gx_replay_memory_begin(WlGxReplay *rp, uint32_t address, uint32_t bytes) {
    uint8_t *cpu;

    if (!rp->playing) {
        plan_range(rp, address, bytes);
        return NULL;
    }
    if (ended(rp)) {
        return NULL;
    }
    restore(rp);
    cpu = wl_gx_replay_cpu(rp, address, bytes);
    // (a command held: none of its bytes are in GX's FIFO yet, so the drain is at a command's end)
    if (cpu == NULL || (rp->pending && !drain(rp))) {
        return NULL;
    }
    rp->stats.held_records += rp->holding ? 1u : 0u;
    return cpu;
}

void wl_gx_replay_memory_end(WlGxReplay *rp, uint8_t *cpu, uint32_t bytes) {
    if (cpu == NULL || !rp->playing) {
        return;
    }
    rp->stats.memory_records++;
    rp->stats.memory_bytes += bytes;
    if (rp->sink.memory != NULL) {
        rp->sink.memory(rp->sink.user, cpu, bytes);
    }
    if (rp->opt.invalidate) {
        invalidate(rp);
    }
}

void wl_gx_replay_record(WlGxReplay *rp, char tag, const uint8_t *payload, uint32_t n) {
    switch (tag) {
    case 'I': read_info(rp, payload, n); break;
    case 'S':
        load_state(&rp->snap, payload, n);
        rp->regs = rp->snap;
        if (rp->playing) {
            send_state(rp);
        }
        break;
    case 'T':
        if (n > 4u) {
            uint32_t tmem = wl_rd_le32(payload) & 0x3FFu, bytes = (n - 4u) & ~31u;

            if (!rp->playing) {
                rp->stats.tlut_bytes += bytes;
            } else if (!ended(rp) && rp->tlut_used + bytes <= rp->stats.tlut_bytes && bytes != 0u) {
                uint8_t *cpu = rp->pool + rp->tlut_at + rp->tlut_used;
                uint32_t phys = rp->pool_phys + rp->tlut_at + rp->tlut_used;

                memcpy(cpu, payload + 4, bytes);
                if (rp->sink.memory != NULL) {
                    rp->sink.memory(rp->sink.user, cpu, bytes);
                }
                emit_bp(rp, 0x64, (phys >> 5) & 0xFFFFFFu);
                emit_bp(rp, 0x65, tmem | ((bytes / 32u) & 0x7FFu) << 10);
                rp->tlut_used += bytes;
                rp->stats.tluts++;
            }
        }
        break;
    case 'B':
        if (n >= 8u) {
            uint32_t c = wl_rd_le32(payload), rows = wl_rd_le32(payload + 4);

            rp->band_rows = rows >= 1u && rows <= 1024u ? rows : rp->band_rows;
            rp->band_count = 0;
            for (uint32_t i = 0; i < c && i < WL_GX_REPLAY_BANDS && 8u + 4u * i + 4u <= n; i++) {
                rp->band[i] = wl_rd_le32(payload + 8u + 4u * i);
                rp->band_count = i + 1u;
                if (!rp->playing) {
                    plan_range(rp, rp->band[i], wl_gx_tex_level_bytes(6, rp->fb_width, rp->band_rows));
                }
            }
        }
        break;
    case 'C': wl_gx_replay_commands(rp, payload, n); break;
    case 'M':
        if (n >= 4u) {
            uint8_t *cpu = wl_gx_replay_memory_begin(rp, wl_rd_le32(payload), n - 4u);

            if (cpu != NULL) {
                memcpy(cpu, payload + 4, n - 4u);
                wl_gx_replay_memory_end(rp, cpu, n - 4u);
            }
        }
        break;
    default: break;
    }
}

WlResult wl_gx_replay_plan_end(WlGxReplay *rp, uint32_t *pool_bytes) {
    uint32_t i, k = 0, at = 0;
    uint64_t total;

    if (rp->ext_n != 0u) {
        qsort(rp->ext, rp->ext_n, sizeof *rp->ext, by_start);
        for (i = 1; i < rp->ext_n; i++) {
            if (rp->ext[i].start <= rp->ext[k].end) {
                rp->ext[k].end = rp->ext[i].end > rp->ext[k].end ? rp->ext[i].end : rp->ext[k].end;
            } else {
                rp->ext[++k] = rp->ext[i];
            }
        }
        rp->ext_n = k + 1u;
    }
    total = 0;
    for (i = 0; i < rp->ext_n; i++) {
        rp->ext[i].pool = at;
        total += rp->ext[i].end - rp->ext[i].start;
        if (total > WL_GX_REPLAY_POOL_MAX) {
            break;
        }
        at = (uint32_t)total;
    }
    rp->stats.extents = rp->ext_n;
    rp->tlut_at = at;
    rp->clear_at = (rp->tlut_at + rp->stats.tlut_bytes + 31u) & ~31u;
    rp->void_at = rp->clear_at + wl_gx_tex_level_bytes(6, WL_GX_REPLAY_EFB_WIDTH, WL_GX_REPLAY_EFB_HEIGHT);
    total = (uint64_t)rp->void_at + WL_GX_REPLAY_VOID;
    if (total > WL_GX_REPLAY_POOL_MAX || i < rp->ext_n) {
        rp->stats.pool_bytes = 0;
        return WL_ERR_NOMEM;
    }
    rp->stats.pool_bytes = (uint32_t)total;
    *pool_bytes = rp->stats.pool_bytes;
    return WL_OK;
}

void wl_gx_replay_play_begin(WlGxReplay *rp, uint8_t *cpu, uint32_t phys) {
    WlGxReplayStats keep = rp->stats;
    WlGxParseHooks hooks;

    rp->pool = cpu;
    rp->pool_phys = phys;
    memset(&rp->stats, 0, sizeof rp->stats);
    rp->stats.ranges = keep.ranges;
    rp->stats.extents = keep.extents;
    rp->stats.too_large = keep.too_large;
    rp->stats.pool_bytes = keep.pool_bytes;
    rp->stats.tlut_bytes = keep.tlut_bytes;
    rp->stats.frame_draws = keep.frame_draws;
    rp->stats.lists_unplanned = keep.lists_unplanned;
    wl_gx_regs_init(&rp->regs);
    wl_gx_regs_init(&rp->snap);
    wl_gx_parser_free(&rp->parser);
    memset(&hooks, 0, sizeof hooks);
    wl_gx_parser_init(&rp->parser, &rp->regs, &hooks);
    rp->playing = true;
    rp->state_done = rp->restored = false;
    rp->tlut_used = 0;
    rp->head_n = rp->pass_left = rp->since_drain = 0;
    rp->pass_emit = rp->pass_prim = rp->pending = rp->holding = false;
    rp->hold_n = 0;
}

bool wl_gx_replay_play_end(WlGxReplay *rp) {
    // (a command the recording ends inside is not sent: its first bytes alone would hang GX at the drain)
    rp->holding = false;
    rp->hold_n = 0;
    restore(rp);
    if (rp->pending && !rp->stats.hung) {
        (void)drain(rp);
    }
    return !rp->stats.lost && !rp->stats.hung;
}
