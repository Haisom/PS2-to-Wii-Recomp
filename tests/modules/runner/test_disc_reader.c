// SPDX-License-Identifier: MIT
// wl_ps2_disc on synthetic images (no game data): one file, pieces of any size with reads across
// them, the subset pack (its reads, its missing sectors, its checks of a bad header or index), all
// under the host's sd:/ (a temporary directory). Runs on the host and ppc-be.
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "host/disc/wl_ps2_disc.h"
#include "wl/platform/host/fs_host.h"

#define SECTORS 21u
#define DISC_BYTES (SECTORS * WL_PS2_DISC_SECTOR)

static char g_dir[256];
static uint8_t g_disc[DISC_BYTES];

static uint8_t pattern(uint64_t i) {
    return (uint8_t)(i * 7u + (i >> 11) * 13u + (i >> 5));
}

static void host_path(char *out, size_t cap, const char *name) {
    snprintf(out, cap, "%s/%s", g_dir, name);
}

static void write_file(const char *name, const void *data, size_t size) {
    char path[512];
    host_path(path, sizeof path, name);
    FILE *f = fopen(path, "wb");
    if (f == NULL || (size > 0 && fwrite(data, 1, size, f) != size)) {
        perror(path);
        exit(2);
    }
    fclose(f);
}

static void remove_file(const char *name) {
    char path[512];
    host_path(path, sizeof path, name);
    remove(path);
}

// Writes `data` as `<prefix>.000`, ... of `piece` bytes each; returns the count.
static unsigned write_pieces(const char *prefix, const uint8_t *data, size_t size, size_t piece) {
    unsigned n = 0;
    for (size_t off = 0; off < size; off += piece, ++n) {
        char name[128];
        snprintf(name, sizeof name, "%s.%03u", prefix, n);
        write_file(name, data + off, size - off < piece ? size - off : piece);
    }
    return n;
}

static void wr32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static void wr64(uint8_t *p, uint64_t v) {
    wr32(p, (uint32_t)v);
    wr32(p + 4, (uint32_t)(v >> 32));
}

typedef struct {
    uint32_t first, count;
} R;

// A pack of `g_disc` holding `ranges`, as ps2_disc.py writes it. Returns its size.
static size_t make_pack(uint8_t *out, const R *ranges, uint32_t n) {
    memset(out, 0, WL_PS2_DISC_PACK_HEADER);
    memcpy(out, WL_PS2_DISC_PACK_MAGIC, 8);
    wr32(out + 8, WL_PS2_DISC_PACK_VERSION);
    wr32(out + 12, WL_PS2_DISC_SECTOR);
    wr64(out + 16, DISC_BYTES);
    wr32(out + 24, n);
    uint64_t index = WL_PS2_DISC_PACK_HEADER;
    uint64_t data = (index + (uint64_t)n * WL_PS2_DISC_PACK_ENTRY + WL_PS2_DISC_SECTOR - 1) / WL_PS2_DISC_SECTOR *
                    WL_PS2_DISC_SECTOR;
    wr64(out + 32, index);
    wr64(out + 40, data);
    memset(out + index, 0, (size_t)(data - index));
    uint64_t at = data;
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t *e = out + index + (size_t)i * WL_PS2_DISC_PACK_ENTRY;
        wr32(e, ranges[i].first);
        wr32(e + 4, ranges[i].count);
        wr64(e + 8, at);
        size_t bytes = (size_t)ranges[i].count * WL_PS2_DISC_SECTOR;
        memcpy(out + at, g_disc + (size_t)ranges[i].first * WL_PS2_DISC_SECTOR, bytes);
        at += bytes;
    }
    return (size_t)at;
}

static uint8_t g_pack[DISC_BYTES + 8192];
static uint8_t g_buf[DISC_BYTES];

// Every read of a grid of offsets and sizes gives the disc's bytes.
static int reads_match(WlPs2Disc *d) {
    static const uint64_t offs[] = {0, 1, 2047, 2048, 3000, 6143, 9000, 20000, DISC_BYTES - 5000, DISC_BYTES - 1};
    static const size_t sizes[] = {0, 1, 2, 2048, 3001, 7000, 20000};
    for (size_t i = 0; i < sizeof offs / sizeof offs[0]; ++i) {
        for (size_t k = 0; k < sizeof sizes / sizeof sizes[0]; ++k) {
            if (offs[i] + sizes[k] > DISC_BYTES) {
                continue;
            }
            memset(g_buf, 0xEE, sizes[k]);
            if (wl_ps2_disc_read(d, offs[i], g_buf, sizes[k]) != WL_OK ||
                memcmp(g_buf, g_disc + offs[i], sizes[k]) != 0) {
                printf("read at %llu of %zu differs\n", (unsigned long long)offs[i], sizes[k]);
                return 0;
            }
        }
    }
    return wl_ps2_disc_read(d, 0, g_buf, DISC_BYTES) == WL_OK && memcmp(g_buf, g_disc, DISC_BYTES) == 0;
}

TEST one_file_reads_as_the_disc(void) {
    write_file("one.iso", g_disc, DISC_BYTES);
    WlPs2Disc *d;
    ASSERT_EQ(WL_OK, wl_ps2_disc_open(&d, "sd:/one.iso"));
    ASSERT_EQ(WL_PS2_DISC_ISO, wl_ps2_disc_kind(d));
    ASSERT_EQ((uint64_t)DISC_BYTES, wl_ps2_disc_size(d));
    ASSERT(reads_match(d));
    ASSERT_EQ(WL_ERR_RANGE, wl_ps2_disc_read(d, DISC_BYTES - 1, g_buf, 2));
    ASSERT_EQ(WL_ERR_RANGE, wl_ps2_disc_read(d, UINT64_MAX, g_buf, 1));
    ASSERT_EQ(WL_ERR_ARG, wl_ps2_disc_read(d, 0, NULL, 1));
    wl_ps2_disc_close(d);
    remove_file("one.iso");
    PASS();
}

TEST pieces_of_any_size_read_across(void) {
    // sizes that are and are not sectors; 3000 makes 15 pieces, more than the open handles
    static const size_t piece_sizes[] = {3000, 4096, 10000, DISC_BYTES - 1, DISC_BYTES};
    for (size_t i = 0; i < sizeof piece_sizes / sizeof piece_sizes[0]; ++i) {
        unsigned n = write_pieces("cut", g_disc, DISC_BYTES, piece_sizes[i]);
        WlPs2Disc *d;
        ASSERT_EQ(WL_OK, wl_ps2_disc_open(&d, "sd:/cut"));
        ASSERT_EQ(WL_PS2_DISC_PIECES, wl_ps2_disc_kind(d));
        ASSERT_EQ(n, wl_ps2_disc_pieces(d));
        ASSERT_EQ((uint64_t)DISC_BYTES, wl_ps2_disc_size(d));
        ASSERT(reads_match(d));
        // backwards, one byte at a time across a boundary, to move the open handles about
        for (uint64_t off = DISC_BYTES; off-- > 0;) {
            if (off % 997u == 0) {
                uint8_t b;
                ASSERT_EQ(WL_OK, wl_ps2_disc_read(d, off, &b, 1));
                ASSERT_EQ(g_disc[off], b);
            }
        }
        wl_ps2_disc_close(d);
        for (unsigned k = 0; k < n; ++k) {
            char name[64];
            snprintf(name, sizeof name, "cut.%03u", k);
            remove_file(name);
        }
    }
    PASS();
}

TEST bad_pieces_are_refused(void) {
    WlPs2Disc *d = (WlPs2Disc *)1;
    ASSERT_EQ(WL_ERR_NOT_FOUND, wl_ps2_disc_open(&d, "sd:/nothing"));
    ASSERT_EQ(NULL, d);
    ASSERT_EQ(WL_ERR_ARG, wl_ps2_disc_open(&d, ""));
    ASSERT_EQ(WL_ERR_ARG, wl_ps2_disc_open(NULL, "sd:/x"));
    // a middle piece shorter than the first
    write_file("bad.000", g_disc, 4096);
    write_file("bad.001", g_disc, 2048);
    write_file("bad.002", g_disc, 2048);
    ASSERT_EQ(WL_ERR_FORMAT, wl_ps2_disc_open(&d, "sd:/bad"));
    // the last larger than the first
    remove_file("bad.002");
    write_file("bad.001", g_disc, 8192);
    ASSERT_EQ(WL_ERR_FORMAT, wl_ps2_disc_open(&d, "sd:/bad"));
    // an empty piece
    write_file("bad.001", g_disc, 0);
    ASSERT_EQ(WL_ERR_FORMAT, wl_ps2_disc_open(&d, "sd:/bad"));
    remove_file("bad.000");
    remove_file("bad.001");
    // an empty file
    write_file("empty.iso", g_disc, 0);
    ASSERT_EQ(WL_ERR_FORMAT, wl_ps2_disc_open(&d, "sd:/empty.iso"));
    remove_file("empty.iso");
    PASS();
}

static const R k_ranges[] = {{0, 1}, {3, 4}, {7, 2}, {16, 5}}; // 3..8 touch: two ranges side by side

TEST a_pack_serves_its_ranges_and_names_a_missing_sector(void) {
    size_t size = make_pack(g_pack, k_ranges, 4);
    for (int cut = 0; cut < 2; ++cut) {
        unsigned n = 0;
        if (cut) {
            n = write_pieces("pack", g_pack, size, 5000);
        } else {
            write_file("p.wlpk", g_pack, size);
        }
        WlPs2Disc *d;
        ASSERT_EQ(WL_OK, wl_ps2_disc_open(&d, cut ? "sd:/pack" : "sd:/p.wlpk"));
        ASSERT_EQ(WL_PS2_DISC_PACK, wl_ps2_disc_kind(d));
        ASSERT_EQ((uint64_t)DISC_BYTES, wl_ps2_disc_size(d));
        uint32_t ranges;
        uint64_t sectors;
        wl_ps2_disc_pack_info(d, &ranges, &sectors);
        ASSERT_EQ(4u, ranges);
        ASSERT_EQ(12u, (unsigned)sectors);
        ASSERT_EQ(UINT32_MAX, wl_ps2_disc_missing(d));
        // inside ranges, and across the two that touch
        static const struct {
            uint64_t off;
            size_t size;
        } ok[] = {{0, 2048}, {100, 1000}, {3 * 2048, 6 * 2048}, {4 * 2048 + 7, 4000}, {16 * 2048, 5 * 2048},
                  {DISC_BYTES - 1, 1}};
        for (size_t i = 0; i < sizeof ok / sizeof ok[0]; ++i) {
            memset(g_buf, 0xEE, ok[i].size);
            ASSERT_EQ(WL_OK, wl_ps2_disc_read(d, ok[i].off, g_buf, ok[i].size));
            ASSERT_MEM_EQ(g_disc + ok[i].off, g_buf, ok[i].size);
        }
        // outside: the first sector missing is named
        ASSERT_EQ(WL_ERR_NOT_FOUND, wl_ps2_disc_read(d, 1 * 2048, g_buf, 10));
        ASSERT_EQ(1u, wl_ps2_disc_missing(d));
        ASSERT_EQ(WL_ERR_NOT_FOUND, wl_ps2_disc_read(d, 7 * 2048, g_buf, 3 * 2048));
        ASSERT_EQ(9u, wl_ps2_disc_missing(d));
        ASSERT_EQ(WL_ERR_NOT_FOUND, wl_ps2_disc_read(d, 15 * 2048 + 2047, g_buf, 2));
        ASSERT_EQ(15u, wl_ps2_disc_missing(d));
        ASSERT_EQ(WL_ERR_RANGE, wl_ps2_disc_read(d, DISC_BYTES, g_buf, 1));
        wl_ps2_disc_close(d);
        if (cut) {
            for (unsigned k = 0; k < n; ++k) {
                char name[64];
                snprintf(name, sizeof name, "pack.%03u", k);
                remove_file(name);
            }
        } else {
            remove_file("p.wlpk");
        }
    }
    PASS();
}

static WlResult open_altered(size_t size, size_t at, const void *bytes, size_t n) {
    static uint8_t copy[sizeof g_pack];
    memcpy(copy, g_pack, size);
    memcpy(copy + at, bytes, n);
    write_file("bad.wlpk", copy, size);
    WlPs2Disc *d = NULL;
    WlResult r = wl_ps2_disc_open(&d, "sd:/bad.wlpk");
    wl_ps2_disc_close(d);
    remove_file("bad.wlpk");
    return r;
}

TEST a_bad_pack_is_refused(void) {
    size_t size = make_pack(g_pack, k_ranges, 4);
    uint8_t w[8];
    ASSERT_EQ(WL_OK, open_altered(size, 0, "WLPS2PAK", 8));
    wr32(w, 2);
    ASSERT_EQ(WL_ERR_VERSION, open_altered(size, 8, w, 4));
    wr32(w, 2352);
    ASSERT_EQ(WL_ERR_FORMAT, open_altered(size, 12, w, 4)); // sector size
    wr64(w, DISC_BYTES + 1);
    ASSERT_EQ(WL_ERR_FORMAT, open_altered(size, 16, w, 8)); // not whole sectors
    wr32(w, 0x10000000u);
    ASSERT_EQ(WL_ERR_FORMAT, open_altered(size, 24, w, 4)); // more ranges than the file holds
    wr64(w, size + 1);
    ASSERT_EQ(WL_ERR_FORMAT, open_altered(size, 32, w, 8)); // the index past the end
    const size_t e1 = WL_PS2_DISC_PACK_HEADER + WL_PS2_DISC_PACK_ENTRY;
    wr32(w, 0);
    ASSERT_EQ(WL_ERR_FORMAT, open_altered(size, e1, w, 4)); // overlaps range 0 (sector 0)
    ASSERT_EQ(WL_ERR_FORMAT, open_altered(size, e1 + 4, w, 4)); // empty
    wr32(w, 20);
    ASSERT_EQ(WL_ERR_FORMAT, open_altered(size, e1 + 4, w, 4)); // past the disc
    wr64(w, size - 2048);
    ASSERT_EQ(WL_ERR_FORMAT, open_altered(size, e1 + 8, w, 8)); // its data past the pack's end
    wr64(w, 0);
    ASSERT_EQ(WL_ERR_FORMAT, open_altered(size, e1 + 8, w, 8)); // its data before the data
    // cut short: the last range's data missing
    write_file("short.wlpk", g_pack, size - 1);
    WlPs2Disc *d = NULL;
    ASSERT_EQ(WL_ERR_FORMAT, wl_ps2_disc_open(&d, "sd:/short.wlpk"));
    remove_file("short.wlpk");
    PASS();
}

TEST an_empty_pack_answers_for_the_disc_and_serves_nothing(void) {
    size_t size = make_pack(g_pack, NULL, 0);
    write_file("none.wlpk", g_pack, size);
    WlPs2Disc *d;
    ASSERT_EQ(WL_OK, wl_ps2_disc_open(&d, "sd:/none.wlpk"));
    ASSERT_EQ((uint64_t)DISC_BYTES, wl_ps2_disc_size(d));
    ASSERT_EQ(WL_ERR_NOT_FOUND, wl_ps2_disc_read(d, 0, g_buf, 1));
    ASSERT_EQ(WL_OK, wl_ps2_disc_read(d, 0, g_buf, 0));
    wl_ps2_disc_close(d);
    remove_file("none.wlpk");
    PASS();
}

SUITE(ps2_disc) {
    RUN_TEST(one_file_reads_as_the_disc);
    RUN_TEST(pieces_of_any_size_read_across);
    RUN_TEST(bad_pieces_are_refused);
    RUN_TEST(a_pack_serves_its_ranges_and_names_a_missing_sector);
    RUN_TEST(a_bad_pack_is_refused);
    RUN_TEST(an_empty_pack_answers_for_the_disc_and_serves_nothing);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    const char *base = getenv("TMPDIR");
    snprintf(g_dir, sizeof g_dir, "%s/wl_ps2_disc_XXXXXX", base != NULL ? base : "/tmp");
    if (mkdtemp(g_dir) == NULL) {
        perror("mkdtemp");
        return 2;
    }
    for (uint64_t i = 0; i < DISC_BYTES; ++i) {
        g_disc[i] = pattern(i);
    }
    wl_host_fs_set_root(WL_DEVICE_SD, g_dir);
    if (wl_platform_fs_mount(WL_DEVICE_SD) != WL_OK) {
        printf("cannot mount %s\n", g_dir);
        return 2;
    }
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(ps2_disc);
    wl_platform_fs_unmount(WL_DEVICE_SD);
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", g_dir); // our own mkdtemp name
    int rc = system(cmd);
    (void)rc;
    GREATEST_MAIN_END();
}
