// SPDX-License-Identifier: MIT
// What the GX recording's shadow costs (wl/platform/gx_record.h: armed by the title's switch "gxfifo", it decodes
// every FIFO command from GX_Init on), counted under qemu (tools/qemu_icount.py --per):
//   bench_gx_shadow <file.gxf> <runs>
// The recording's FIFO bytes (its 'C' records, a frame's commands) fed to a recorder in the shadow (not recording),
// from the register file the recording began with ('S'), in pieces of 32 KB as the console's pump reads the ring,
// `runs` times: (runs 3 - runs 1) / 2 is the shadow's cost a frame of that game's. The file is the console's (an
// SD card's shots/*.gxf: game data, never in the repository); without one ("-"), a synthetic frame of BP writes.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/base/endian.h"
#include "wl/platform/gx_record.h"

static bool no_memory(void *user, uint32_t address, void *dst, uint32_t bytes) {
    (void)user;
    (void)address;
    (void)dst;
    (void)bytes;
    return false;
}

static void load_state(WlGxRegs *r, const uint8_t *b, uint32_t n) {
    uint32_t at = 0, k;
    uint32_t *parts[8] = {r->bp, r->cp, r->xf, r->bp_known, r->cp_known, r->xf_known, r->tev_reg, r->tev_konst};
    const uint32_t counts[8] = {256u, 256u, WL_GX_XF_WORDS, 8u, 8u, WL_GX_XF_KNOWN_WORDS, 8u, 8u};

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
        for (k = 0; k < c && at + 4u <= n; k++, at += 4u) {
            parts[i][k] = wl_rd_le32(b + at);
        }
    }
}

static uint8_t *read_file(const char *path, size_t *bytes) {
    FILE *f = fopen(path, "rb");
    uint8_t *b = NULL;
    long n;

    if (f == NULL || fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET) != 0 ||
        (b = malloc((size_t)n)) == NULL || fread(b, 1, (size_t)n, f) != (size_t)n) {
        free(b);
        b = NULL;
    }
    if (f != NULL) {
        fclose(f);
    }
    *bytes = b != NULL ? (size_t)n : 0u;
    return b;
}

// a synthetic frame: 4000 BP writes (0x61, the register, 24 bits of value) and a NOP after each
static uint8_t *synthetic(uint32_t *bytes) {
    uint32_t at = 0;
    uint8_t *b = malloc(4000u * 6u);
    if (b == NULL) {
        return NULL;
    }
    for (uint32_t i = 0; i < 4000u; i++) {
        b[at] = 0x61;
        wl_wr_be32(b + at + 1u, (uint32_t)(0x28u + (i % 16u)) << 24 | ((i * 2654435761u) >> 8));
        b[at + 5u] = 0x00;
        at += 6u;
    }
    *bytes = at;
    return b;
}

int main(int argc, char **argv) {
    static WlGxRecorder rec;
    static WlGxRegs start;
    size_t file_bytes = 0;
    uint8_t *file = argc > 1 && strcmp(argv[1], "-") != 0 ? read_file(argv[1], &file_bytes) : NULL;
    unsigned runs = argc > 2 ? (unsigned)atoi(argv[2]) : 1u;
    uint8_t *cmd = NULL;
    uint32_t cmd_bytes = 0;

    wl_gx_regs_init(&start);
    if (file != NULL && file_bytes >= 12u && memcmp(file, "WLGXFIFO", 8) == 0) {
        cmd = malloc(file_bytes);
        for (size_t at = 12u; cmd != NULL && at + 5u <= file_bytes;) {
            char tag = (char)file[at];
            uint32_t n = wl_rd_le32(file + at + 1u);
            const uint8_t *b = file + at + 5u;
            if (n > file_bytes - at - 5u) {
                break;
            }
            if (tag == 'S') {
                load_state(&start, b, n);
            } else if (tag == 'C') {
                memcpy(cmd + cmd_bytes, b, n);
                cmd_bytes += n;
            }
            at += 5u + n;
        }
    } else {
        cmd = synthetic(&cmd_bytes);
    }
    if (cmd == NULL) {
        fprintf(stderr, "bench_gx_shadow: no commands\n");
        return 1;
    }
    for (unsigned r = 0; r < runs; r++) {
        if (r != 0u) {
            wl_gx_parser_free(&rec.parser);
        }
        wl_gx_recorder_init(&rec, no_memory, NULL);
        rec.regs = start;
        for (uint32_t at = 0; at < cmd_bytes; at += 32768u) {
            uint32_t n = cmd_bytes - at < 32768u ? cmd_bytes - at : 32768u;
            (void)wl_gx_recorder_feed(&rec, cmd + at, n);
        }
    }
    printf("%u runs of %u command bytes: lost %d, %u commands GX does not know, %u primitives of a size not known\n",
           runs, (unsigned)cmd_bytes, wl_gx_recorder_lost(&rec) ? 1 : 0, (unsigned)rec.parser.bad,
           (unsigned)rec.parser.unknown_size);
    wl_gx_parser_free(&rec.parser);
    free(cmd);
    free(file);
    return 0;
}
