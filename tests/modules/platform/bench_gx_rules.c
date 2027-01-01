// SPDX-License-Identifier: MIT
// What the GX rules (gx_rules.h) cost a draw: a synthetic frame of the direct layer's shape fed `repeat` times
// in 64 KB pieces (as the console's ring is fed, wii/gx_direct_wii.c). Each draw binds a texture (seven BP
// writes), sets its TEV stage (order, colour, alpha), loads a position matrix (XF, 12 words), its descriptor
// and format (CP), and draws 60 vertices of 24 bytes. Counted under qemu (tools/qemu_icount.py --per):
//     qemu_icount.py --per <draws * 10> --base "bench_gx_rules 1" bench_gx_rules 11
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/gx_rules.h"

#define DRAWS 500u
#define VERTICES 60u

static uint8_t g_b[DRAWS * (VERTICES * 24u + 160u) + 4096u];
static uint32_t g_n;

static void put8(uint32_t v) {
    g_b[g_n++] = (uint8_t)v;
}
static void put32(uint32_t v) {
    put8(v >> 24);
    put8(v >> 16);
    put8(v >> 8);
    put8(v);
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

static void frame(void) {
    uint32_t d, i;

    g_n = 0;
    put8(0x10);
    put32(0x1008);
    put32(0x11);
    put8(0x10);
    put32(0x1009);
    put32(1);
    put8(0x10);
    put32(0x103F);
    put32(1);
    put8(0x10);
    put32(0x1040);
    put32(5u << 7);
    cp(0x87, 1u << 31);
    cp(0x97, 0);
    bp(0x00, 0x11);
    bp(0x40, 0x17);
    bp(0x41, 0x18);
    bp(0x43, 0x41);
    bp(0xF3, 7u << 16 | 7u << 19);
    for (d = 0; d < DRAWS; d++) {
        unsigned map = d & 3u;

        bp(0x80 + map, 0x90);
        bp(0x84 + map, 0);
        bp(0x88 + map, 63u | 63u << 10 | (d & 1u ? 14u : 4u) << 20);
        bp(0x8C + map, (map * 0x800u) | 0xD8000u);
        bp(0x90 + map, (0x4000u + map * 0x800u) | 0xD8000u);
        bp(0x94 + map, (0x100000u + d * 0x2000u) >> 5);
        bp(0x98 + map, 0);
        bp(0x28, map | 0x40u | 7u << 19);
        bp(0xC0, 0x8F8AFu);
        bp(0xC1, 0x8F2F0u);
        put8(0x10);
        put32(11u << 16 | 0);
        for (i = 0; i < 12u; i++) {
            put32(0x3F800000u);
        }
        cp(0x50, 1u << 9 | 1u << 13);
        cp(0x60, 1);
        cp(0x77, 1u | 4u << 1 | 1u << 13 | 5u << 14 | 1u << 21 | 4u << 22 | 1u << 30);
        put8(0x9F); // (a strip)
        put8(0);
        put8(VERTICES);
        memset(g_b + g_n, 0x3F, VERTICES * 24u);
        g_n += VERTICES * 24u;
    }
    bp(0x52, 1u << 14 | 1u << 11);
}

int main(int argc, char **argv) {
    static WlGxRules r;
    unsigned repeat = argc > 1 ? (unsigned)atoi(argv[1]) : 1u, k;
    uint32_t at;

    frame();
    wl_gx_rules_init(&r);
    r.log = false;
    for (k = 0; k < repeat; k++) {
        for (at = 0; at < g_n;) {
            uint32_t piece = g_n - at < 0x10000u ? g_n - at : 0x10000u;
            uint32_t got = wl_gx_rules_feed(&r, g_b + at, piece, at);

            if (!r.in_step) {
                fprintf(stderr, "out of step at %u\n", (unsigned)(at + got));
                return 1;
            }
            at += got != 0 ? got : piece;
        }
    }
    printf("%u frames of %u draws: %llu commands, %u primitives, %u broken\n", repeat, DRAWS,
           (unsigned long long)r.commands, (unsigned)r.primitives, (unsigned)wl_gx_rules_broken(&r));
    return 0;
}
