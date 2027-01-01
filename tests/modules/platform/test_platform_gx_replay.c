// SPDX-License-Identifier: MIT
// The recording played again on a GX (gx_replay.h) over a synthetic recording made by gx_record.h's recorder: a
// textured triangle of an indexed position array (its base below the first index read), a TLUT loaded before the
// frame, an EFB copy. The plan holds every range; the commands sent, read back by gx_record.h's parser, set the moved
// addresses (CP's array base, the texture, the copy's destination, the TLUT's source) and draw the triangle once; the
// memory lands where the moved base reads it, after a drain; leave= and stop= cut the draws as the host player
// numbers them, sync drains a draw, and a drain that never comes back ends the play with the hang's draws. A frame
// whose commands come in two pieces cut inside its first triangle has the triangle's memory record between them (the
// recorder's order); the triangle is held whole, so no drain and no memory write ever falls inside a command (card
// 39's hang), and nohold sends it in pieces as before.
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "wl/base/endian.h"
#include "wl/platform/gx_record.h"
#include "wl/platform/gx_replay.h"

#define ARRAY 0x1100u // the position array's base (indices 2..4 read)
#define TEXTURE 0x2000u
#define TLUT 0x3000u
#define COPY 0x4000u
#define PHYS 0x10800000u

static uint8_t g_b[1024];
static uint32_t g_n;
static uint8_t g_mem[0x8000];

static void put8(uint32_t v) {
    g_b[g_n++] = (uint8_t)v;
}
static void put16(uint32_t v) {
    put8(v >> 8);
    put8(v);
}
static void put32(uint32_t v) {
    put16(v >> 16);
    put16(v);
}
static void bp(uint32_t reg, uint32_t v) {
    put8(0x61);
    put32(reg << 24 | (v & 0xFFFFFFu));
}
static void cp(uint32_t reg, uint32_t v) {
    put8(0x08);
    put8(reg);
    put32(v);
}

static bool mem_read(void *user, uint32_t address, void *dst, uint32_t bytes) {
    (void)user;
    if (address > sizeof g_mem || bytes > sizeof g_mem - address) {
        return false;
    }
    memcpy(dst, g_mem + address, bytes);
    return true;
}

static uint8_t *g_file;
static uint32_t g_file_n;

static WlResult file_write(void *user, const void *data, uint32_t bytes) {
    (void)user;
    g_file = realloc(g_file, g_file_n + bytes);
    memcpy(g_file + g_file_n, data, bytes);
    g_file_n += bytes;
    return WL_OK;
}

// a triangle of positions 2, 3, 4 (8-bit indices) and a direct colour
static void triangle(void) {
    put8(0x90);
    put16(3);
    for (unsigned v = 0; v < 3u; v++) {
        put8(2u + v);
        put32(0xFF0000FFu);
    }
}

static uint32_t g_cut; // the frame's commands fed in two pieces cut after this many bytes (0: one piece)

// the recording: the state (and a TLUT load) in the shadow, then a frame of `draws` triangles and an EFB copy
static void record(unsigned draws) {
    static WlGxRecorder rec;
    WlGxRecordSink sink = {NULL, file_write};

    for (unsigned i = 0; i < sizeof g_mem; i++) {
        g_mem[i] = (uint8_t)(i * 7u + 1u);
    }
    free(g_file);
    g_file = NULL;
    g_file_n = 0;
    wl_gx_recorder_init(&rec, mem_read, NULL);
    g_n = 0;
    cp(0x50, 2u << 9 | 1u << 13); // POS 8-bit index, CLR0 direct
    cp(0x60, 0);
    cp(0x70, 1u | 4u << 1 | 5u << 14); // XYZ f32, RGBA8888
    cp(0x80, 0);
    cp(0x90, 0);
    cp(0xA0, ARRAY);
    cp(0xB0, 12);
    bp(0x00, 1u << 4 | 1u << 0); // one channel, one texture coordinate, one stage
    bp(0x28, 0u | 1u << 6);       // stage 0: map 0
    bp(0x80, 0);                  // map 0: no mipmaps
    bp(0x84, 0);
    bp(0x88, 7u | 7u << 10 | 6u << 20); // 8 x 8 RGBA8
    bp(0x94, TEXTURE >> 5);
    bp(0x64, TLUT >> 5);
    bp(0x65, 0x10u | 2u << 10); // (TMEM slot 0x10, 32 entries)
    bp(0x4F, 0x00FF);
    bp(0x50, 0x0000);
    wl_gx_recorder_feed(&rec, g_b, g_n);
    wl_gx_recorder_begin(&rec, &sink, "frame 1\nfb_width 640\nefb_height 480\n");
    g_n = 0;
    for (unsigned d = 0; d < draws; d++) {
        triangle();
    }
    bp(0x49, 0);
    bp(0x4A, 63u | 63u << 10);
    bp(0x4B, COPY >> 5);
    bp(0x4D, 32);
    bp(0x52, 6u << 4);
    if (g_cut != 0u && g_cut < g_n) {
        wl_gx_recorder_feed(&rec, g_b, g_cut);
        wl_gx_recorder_feed(&rec, g_b + g_cut, g_n - g_cut);
    } else {
        wl_gx_recorder_feed(&rec, g_b, g_n);
    }
    wl_gx_recorder_end(&rec);
}

// the sink: the commands kept, the drains counted (the n-th of them failing with `fail_at`)
static struct {
    uint8_t *b;
    uint32_t n, drains, fail_at, draws_seen, memory_calls;
    uint32_t drained_at; // the commands' bytes at the last drain
    uint32_t undrained;  // memory records written with commands sent since the last drain
    uint32_t inside;     // drains and memory writes with a command's first bytes sent and not its last
} g_s;

// the bytes sent so far end at a command's end (read by a parser of their own)
static bool at_command_end(void) {
    WlGxRegs r;
    WlGxParser p;
    bool end;

    wl_gx_regs_init(&r);
    wl_gx_parser_init(&p, &r, NULL);
    end = wl_gx_parser_feed(&p, g_s.b, g_s.n) && p.part_n == 0u && !p.in_primitive;
    wl_gx_parser_free(&p);
    return end;
}

static void s_fifo(void *user, const uint8_t *b, uint32_t n) {
    (void)user;
    g_s.b = realloc(g_s.b, g_s.n + n);
    memcpy(g_s.b + g_s.n, b, n);
    g_s.n += n;
}
static bool s_drain(void *user) {
    (void)user;
    g_s.drains++;
    g_s.drained_at = g_s.n;
    g_s.inside += at_command_end() ? 0u : 1u;
    return g_s.fail_at == 0u || g_s.drains < g_s.fail_at;
}
static void s_memory(void *user, void *cpu, uint32_t bytes) {
    (void)user;
    (void)cpu;
    (void)bytes;
    // (the first is the TLUT's scratch, before any record: memory no command has read)
    if (g_s.memory_calls++ != 0u && g_s.n != g_s.drained_at) {
        g_s.undrained++;
    }
    g_s.inside += at_command_end() ? 0u : 1u;
}
static void s_draw(void *user, uint32_t index, uint8_t opcode, uint32_t vertices, bool sent) {
    (void)user;
    (void)index;
    (void)opcode;
    (void)vertices;
    g_s.draws_seen += sent ? 1u : 0u;
}

static void records(WlGxReplay *rp) {
    for (uint32_t at = 12; at + 5u <= g_file_n;) {
        uint32_t n = wl_rd_le32(g_file + at + 1);
        wl_gx_replay_record(rp, (char)g_file[at], g_file + at + 5, n);
        at += 5u + n;
    }
}

static WlGxReplay g_rp;
static uint8_t *g_pool;

// both passes of the recording with `opt`; the sink's account in g_s
static void play(const WlGxReplayOptions *opt, uint32_t fail_at) {
    WlGxReplaySink sink = {NULL, s_fifo, s_drain, s_memory, s_draw};
    uint32_t pool_bytes = 0;

    free(g_s.b);
    memset(&g_s, 0, sizeof g_s);
    g_s.fail_at = fail_at;
    wl_gx_replay_free(&g_rp);
    wl_gx_replay_init(&g_rp, opt, &sink);
    records(&g_rp);
    (void)wl_gx_replay_plan_end(&g_rp, &pool_bytes);
    free(g_pool);
    g_pool = calloc(1, pool_bytes);
    wl_gx_replay_play_begin(&g_rp, g_pool, PHYS);
    records(&g_rp);
    (void)wl_gx_replay_play_end(&g_rp);
}

// the commands sent read back: their registers and primitives
static WlGxRegs g_regs;
static WlGxParser g_parser;

static bool parse_sent(void) {
    wl_gx_regs_init(&g_regs);
    wl_gx_parser_init(&g_parser, &g_regs, NULL);
    return wl_gx_parser_feed(&g_parser, g_s.b, g_s.n);
}

TEST draws_parsed(void) {
    WlGxReplayOptions o;

    memset(&o, 0, sizeof o);
    ASSERT(wl_gx_replay_parse_draws(&o, "3,7-9,12"));
    ASSERT_EQ(3u, o.leaves);
    ASSERT(!wl_gx_replay_left_out(&o, 2));
    ASSERT(wl_gx_replay_left_out(&o, 3));
    ASSERT(wl_gx_replay_left_out(&o, 8));
    ASSERT(!wl_gx_replay_left_out(&o, 10));
    o.only = true;
    ASSERT(wl_gx_replay_left_out(&o, 10));
    ASSERT(!wl_gx_replay_left_out(&o, 12));
    memset(&o, 0, sizeof o);
    ASSERT(!wl_gx_replay_parse_draws(&o, "9-3"));
    memset(&o, 0, sizeof o);
    ASSERT(!wl_gx_replay_parse_draws(&o, "3,"));
    memset(&o, 0, sizeof o);
    ASSERT(!wl_gx_replay_parse_draws(&o, "x"));
    memset(&o, 0, sizeof o);
    ASSERT(wl_gx_replay_parse_option(&o, "stop=40"));
    ASSERT(wl_gx_replay_parse_option(&o, "only=5-6"));
    ASSERT(!wl_gx_replay_parse_option(&o, "leave=1")); // (not with only=)
    ASSERT(wl_gx_replay_parse_option(&o, "sync"));
    ASSERT(wl_gx_replay_parse_option(&o, "inval"));
    ASSERT(!wl_gx_replay_parse_option(&o, "stop=0"));
    ASSERT(!wl_gx_replay_parse_option(&o, "fast"));
    {
        char t[128];
        wl_gx_replay_options_text(&o, t, sizeof t);
        ASSERT_STR_EQ("stop=40 only=5-6 sync inval", t);
    }
    PASS();
}

TEST addresses_moved(void) {
    WlGxReplayOptions o;
    uint32_t base, tex;
    const uint8_t *elements;

    memset(&o, 0, sizeof o);
    record(1);
    play(&o, 0);
    ASSERT(!g_rp.stats.lost && !g_rp.stats.hung);
    ASSERT_EQ(1u, g_rp.stats.frame_draws);
    ASSERT_EQ(1u, g_rp.stats.sent);
    ASSERT_EQ(1u, g_rp.stats.tluts);
    ASSERT(g_rp.stats.extents >= 3u);
    base = wl_gx_replay_address(&g_rp, ARRAY);
    tex = wl_gx_replay_address(&g_rp, TEXTURE);
    ASSERT(base >= PHYS && base < PHYS + g_rp.stats.pool_bytes);
    ASSERT_EQ(ARRAY & 31u, base & 31u);
    ASSERT_EQ(0u, tex & 31u);
    // the elements read (2..4) where the moved base reads them, as memory held them
    elements = wl_gx_replay_cpu(&g_rp, ARRAY + 2u * 12u, 36);
    ASSERT(elements != NULL);
    ASSERT_MEM_EQ(g_mem + ARRAY + 24u, elements, 36);
    ASSERT_EQ(g_pool + (base - PHYS) + 24u, elements);
    ASSERT_MEM_EQ(g_mem + TEXTURE, wl_gx_replay_cpu(&g_rp, TEXTURE, 256), 256);
    // the commands sent set the moved addresses and draw once
    ASSERT(parse_sent());
    ASSERT_EQ_FMT(base, g_regs.cp[0xA0], "0x%08x");
    ASSERT_EQ_FMT(tex >> 5, g_regs.bp[0x94], "0x%06x");
    ASSERT_EQ_FMT(wl_gx_replay_address(&g_rp, COPY) >> 5, g_regs.bp[0x4B], "0x%06x");
    ASSERT_EQ_FMT(wl_gx_replay_address(&g_rp, TLUT) >> 5, g_regs.bp[0x64], "0x%06x");
    ASSERT_EQ(0x10u | 2u << 10, g_regs.bp[0x65] & 0x1FFFFFu);
    ASSERT_EQ(6u << 4, g_regs.bp[0x52]); // (the frame's copy, last)
    ASSERT_EQ(1u, (uint32_t)g_parser.primitives);
    ASSERT_EQ(1u, g_s.draws_seen);
    // every memory record after a drain (the commands before it done first)
    ASSERT(g_s.memory_calls >= 3u);
    ASSERT_EQ(0u, g_s.undrained);
    PASS();
}

TEST draws_cut(void) {
    WlGxReplayOptions o;

    record(3);
    memset(&o, 0, sizeof o);
    ASSERT(wl_gx_replay_parse_option(&o, "leave=1"));
    play(&o, 0);
    ASSERT(parse_sent());
    ASSERT_EQ(2u, (uint32_t)g_parser.primitives);
    ASSERT_EQ(1u, g_rp.stats.left_out);
    ASSERT_EQ(6u << 4, g_regs.bp[0x52]); // (the copy after them still sent)
    memset(&o, 0, sizeof o);
    o.stop_after = 2;
    play(&o, 0);
    ASSERT(parse_sent());
    ASSERT_EQ(2u, (uint32_t)g_parser.primitives);
    ASSERT(g_rp.stats.stopped);
    ASSERT(g_regs.bp[0x52] != (6u << 4)); // (the frame's copy, after the stop, not sent)
    memset(&o, 0, sizeof o);
    ASSERT(wl_gx_replay_parse_option(&o, "only=2"));
    ASSERT(wl_gx_replay_parse_option(&o, "sync"));
    play(&o, 0);
    ASSERT(parse_sent());
    ASSERT_EQ(1u, (uint32_t)g_parser.primitives);
    ASSERT_EQ(1u, g_rp.stats.sent);
    ASSERT(g_s.drains >= 2u);
    PASS();
}

TEST hang_named(void) {
    WlGxReplayOptions o;
    uint32_t sent_at_hang;

    record(3);
    memset(&o, 0, sizeof o);
    o.sync = true;
    play(&o, 0);
    ASSERT_EQ(3u, g_rp.stats.sent);
    // the drains: the one before the memory, then a draw each, then the end's; the second draw's never comes back
    ASSERT_EQ(5u, g_s.drains);
    play(&o, 3);
    ASSERT(g_rp.stats.hung);
    ASSERT_EQ(1u, g_rp.stats.hung_from);
    ASSERT_EQ(1u, g_rp.stats.hung_to);
    sent_at_hang = g_s.n;
    ASSERT(parse_sent());
    ASSERT_EQ(2u, (uint32_t)g_parser.primitives); // (nothing after the hung drain)
    ASSERT_EQ(1u, g_s.draws_seen);                // (the hung draw not reported as drawn)
    ASSERT(sent_at_hang > 0u);
    PASS();
}

TEST whole_or_pieces(void) {
    WlGxReplayOptions o;
    uint8_t *whole;
    uint32_t whole_n;

    record(2);
    memset(&o, 0, sizeof o);
    play(&o, 0);
    whole_n = g_s.n;
    whole = malloc(whole_n);
    memcpy(whole, g_s.b, whole_n);
    // the same play with the commands fed three bytes at a time
    {
        WlGxReplaySink sink = {NULL, s_fifo, s_drain, s_memory, s_draw};
        uint32_t pool_bytes = 0;

        for (int pass = 0; pass < 2; pass++) {
            if (pass == 0) {
                free(g_s.b);
                memset(&g_s, 0, sizeof g_s);
                wl_gx_replay_free(&g_rp);
                wl_gx_replay_init(&g_rp, &o, &sink);
            } else {
                (void)wl_gx_replay_plan_end(&g_rp, &pool_bytes);
                free(g_pool);
                g_pool = calloc(1, pool_bytes);
                wl_gx_replay_play_begin(&g_rp, g_pool, PHYS);
            }
            for (uint32_t at = 12; at + 5u <= g_file_n;) {
                uint32_t n = wl_rd_le32(g_file + at + 1);

                if (g_file[at] == 'C') {
                    for (uint32_t k = 0; k < n; k += 3u) {
                        wl_gx_replay_commands(&g_rp, g_file + at + 5 + k, n - k < 3u ? n - k : 3u);
                    }
                } else {
                    wl_gx_replay_record(&g_rp, (char)g_file[at], g_file + at + 5, n);
                }
                at += 5u + n;
            }
        }
        (void)wl_gx_replay_play_end(&g_rp);
    }
    ASSERT_EQ(whole_n, g_s.n);
    ASSERT_MEM_EQ(whole, g_s.b, whole_n);
    free(whole);
    PASS();
}

TEST memory_inside_a_primitive(void) {
    WlGxReplayOptions o;
    uint8_t *whole;
    uint32_t whole_n, at, c_before_m = 0;
    bool m_between = false;

    // the same frame in one piece: the commands as they should go
    g_cut = 0;
    record(2);
    memset(&o, 0, sizeof o);
    play(&o, 0);
    ASSERT_EQ(0u, g_s.inside);
    ASSERT_EQ(0u, g_rp.stats.held_records);
    whole_n = g_s.n;
    whole = malloc(whole_n);
    memcpy(whole, g_s.b, whole_n);
    // cut inside the first triangle (its opcode and count, then one vertex of its three): C, the triangle's M, C
    g_cut = 3u + 5u;
    record(2);
    g_cut = 0;
    for (at = 12; at + 5u <= g_file_n; at += 5u + wl_rd_le32(g_file + at + 1)) {
        if (g_file[at] == 'C') {
            c_before_m++;
        } else if (g_file[at] == 'M' && c_before_m == 1u) {
            m_between = true;
        }
    }
    ASSERT(m_between);
    play(&o, 0);
    ASSERT_EQ(0u, g_s.inside);
    ASSERT_EQ(1u, g_rp.stats.held_records);
    ASSERT_EQ(3u + 3u * 5u, g_rp.stats.held_max);
    ASSERT_EQ(0u, g_s.undrained);
    ASSERT_EQ(whole_n, g_s.n);
    ASSERT_MEM_EQ(whole, g_s.b, whole_n);
    ASSERT_EQ(2u, g_s.draws_seen);
    // with sync too: a drain a draw, none inside one
    o.sync = true;
    play(&o, 0);
    ASSERT_EQ(0u, g_s.inside);
    ASSERT_EQ(2u, g_s.draws_seen);
    // nohold: the console player's way, the triangle's first bytes in the FIFO when the drain before its memory is sent
    memset(&o, 0, sizeof o);
    ASSERT(wl_gx_replay_parse_option(&o, "nohold"));
    play(&o, 0);
    ASSERT(g_s.inside >= 1u);
    ASSERT_EQ(0u, g_rp.stats.held_records);
    ASSERT_EQ(whole_n, g_s.n);
    {
        char text[64];

        wl_gx_replay_options_text(&o, text, sizeof text);
        ASSERT_STR_EQ("nohold", text);
    }
    free(whole);
    PASS();
}

SUITE(gx_replay_suite) {
    RUN_TEST(draws_parsed);
    RUN_TEST(addresses_moved);
    RUN_TEST(draws_cut);
    RUN_TEST(hang_named);
    RUN_TEST(whole_or_pieces);
    RUN_TEST(memory_inside_a_primitive);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(gx_replay_suite);
    GREATEST_MAIN_END();
}
