// SPDX-License-Identifier: MIT
// Writes straight to the SD card (wl/platform/fs.h): which writes go straight, and a write's commands along a
// fragmented file's runs over a synthetic card (every byte where the file's map puts it, no command across a run
// or over the size cap, nothing else touched), the counts' line. Growing files written ahead (fs.h) on the host's
// fake card: the same bytes as through the C library alone for every way of writing a new file, in far fewer and
// larger commands, the file trimmed to its length, a failed write and a refused file still right.
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "greatest.h"
#include "wl/platform/fat_map.h"
#include "wl/platform/fs.h"
#include "wl/platform/host/fs_host.h"
#include "wl/platform/mem_census.h"
#include "wl/platform/platform.h"

#define CARD_SECTORS 4096u
#define SPC 8u // sectors a cluster (4 KB)

typedef struct {
    uint8_t *bytes;     // CARD_SECTORS sectors
    uint32_t commands;  // calls
    uint32_t largest;   // sectors in the largest
    uint32_t fail_at;   // the call that fails (1-based; 0: none)
    uint32_t sector[64], count[64];
} Card;

static bool card_write(void *user, uint32_t sector, uint32_t count, const void *src) {
    Card *c = user;
    if (c->commands < 64u) {
        c->sector[c->commands] = sector;
        c->count[c->commands] = count;
    }
    c->commands++;
    if (c->fail_at != 0u && c->commands == c->fail_at) {
        return false;
    }
    if (sector + count > CARD_SECTORS) {
        return false;
    }
    memcpy(c->bytes + (size_t)sector * 512u, src, (size_t)count * 512u);
    c->largest = count > c->largest ? count : c->largest;
    return true;
}

// A volume whose data starts at sector 100, and a file of 40 clusters in four runs (10 at cluster 50, 3 at 7,
// 20 at 300, 7 at 61).
static WlFatVolume g_vol = {.base = 0, .fat = 4, .data = 100, .entries = 500, .cluster_sectors = SPC, .sector_bytes = 512,
                            .bits = 32};
static WlFatRun g_runs[] = {{0, 50, 10}, {10, 7, 3}, {13, 300, 20}, {33, 61, 7}};
static WlFatMap g_map = {.runs = g_runs, .count = 4, .cap = 4, .clusters = 40, .first = 50};

static uint32_t sector_of(uint64_t offset) {
    uint32_t s;
    uint64_t run;
    return wl_fat_map_find(&g_vol, &g_map, offset, &s, &run) ? s : 0xFFFFFFFFu;
}

TEST which_writes_go_straight(void) {
    uintptr_t a = 0x1000;
    uint32_t m = WL_FS_WRITE_MIN;
    ASSERT_EQ(WL_FS_WRITE_STRAIGHT, wl_fs_write_way(true, 4096, m, a, 1u << 20, false, false));
    ASSERT_EQ(WL_FS_WRITE_OFF, wl_fs_write_way(false, 4096, m, a, 1u << 20, false, false));
    ASSERT_EQ(WL_FS_WRITE_SMALL, wl_fs_write_way(true, 4096, m - 512u, a, 1u << 20, false, false));
    ASSERT_EQ(WL_FS_WRITE_PART, wl_fs_write_way(true, 4097, m, a, 1u << 20, false, false));
    ASSERT_EQ(WL_FS_WRITE_PART, wl_fs_write_way(true, 4096, m + 1u, a, 1u << 20, false, false));
    ASSERT_EQ(WL_FS_WRITE_PART, wl_fs_write_way(true, 4096, m, a + 4u, 1u << 20, false, false));
    ASSERT_EQ(WL_FS_WRITE_GROWS, wl_fs_write_way(true, (1u << 20) - m + 512u, m, a, 1u << 20, false, false));
    ASSERT_EQ(WL_FS_WRITE_STRAIGHT, wl_fs_write_way(true, (1u << 20) - m, m, a, 1u << 20, false, false));
    ASSERT_EQ(WL_FS_WRITE_SHARED, wl_fs_write_way(true, 0, m, a, 1u << 20, true, false));
    ASSERT_EQ(WL_FS_WRITE_WINDOW, wl_fs_write_way(true, 0, m, a, 1u << 20, false, true));
    PASS();
}

TEST a_write_lands_where_the_map_says(void) {
    Card c = {0};
    c.bytes = calloc(CARD_SECTORS, 512u);
    uint32_t len = 40u * SPC * 512u; // the whole file
    uint8_t *src = malloc(len);
    ASSERT(c.bytes != NULL && src != NULL);
    // every (offset, length) in sectors across the runs' edges, at two size caps
    const uint32_t caps[] = {3u, WL_FS_WRITE_MAX_SECTORS};
    for (uint32_t k = 0; k < 2u; k++) {
        for (uint32_t first = 0; first < 40u * SPC; first += 7u) {
            for (uint32_t n = 1; first + n <= 40u * SPC; n += 13u) {
                memset(c.bytes, 0xEE, (size_t)CARD_SECTORS * 512u);
                for (uint32_t i = 0; i < n * 512u; i++) {
                    src[i] = (uint8_t)(first * 31u + i * 7u + n);
                }
                c.commands = 0;
                c.largest = 0;
                uint32_t counted = 0;
                ASSERT_EQ(WL_OK, wl_fs_write_runs(&g_vol, &g_map, (uint64_t)first * 512u, src, n * 512u, caps[k],
                                                  card_write, &c, &counted));
                ASSERT_EQ(c.commands, counted);
                ASSERT(c.largest <= caps[k]);
                // each written sector holds its bytes; every other sector of the card is untouched
                uint32_t touched = 0;
                for (uint32_t s = 0; s < n; s++) {
                    uint32_t at = sector_of((uint64_t)(first + s) * 512u);
                    ASSERT(at < CARD_SECTORS);
                    ASSERT_MEM_EQ(src + (size_t)s * 512u, c.bytes + (size_t)at * 512u, 512u);
                }
                for (uint32_t s = 0; s < CARD_SECTORS; s++) {
                    touched += c.bytes[(size_t)s * 512u] != 0xEE || c.bytes[(size_t)s * 512u + 511u] != 0xEE;
                }
                ASSERT(touched <= n);
                // a command never crosses a run: its sectors are the file's next ones
                for (uint32_t i = 0, sec = first; i < c.commands && i < 64u; i++) {
                    ASSERT_EQ(sector_of((uint64_t)sec * 512u), c.sector[i]);
                    ASSERT_EQ(sector_of((uint64_t)(sec + c.count[i] - 1u) * 512u), c.sector[i] + c.count[i] - 1u);
                    sec += c.count[i];
                }
            }
        }
    }
    // the whole file at the default cap: one command a run
    c.commands = 0;
    ASSERT_EQ(WL_OK, wl_fs_write_runs(&g_vol, &g_map, 0, src, len, WL_FS_WRITE_MAX_SECTORS, card_write, &c, NULL));
    ASSERT_EQ(4u, c.commands);
    free(src);
    free(c.bytes);
    PASS();
}

TEST a_bad_write_is_refused(void) {
    Card c = {0};
    c.bytes = calloc(CARD_SECTORS, 512u);
    static uint8_t src[8192];
    ASSERT(c.bytes != NULL);
    ASSERT_EQ(WL_ERR_ARG, wl_fs_write_runs(&g_vol, &g_map, 100, src, 1024, 8, card_write, &c, NULL));
    ASSERT_EQ(WL_ERR_ARG, wl_fs_write_runs(&g_vol, &g_map, 512, src, 1000, 8, card_write, &c, NULL));
    ASSERT_EQ(WL_ERR_ARG, wl_fs_write_runs(&g_vol, &g_map, 512, src, 1024, 0, card_write, &c, NULL));
    ASSERT_EQ(0u, c.commands);
    // past the map: what lies inside it is written, then WL_ERR_RANGE
    ASSERT_EQ(WL_ERR_RANGE, wl_fs_write_runs(&g_vol, &g_map, 40u * SPC * 512u - 1024u, src, 2048, 8, card_write, &c,
                                             NULL));
    ASSERT_EQ(1u, c.commands);
    // the card's failure
    c.commands = 0;
    c.fail_at = 2;
    ASSERT_EQ(WL_ERR_IO, wl_fs_write_runs(&g_vol, &g_map, 0, src, 8192, 4, card_write, &c, NULL));
    ASSERT_EQ(2u, c.commands);
    free(c.bytes);
    PASS();
}

TEST the_writes_line_says_what_went_where(void) {
    WlPlatformFsWrites w = {.calls = 12, .kib = 3072, .us = 500000, .commands = 30};
    w.refused[WL_FS_WRITE_SMALL] = 5;
    w.refused[WL_FS_WRITE_GROWS] = 2;
    w.refused[WL_FS_WRITE_WINDOW] = 1;
    char line[300];
    wl_fs_writes_format(&w, line, sizeof line);
    ASSERT_STR_EQ("sd: writes straight to the card: 12 (3072 KB in 500 ms, 6.00 MB/s, 30 commands); through libfat "
                  "instead: small 5, part sectors 0, growing 2, shared 0, window 1, after a failure 0",
                  line);
    char cut[20];
    wl_fs_writes_format(&w, cut, sizeof cut);
    ASSERT_EQ(19u, strlen(cut));
    PASS();
}

SUITE(fs_write) {
    RUN_TEST(which_writes_go_straight);
    RUN_TEST(a_write_lands_where_the_map_says);
    RUN_TEST(a_bad_write_is_refused);
    RUN_TEST(the_writes_line_says_what_went_where);
}


// ---- growing files written ahead (fs.h) ------------------------------------------------------------------------

static char g_dir[256];

static uint8_t pat(uint64_t at) {
    return (uint8_t)((at * 2654435761u) >> 13 ^ at);
}

// A new file "sd:/<name>" written by `way`: 0 the log stream's way (64 KB calls from 8 bytes past an aligned
// buffer), 1 a small header then calls of odd sizes, 2 aligned calls of 1 MB (straight from the caller), 3 appends
// by write_at with flushes and writes in place among them (a new file is not read: O_WRONLY), 4 small writes past
// WL_FS_GROW_AFTER.
static WlResult write_file(const char *name, uint32_t way, uint64_t total) {
    char path[64];
    snprintf(path, sizeof path, "sd:/%s", name);
    WlPlatformFile *f = NULL;
    WlResult r = wl_platform_fs_open(path, WL_FILE_WRITE_NEW, &f);
    if (r != WL_OK) {
        return r;
    }
    uint8_t *mem = aligned_alloc(32, (2u << 20) + 64u);
    if (mem == NULL) {
        wl_platform_fs_close(f);
        return WL_ERR_NOMEM;
    }
    uint64_t at = 0;
    uint32_t i = 0;
    while (r == WL_OK && at < total) {
        uint32_t n = way == 0u   ? 64u << 10
                     : way == 1u ? (i == 0u ? 17u : 40000u + (i * 7919u) % 90000u)
                     : way == 2u ? 1u << 20
                     : way == 3u ? 50000u + (i % 3u) * 33000u
                                 : 100u + i % 400u;
        n = total - at < n ? (uint32_t)(total - at) : n;
        uint8_t *p = mem + (way == 0u ? 8u : way == 2u ? 0u : i % 32u);
        for (uint32_t k = 0; k < n; k++) {
            p[k] = pat(at + k);
        }
        if (way == 3u) {
            r = wl_platform_fs_write_at(f, at, p, n);
            if (r == WL_OK && i % 7u == 3u) {
                r = wl_platform_fs_flush(f);
            }
            if (r == WL_OK && i % 9u == 5u && at > 4096u) {
                r = wl_platform_fs_write_at(f, 1000u, p, 0u) == WL_OK ? WL_OK : WL_ERR_IO; // (nothing, mid-file)
                uint8_t again[3] = {pat(1000u), pat(1001u), pat(1002u)};
                r = r == WL_OK ? wl_platform_fs_write_at(f, 1000u, again, 3u) : r;
            }
        } else {
            r = wl_platform_fs_write(f, p, n);
        }
        if (r == WL_OK && wl_platform_fs_size(f) != at + n) {
            r = WL_ERR_STATE;
        }
        at += n;
        i++;
    }
    free(mem);
    wl_platform_fs_close(f);
    return r;
}

// The file's bytes are pat's, and it is `total` bytes long on the disk.
static bool file_right(const char *name, uint64_t total) {
    char real[512];
    snprintf(real, sizeof real, "%s/%s", g_dir, name);
    struct stat st;
    FILE *fp = fopen(real, "rb");
    if (fp == NULL || stat(real, &st) != 0 || (uint64_t)st.st_size != total) {
        if (fp != NULL) {
            fclose(fp);
        }
        return false;
    }
    bool same = true;
    static uint8_t buf[65536];
    for (uint64_t at = 0; same && at < total;) {
        size_t n = fread(buf, 1, sizeof buf, fp);
        same = n > 0u;
        for (size_t k = 0; same && k < n; k++) {
            same = buf[k] == pat(at + k);
        }
        at += n;
    }
    fclose(fp);
    return same;
}

static uint32_t cmds(const WlFsCmdCounts *c) {
    uint32_t n = 0;
    for (uint32_t k = 0; k < WL_FS_CMD_CLASSES; k++) {
        n += c->n[1][k];
    }
    return n;
}

static void mount_dir(void) {
    if (g_dir[0] == '\0') {
        // (fsync on a disk behind a busy machine takes minutes: the files go to a tmpfs when there is one)
        const char *base = getenv("TMPDIR");
        if (base == NULL && access("/dev/shm", W_OK | X_OK) == 0) {
            base = "/dev/shm";
        }
        snprintf(g_dir, sizeof g_dir, "%s/wlfs_grow_XXXXXX", base != NULL ? base : "/tmp");
        if (mkdtemp(g_dir) == NULL) {
            g_dir[0] = '\0';
            return;
        }
    }
    wl_host_fs_set_root(WL_DEVICE_SD, g_dir);
    wl_platform_fs_mount(WL_DEVICE_SD);
}

TEST the_reserve_steps(void) {
    uint32_t c = 32u << 10;
    ASSERT_EQ((uint64_t)WL_FS_GROW_STEP_MIN + c, wl_fs_grow_reserve(c, c));                   // the smallest step
    ASSERT_EQ((uint64_t)(24u << 20), wl_fs_grow_reserve(16u << 20, c));                       // half
    ASSERT_EQ((uint64_t)(132u << 20), wl_fs_grow_reserve(100u << 20, c));                     // the largest step
    ASSERT_EQ((uint64_t)WL_FS_GROW_STEP_MIN + (64u << 10), wl_fs_grow_reserve(40000u, c));   // whole clusters
    ASSERT_EQ(0xFFFFFFF0ull, wl_fs_grow_reserve(0xFFFFFFF0ull, c));                           // FAT's largest file
    PASS();
}

// Every way of writing: the same bytes and length grown ahead as through the C library alone.
TEST a_grown_file_is_the_same(void) {
    mount_dir();
    ASSERT(g_dir[0] != '\0');
    const uint64_t sizes[] = {3000u, (5u << 20) + 77u, 9u << 20};
    for (uint32_t way = 0; way < 5u; way++) {
        for (uint32_t k = 0; k < 3u; k++) {
            uint64_t total = way == 4u ? (1u << 20) + 333u : sizes[k];
            wl_platform_fs_grow_ahead_set(false);
            ASSERT_EQ(WL_OK, write_file("old.bin", way, total));
            wl_platform_fs_grow_ahead_set(true);
            WlPlatformFsGrows g0, g1;
            wl_platform_fs_grows(&g0);
            ASSERT_EQ(WL_OK, write_file("new.bin", way, total));
            wl_platform_fs_grows(&g1);
            ASSERT(file_right("old.bin", total));
            ASSERT(file_right("new.bin", total));
            if (total >= WL_FS_GROW_AFTER) {
                ASSERT(way == 3u ? g1.files > g0.files : g1.files == g0.files + 1u); // (it grew ahead; way 3 again
                                                                                     // after each flush)
            }
            ASSERT_EQ(0u, g1.refused[WL_FS_GROW_FAILED] - g0.refused[WL_FS_GROW_FAILED]);
        }
    }
    PASS();
}

// 64 MB the log stream's way: one command a cluster through the C library, a buffer a command grown ahead.
TEST a_grown_file_takes_few_commands(void) {
    mount_dir();
    const uint64_t total = 64u << 20;
    WlFsCmdCounts c0, c1;
    wl_platform_fs_grow_ahead_set(false);
    wl_fs_fake_card_reset();
    ASSERT_EQ(WL_OK, write_file("old.bin", 0u, total));
    wl_platform_fs_sd_counts(&c0);
    wl_platform_fs_grow_ahead_set(true);
    wl_fs_fake_card_reset();
    WlPlatformFsGrows g0, g1;
    wl_platform_fs_grows(&g0);
    ASSERT_EQ(WL_OK, write_file("new.bin", 0u, total));
    wl_platform_fs_sd_counts(&c1);
    wl_platform_fs_grows(&g1);
    ASSERT(file_right("new.bin", total));
    printf("64 MB in 64 KB writes: through libfat %u commands (9-64: %u), grown ahead %u (256+: %u, 9-64: %u, 1: %u), "
           "%u steps, %u KB trimmed\n",
           cmds(&c0), c0.n[1][2], cmds(&c1), c1.n[1][4], c1.n[1][2], c1.n[1][0], g1.steps - g0.steps,
           g1.trimmed_kib - g0.trimmed_kib);
    ASSERT_EQ((uint32_t)(total / WL_FS_FAKE_CLUSTER), c0.n[1][2]);               // a cluster a command
    ASSERT_EQ((uint32_t)(total / WL_FS_GROW_STAGE), c1.n[1][4]); // a buffer a command
    // besides: each step's sync before the map (the window, both FATs, the directory entry, FSInfo), the first
    // map's check, the trim and the close's sync
    uint32_t steps = g1.steps - g0.steps;
    ASSERT(cmds(&c1) <= (uint32_t)(total / WL_FS_GROW_STAGE) + 5u * (steps + 1u) + 4u);
    ASSERT(cmds(&c1) < cmds(&c0) / 7u);
    ASSERT(c1.kib[1] >= total / 1024u && c1.kib[1] < total / 1024u + 1024u); // (the FATs' pages besides)
    ASSERT(g1.steps - g0.steps <= 12u);
    ASSERT_EQ((uint32_t)(total / WL_FS_GROW_STAGE), g1.commands - g0.commands);
    PASS();
}

static uint32_t g_fail_writes; // the next write calls that fail (the fault hook)

static bool fail_some(void *user, const char *path, bool write) {
    (void)user;
    (void)path;
    if (write && g_fail_writes > 0u) {
        g_fail_writes--;
        return g_fail_writes == 0u;
    }
    return false;
}

// A write straight to the card that fails: the buffer through the C library, the file right, the handle refused.
TEST a_failed_straight_write_falls_back(void) {
    mount_dir();
    WlPlatformFsGrows g0, g1;
    wl_platform_fs_grows(&g0);
    g_fail_writes = 40u; // (well inside the file: after the first straight writes)
    wl_platform_fs_fault_set(fail_some, NULL);
    WlResult r = write_file("new.bin", 2u, 9u << 20);
    wl_platform_fs_fault_set(NULL, NULL);
    wl_platform_fs_grows(&g1);
    ASSERT(r == WL_OK || r == WL_ERR_IO);
    if (r == WL_OK) {
        ASSERT(file_right("new.bin", 9u << 20));
    }
    // a fault on the straight write itself (way 2 makes few C library writes): counted, and the bytes right
    g_fail_writes = 1u;
    wl_platform_fs_fault_set(fail_some, NULL);
    wl_platform_fs_grows(&g0);
    ASSERT_EQ(WL_OK, write_file("new.bin", 2u, 9u << 20));
    wl_platform_fs_fault_set(NULL, NULL);
    wl_platform_fs_grows(&g1);
    ASSERT_EQ(g0.refused[WL_FS_GROW_FAILED] + 1u, g1.refused[WL_FS_GROW_FAILED]);
    ASSERT(file_right("new.bin", 9u << 20));
    PASS();
}

// More files than WL_FS_GROW_FILES at once: the last through the C library, every one right.
TEST too_many_growing_files(void) {
    mount_dir();
    WlPlatformFile *f[WL_FS_GROW_FILES + 1u];
    char name[WL_FS_GROW_FILES + 1u][32];
    static uint8_t chunk[64u << 10];
    WlPlatformFsGrows g0, g1;
    wl_platform_fs_grows(&g0);
    for (uint32_t i = 0; i <= WL_FS_GROW_FILES; i++) {
        snprintf(name[i], sizeof name[i], "sd:/many%u.bin", (unsigned)i);
        ASSERT_EQ(WL_OK, wl_platform_fs_open(name[i], WL_FILE_WRITE_NEW, &f[i]));
    }
    for (uint64_t at = 0; at < (2u << 20); at += sizeof chunk) {
        for (uint32_t k = 0; k < sizeof chunk; k++) {
            chunk[k] = pat(at + k);
        }
        for (uint32_t i = 0; i <= WL_FS_GROW_FILES; i++) {
            ASSERT_EQ(WL_OK, wl_platform_fs_write(f[i], chunk, sizeof chunk));
        }
    }
    for (uint32_t i = 0; i <= WL_FS_GROW_FILES; i++) {
        wl_platform_fs_close(f[i]);
        ASSERT(file_right(name[i] + 4, 2u << 20));
    }
    wl_platform_fs_grows(&g1);
    ASSERT_EQ(g0.files + WL_FS_GROW_FILES, g1.files);
    ASSERT_EQ(g0.refused[WL_FS_GROW_BUSY] + 1u, g1.refused[WL_FS_GROW_BUSY]);
    PASS();
}

TEST the_grows_line_says_what_went_where(void) {
    WlPlatformFsGrows g = {.files = 3, .kib = 1048576, .us = 100000000u, .commands = 4100, .steps = 30,
                           .trimmed_kib = 9000, .early = 2};
    g.refused[WL_FS_GROW_BUSY] = 1;
    char line[300];
    wl_fs_grows_format(&g, line, sizeof line);
    ASSERT_STR_EQ("sd: growing files written ahead: 3 (1048576 KB in 100000 ms, 10.23 MB/s, 4100 commands, 30 steps, "
                  "9000 KB trimmed, 2 trimmed early); through libfat instead: no memory 0, busy 1, card full 0, after a "
                  "failure 0",
                  line);
    PASS();
}

// A file that expects a length grows from its first write, extended to that length in one step (no trim when it
// ends there); one that expects nothing, or under WL_FS_GROW_EXPECT_MIN, is libfat's; the buffers are kept.
TEST an_expected_file_grows_once(void) {
    mount_dir();
    uint32_t c = WL_FS_FAKE_CLUSTER;
    ASSERT_EQ((uint64_t)(1u << 20), wl_fs_grow_reserve_for(1u << 20, 4096u, c));              // the length expected
    ASSERT_EQ((uint64_t)928u << 10, wl_fs_grow_reserve_for(921654u, 300000u, c));             // in whole clusters
    ASSERT_EQ(wl_fs_grow_reserve(3u << 20, c), wl_fs_grow_reserve_for(2u << 20, 3u << 20, c)); // past it: steps
    ASSERT_EQ(wl_fs_grow_reserve(5000u, c), wl_fs_grow_reserve_for(WL_FS_EXPECT_STREAM, 5000u, c));
    ASSERT_EQ(WL_ERR_ARG, wl_platform_fs_expect(NULL, 1u));
    WlPlatformFsGrows g0, g1;
    for (uint32_t i = 0; i < 6u; i++) {
        uint64_t total = 921654u + i * 70000u;
        char path[64];
        snprintf(path, sizeof path, "sd:/exp%u.bin", (unsigned)i);
        WlPlatformFile *f = NULL;
        ASSERT_EQ(WL_OK, wl_platform_fs_open(path, WL_FILE_WRITE_NEW, &f));
        ASSERT_EQ(WL_OK, wl_platform_fs_expect(f, i == 5u ? total - 100000u : total));
        wl_platform_fs_grows(&g0);
        static uint8_t buf[15360];
        for (uint64_t at = 0; at < total;) {
            uint32_t n = at == 0u ? 54u : total - at < sizeof buf ? (uint32_t)(total - at) : (uint32_t)sizeof buf;
            for (uint32_t k = 0; k < n; k++) {
                buf[k] = pat(at + k);
            }
            ASSERT_EQ(WL_OK, wl_platform_fs_write(f, buf, n));
            ASSERT_EQ(WL_ERR_STATE, wl_platform_fs_expect(f, total)); // (after its first write)
            at += n;
        }
        wl_platform_fs_close(f);
        wl_platform_fs_grows(&g1);
        ASSERT(file_right(path + 4, total));
        ASSERT_EQ(g0.files + 1u, g1.files);                    // (from its first write)
        ASSERT_EQ(i == 5u ? 2u : 1u, g1.steps - g0.steps);    // (one step; past the length expected, a second)
        if (i < 5u) {
            ASSERT(g1.trimmed_kib - g0.trimmed_kib < WL_FS_FAKE_CLUSTER / 1024u); // (only its last cluster's rest)
        }
        ASSERT_EQ(0u, g1.refused[WL_FS_GROW_NOMEM] - g0.refused[WL_FS_GROW_NOMEM]);
    }
    // "sdgrowexpected": nothing expected, or a small length, is libfat's; by default a write of 1 MB grows ahead
    for (uint32_t i = 0; i < 3u; i++) {
        wl_platform_fs_grow_all_set(i == 2u);
        WlPlatformFile *f = NULL;
        ASSERT_EQ(WL_OK, wl_platform_fs_open("sd:/plain.bin", WL_FILE_WRITE_NEW, &f));
        if (i == 1u) {
            ASSERT_EQ(WL_OK, wl_platform_fs_expect(f, WL_FS_GROW_EXPECT_MIN - 1u));
        }
        static uint8_t big[1u << 20];
        for (uint32_t k = 0; k < sizeof big; k++) {
            big[k] = pat(k);
        }
        wl_platform_fs_grows(&g0);
        ASSERT_EQ(WL_OK, wl_platform_fs_write(f, big, sizeof big));
        wl_platform_fs_close(f);
        wl_platform_fs_grows(&g1);
        ASSERT_EQ(g0.files + (i == 2u ? 1u : 0u), g1.files);
        ASSERT(file_right("plain.bin", sizeof big));
    }
    PASS();
}

// ---- a console run's new files on the fake card (its model of FatFs and libdvm's 4-page cache) ----------------

// "sd:/<name>" made as that run's writer made it: 0 a texture-trace dump (calls of up to 16 KB from a text buffer
// not aligned), 1 a shot (a 54-byte header, then 60 calls of 15360 bytes), 2 a stream (64 KB calls from 8 bytes past
// an aligned buffer). `log`: the log's lines appended between the calls, synced every 8th.
static WlResult write_shape(const char *name, uint32_t shape, uint64_t total, bool log, bool expect) {
    char path[64];
    snprintf(path, sizeof path, "sd:/x/%s", name);
    (void)wl_platform_fs_mkdir("sd:/x");
    WlPlatformFile *f = NULL, *lg = NULL;
    WlResult r = wl_platform_fs_open(path, WL_FILE_WRITE_NEW, &f);
    if (r == WL_OK && log) {
        r = wl_platform_fs_open("sd:/log.txt", WL_FILE_READ_WRITE, &lg);
    }
    uint8_t *mem = aligned_alloc(32, (1u << 20) + 64u);
    if (mem != NULL) {
        memset(mem, 0x5a, (1u << 20) + 64u);
    }
    if (r != WL_OK || mem == NULL) {
        free(mem);
        wl_platform_fs_close(f);
        wl_platform_fs_close(lg);
        return r != WL_OK ? r : WL_ERR_NOMEM;
    }
    if (expect && shape != 0u && wl_platform_fs_expect(f, shape == 1u ? total : WL_FS_EXPECT_STREAM) != WL_OK) {
        r = WL_ERR_STATE;
    }
    uint64_t at = 0;
    for (uint32_t i = 0; r == WL_OK && at < total; i++) {
        uint32_t n = shape == 0u ? 15000u + (i * 389u) % 1300u : shape == 1u ? (i == 0u ? 54u : 15360u) : 64u << 10;
        n = total - at < n ? (uint32_t)(total - at) : n;
        uint8_t *p = mem + (shape == 0u ? 3u : shape == 2u ? 8u : 0u); // (its bytes not checked: commands only)
        r = wl_platform_fs_write(f, p, n);
        at += n;
        if (r == WL_OK && lg != NULL) {
            static const char line[] = "[I][xx] a line of the log, about as long as most of them are on a card\n";
            r = wl_platform_fs_write_at(lg, wl_platform_fs_size(lg), line, sizeof line - 1u);
            if (r == WL_OK && i % 8u == 7u) {
                r = wl_platform_fs_flush(lg);
            }
        }
    }
    free(mem);
    wl_platform_fs_close(f);
    wl_platform_fs_close(lg);
    return r;
}

typedef struct {
    uint32_t w[WL_FS_CMD_CLASSES], reads, writes;
} Shape;

// mode: 0 libfat ("sdgrowold"), 1 every new file past WL_FS_GROW_AFTER, its length not given (that run's
// writer), 2 the same with the shot's length and the stream given (the default with play.c's and log_writer.c's
// calls), 3 only the files that give one ("sdgrowexpected").
static Shape shape_counts(const char *name, uint32_t shape, uint64_t total, bool log, uint32_t mode) {
    wl_platform_fs_grow_ahead_set(mode != 0u);
    wl_platform_fs_grow_all_set(mode != 3u);
    wl_fs_fake_card_reset();
    Shape out = {{0}, 0, 0};
    if (write_shape(name, shape, total, log, mode >= 2u) != WL_OK) {
        out.writes = UINT32_MAX;
        return out;
    }
    WlFsCmdCounts c;
    wl_platform_fs_sd_counts(&c);
    for (uint32_t k = 0; k < WL_FS_CMD_CLASSES; k++) {
        out.w[k] = c.n[1][k];
        out.writes += c.n[1][k];
        out.reads += c.n[0][k];
    }
    wl_platform_fs_grow_ahead_set(true);
    wl_platform_fs_grow_all_set(true);
    return out;
}

// Each file of that run's writer in each mode of shape_counts: the commands the fake card counts.
TEST console_runs_files_by_way(void) {
    mount_dir();
    static const struct {
        const char *name;
        uint32_t shape;
        uint64_t total;
    } files[] = {{"trace100.txt", 0u, 100u << 10}, {"trace500.txt", 0u, 500u << 10}, {"shot.bmp", 1u, 921654u},
                 {"stream.bin", 2u, 16u << 20}};
    static const char *const ways[] = {"libfat", "grown", "grown+length", "expected only"};
    for (uint32_t i = 0; i < 4u; i++) {
        for (uint32_t log = 0; log < 2u; log++) {
            Shape s[4];
            for (uint32_t m = 0; m < 4u; m++) {
                s[m] = shape_counts(files[i].name, files[i].shape, files[i].total, log != 0u, m);
                ASSERT(s[m].writes != UINT32_MAX);
            }
            printf("%-13s %5u KB%s:", files[i].name, (unsigned)(files[i].total >> 10), log ? " + log" : "      ");
            for (uint32_t m = 0; m < 4u; m++) {
                printf("  %s %u writes (1:%u 9-64:%u 256+:%u) %u reads;", ways[m], s[m].writes, s[m].w[0], s[m].w[2],
                       s[m].w[4], s[m].reads);
            }
            printf("\n");
            // the default: never more commands than libfat with the log's lines among them (as on a card), and
            // never more than 2 more alone; a file that gives no length in "sdgrowexpected" is libfat's
            if (log) {
                ASSERT(s[2].writes + s[2].reads <= s[0].writes + s[0].reads);
            }
            ASSERT(s[2].writes + s[2].reads <= s[0].writes + s[0].reads + 2u);
            if (files[i].shape == 0u) {
                ASSERT_EQ(s[0].writes, s[3].writes);
            }
        }
    }
    PASS();
}

// The buffers had at the start (on the console the second, asked mid-run, failed 4 times): both now, counted in
// the census, and not again; the files that grow use them
static size_t census_row(const char *name) {
    static WlMemCensus c;
    wl_mem_census_take(&c);
    for (uint32_t i = 0; i < c.count; i++) {
        if (strcmp(c.rows[i].name, name) == 0) {
            return c.rows[i].report.bytes;
        }
    }
    return SIZE_MAX;
}

TEST the_buffers_had_at_the_start(void) {
    ASSERT_EQ(WL_OK, wl_platform_fs_grow_reserve());
    ASSERT_EQ((size_t)WL_FS_GROW_FILES * WL_FS_GROW_STAGE, census_row("card grow"));
    ASSERT_EQ(WL_OK, wl_platform_fs_grow_reserve()); // (kept: none taken again)
    ASSERT_EQ((size_t)WL_FS_GROW_FILES * WL_FS_GROW_STAGE, census_row("card grow"));
    PASS();
}

// ---- tev.bin: a file grown ahead, trimmed at each flush, grown again after other files took clusters ----------

// A console run's 24 records of sd:/gxconf/tev.bin (bytes; the file: a 32-byte header, the records, an 8-byte END).
static const uint32_t k_tev_records[24] = {12368u,  1320836u, 1272824u, 1860908u, 14732u,  832220u,
                                           6044u,   568952u,  1187384u, 691772u,  619304u, 301160u,
                                           1325924u, 1287164u, 1032788u, 419516u, 262664u, 98384u,
                                           57308u,  88124u,   20672u,   30104u,   12368u,  12368u};

static WlResult small_file(const char *path, uint32_t bytes) {
    WlPlatformFile *f = NULL;
    uint8_t b[64] = {0};
    WlResult r = wl_platform_fs_open(path, WL_FILE_WRITE_NEW, &f);
    r = r == WL_OK ? wl_platform_fs_write(f, b, bytes < sizeof b ? bytes : (uint32_t)sizeof b) : r;
    if (f != NULL) {
        wl_platform_fs_close(f);
    }
    return r;
}

// gxconf_console's run (xbox/tests/gpu/gxconf_console.c run_case, append_case) on a fake card that an earlier
// tev.bin filled: each case marked pending, its record written to tev.bin.case through libfat (gxconf.c writes it
// with stdio: 1 KB calls), read back, appended to tev.bin and flushed (which trims what tev.bin grew ahead), the
// mark removed, a line of the log appended and synced; then END and the close.
static WlResult tev_run(uint8_t *mem) {
    WlPlatformFile *out = NULL, *log = NULL;
    WlResult r = wl_platform_fs_open("sd:/tev.bin", WL_FILE_WRITE_NEW, &out);
    r = r == WL_OK ? wl_platform_fs_open("sd:/log-02.log", WL_FILE_WRITE_NEW, &log) : r;
    uint64_t at = 0;
    for (uint32_t i = 0; r == WL_OK && i < 24u; i++) {
        uint32_t n = k_tev_records[i], head = i == 0u ? 32u : 0u, size = 32u + n + 8u;
        r = small_file("sd:/tev.bin.pending", 12u);
        WlPlatformFile *c = NULL;
        wl_platform_fs_grow_ahead_set(false); // (stdio's writes: libfat's own)
        r = r == WL_OK ? wl_platform_fs_open("sd:/tev.bin.case", WL_FILE_WRITE_NEW, &c) : r;
        for (uint32_t k = 0; r == WL_OK && k < size; k += 1024u) {
            for (uint32_t j = 0; j < 1024u && k + j < size; j++) {
                mem[k + j] = pat(at + (k + j < 32u ? k + j : k + j - 32u + head));
            }
            r = wl_platform_fs_write(c, mem + k, size - k < 1024u ? size - k : 1024u);
        }
        if (c != NULL) {
            wl_platform_fs_close(c);
        }
        wl_platform_fs_grow_ahead_set(true);
        r = r == WL_OK ? wl_platform_fs_open("sd:/tev.bin.case", WL_FILE_READ, &c) : r;
        if (r == WL_OK) {
            r = wl_platform_fs_read_at(c, 0, mem + 32u, size); // (malloc's buffer: not 32-byte aligned past it)
            wl_platform_fs_close(c);
        }
        if (r == WL_OK && head != 0u) {
            r = wl_platform_fs_write(out, mem + 32u, head);
        }
        r = r == WL_OK ? wl_platform_fs_write(out, mem + 64u, n) : r;
        r = r == WL_OK ? wl_platform_fs_flush(out) : r;
        at += head + n;
        (void)wl_platform_fs_remove("sd:/tev.bin.pending");
        uint8_t line[80];
        memset(line, 'x', sizeof line);
        r = r == WL_OK ? wl_platform_fs_write(log, line, sizeof line) : r;
        r = r == WL_OK ? wl_platform_fs_flush(log) : r;
    }
    (void)wl_platform_fs_remove("sd:/tev.bin.case");
    for (uint32_t j = 0; j < 8u; j++) {
        mem[j] = pat(at + j);
    }
    r = r == WL_OK ? wl_platform_fs_write(out, mem, 8u) : r;
    r = r == WL_OK ? wl_platform_fs_flush(out) : r;
    if (out != NULL) {
        wl_platform_fs_close(out);
    }
    if (log != NULL) {
        wl_platform_fs_close(log);
    }
    return r;
}

// A console run (2026-10-31): its tev.bin's bytes from 0x280000 on were not in the clusters its FAT names (they held an
// older tev.bin's). Each flush trims what the file grew ahead (FatFs frees those clusters), the case's file and
// the log take clusters, and the next record grows it again: a cluster after its end that another file took, and
// FatFs stretches it elsewhere. The Wii's map of it, made before the trim, was extended from its old last cluster
// (wl_fat_map_make keeps a map's clusters when the file is longer): its writes straight to the card went to the
// clusters the trim freed (or another file's). A map made after a trim begins at the file's first cluster.
TEST a_grown_tev_bin_lands_in_its_clusters(void) {
    mount_dir();
    ASSERT(g_dir[0] != '\0');
    uint8_t *mem = malloc((2u << 20) + 64u);
    ASSERT(mem != NULL);
    wl_fs_fake_card_size(768u); // (24 MB: the run's files wrap into the old tev.bin's clusters)
    wl_platform_fs_grow_ahead_set(false);
    ASSERT_EQ(WL_OK, write_file("tev.bin", 1u, 13335928u)); // (an earlier run's, freed by the run's open)
    wl_platform_fs_grow_ahead_set(true);
    WlPlatformFsGrows g0, g1;
    wl_platform_fs_grows(&g0);
    WlResult r = tev_run(mem);
    free(mem);
    WlFsFakeCardFaults ft;
    wl_fs_fake_card_faults(&ft);
    wl_platform_fs_grows(&g1);
    wl_fs_fake_card_reset();
    printf("the grown tev.bin: %u files grown, %u steps, %u KB trimmed; sectors misdirected %u (into files %u), "
           "past the map %u; maps failed %u, card full %u, inexact %u\n",
           g1.files - g0.files, g1.steps - g0.steps, g1.trimmed_kib - g0.trimmed_kib, ft.misdirected, ft.into_files,
           ft.past_map, ft.unmapped, ft.full, ft.inexact);
    ASSERT_EQ(WL_OK, r);
    ASSERT(file_right("tev.bin", 13335928u));
    ASSERT(g1.files - g0.files >= 20u); // (it grew ahead again after each flush)
    ASSERT_EQ(0u, ft.full);
    ASSERT_EQ(0u, ft.inexact);
    ASSERT_EQ(0u, ft.misdirected);
    ASSERT_EQ(0u, ft.past_map);
    ASSERT_EQ(0u, ft.unmapped);
    ASSERT_EQ(0u, g1.refused[WL_FS_GROW_FAILED] - g0.refused[WL_FS_GROW_FAILED]);
    PASS();
}

// A file's clusters as runs (wl_platform_fs_runs, the fake card's model): two files written a cluster at a time in
// turn take every other cluster (FatFs's create_chain: the cluster after a chain's end is the other file's), one
// written alone lies in one run; off the card, nothing.
TEST a_files_runs_on_the_card(void) {
    mount_dir();
    wl_platform_fs_grow_ahead_set(false);
    wl_fs_fake_card_reset();
    static uint8_t buf[WL_FS_FAKE_CLUSTER];
    for (uint32_t k = 0; k < sizeof buf; k++) {
        buf[k] = pat(k);
    }
    WlPlatformFile *a = NULL, *b = NULL;
    ASSERT_EQ(WL_OK, wl_platform_fs_open("sd:/runs_a.bin", WL_FILE_WRITE_NEW, &a));
    ASSERT_EQ(WL_OK, wl_platform_fs_open("sd:/runs_b.bin", WL_FILE_WRITE_NEW, &b));
    for (uint32_t i = 0; i < 6u; i++) {
        ASSERT_EQ(WL_OK, wl_platform_fs_write(a, buf, sizeof buf));
        ASSERT_EQ(WL_OK, wl_platform_fs_write(b, buf, sizeof buf));
    }
    WlPlatformFsRuns ra, rb;
    ASSERT_EQ(WL_OK, wl_platform_fs_runs(a, &ra));
    ASSERT_EQ(WL_OK, wl_platform_fs_runs(b, &rb));
    ASSERT_EQ(6u, ra.clusters);
    ASSERT_EQ(6u, ra.runs);
    ASSERT_EQ(1u, ra.longest);
    ASSERT_EQ(6u, rb.runs);
    ASSERT_EQ(WL_FS_FAKE_CLUSTER, ra.cluster_bytes);
    ASSERT(!ra.more);
    wl_platform_fs_close(a);
    wl_platform_fs_close(b);
    ASSERT_EQ(WL_OK, wl_platform_fs_open("sd:/runs_c.bin", WL_FILE_WRITE_NEW, &a));
    for (uint32_t i = 0; i < 5u; i++) {
        ASSERT_EQ(WL_OK, wl_platform_fs_write(a, buf, sizeof buf));
    }
    ASSERT_EQ(WL_OK, wl_platform_fs_runs(a, &ra));
    ASSERT_EQ(5u, ra.clusters);
    ASSERT_EQ(1u, ra.runs);
    ASSERT_EQ(5u, ra.longest);
    wl_platform_fs_close(a);
    ASSERT_EQ(WL_ERR_ARG, wl_platform_fs_runs(NULL, &ra));
    (void)wl_platform_fs_remove("sd:/runs_a.bin");
    (void)wl_platform_fs_remove("sd:/runs_b.bin");
    (void)wl_platform_fs_remove("sd:/runs_c.bin");
    wl_platform_fs_grow_ahead_set(true);
    PASS();
}

SUITE(fs_grow) {
    RUN_TEST(the_reserve_steps);
    RUN_TEST(a_grown_file_is_the_same);
    RUN_TEST(a_grown_file_takes_few_commands);
    RUN_TEST(a_failed_straight_write_falls_back);
    RUN_TEST(too_many_growing_files);
    RUN_TEST(the_grows_line_says_what_went_where);
    RUN_TEST(an_expected_file_grows_once);
    RUN_TEST(console_runs_files_by_way);
    RUN_TEST(the_buffers_had_at_the_start);
    RUN_TEST(a_grown_tev_bin_lands_in_its_clusters);
    RUN_TEST(a_files_runs_on_the_card);
    if (g_dir[0] != '\0') {
        char cmd[300];
        snprintf(cmd, sizeof cmd, "rm -rf '%s'", g_dir); // (our own mkdtemp name)
        if (system(cmd) != 0) {
            fprintf(stderr, "could not remove %s\n", g_dir);
        }
    }
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(fs_write);
    RUN_SUITE(fs_grow);
    GREATEST_MAIN_END();
}
