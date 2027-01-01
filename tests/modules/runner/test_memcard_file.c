// SPDX-License-Identifier: MIT
// wl_ps2_memcard on a synthetic card (no game data) under the host's sd:/ (a temporary directory):
// a new card reads erased, is "formatted" (a superblock and erased blocks), written across blocks
// with a cache small enough to evict, read back, closed and reopened; a short file, bad arguments.
// Runs on the host and ppc-be.
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "host/memcard_file.h"
#include "wl/platform/host/fs_host.h"
#include "wl/platform/platform.h"

static char g_dir[256];
static uint8_t g_model[WL_PS2_MEMCARD_BYTES]; // what the card must hold

static uint8_t pattern(uint32_t i, uint32_t seed) {
    return (uint8_t)(i * 31u + (i >> 9) * 7u + seed);
}

static long host_size(const char *name) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", g_dir, name);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return -1;
    }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fclose(f);
    return n;
}

static int host_matches_model(const char *name) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", g_dir, name);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }
    static uint8_t buf[WL_PS2_MEMCARD_BYTES];
    size_t got = fread(buf, 1, sizeof buf, f);
    fclose(f);
    return got == sizeof buf && memcmp(buf, g_model, sizeof buf) == 0;
}

static void model_write(WlPs2Memcard *c, uint32_t offset, const uint8_t *src, uint32_t size, WlResult *r) {
    memcpy(g_model + offset, src, size);
    *r = wl_ps2_memcard_write(c, offset, src, size);
}

static int card_matches_model(WlPs2Memcard *c) {
    static uint8_t buf[WL_PS2_MEMCARD_BLOCK * 3u];
    for (uint32_t at = 0; at < WL_PS2_MEMCARD_BYTES; at += sizeof buf) {
        uint32_t n = WL_PS2_MEMCARD_BYTES - at < sizeof buf ? WL_PS2_MEMCARD_BYTES - at : (uint32_t)sizeof buf;
        // (an odd start too: reads that cross blocks)
        uint32_t skew = at == 0 ? 0u : 100u;
        if (wl_ps2_memcard_read(c, at - skew, buf, n) != WL_OK || memcmp(buf, g_model + at - skew, n) != 0) {
            return 0;
        }
    }
    return 1;
}

TEST new_card_formats_and_reopens(void) {
    memset(g_model, 0xFF, sizeof g_model);
    WlPs2Memcard *c = NULL;
    // a cache of two blocks: every pass below evicts
    ASSERT_EQ(WL_OK, wl_ps2_memcard_open(&c, "sd:/memcard.ps2", 1u));
    uint8_t page[WL_PS2_MEMCARD_PAGE];
    ASSERT_EQ(WL_OK, wl_ps2_memcard_read(c, 5u * WL_PS2_MEMCARD_PAGE, page, sizeof page));
    for (size_t i = 0; i < sizeof page; ++i) {
        ASSERT_EQ(0xFF, page[i]);
    }
    ASSERT_EQ(-1, host_size("memcard.ps2")); // reading creates nothing
    // "format": a superblock in page 0, then a page of a directory in every 64th block
    WlResult r = WL_OK;
    static const char magic[] = "Sony PS2 Memory Card Format 1.2.0.0";
    memset(page, 0, sizeof page);
    memcpy(page, magic, sizeof magic - 1);
    model_write(c, 0, page, sizeof page, &r);
    ASSERT_EQ(WL_OK, r);
    for (uint32_t b = 1; b < WL_PS2_MEMCARD_BYTES / WL_PS2_MEMCARD_BLOCK; b += 64) {
        for (uint32_t i = 0; i < sizeof page; ++i) {
            page[i] = pattern(i, b);
        }
        model_write(c, b * WL_PS2_MEMCARD_BLOCK + 3u * WL_PS2_MEMCARD_PAGE, page, sizeof page, &r);
        ASSERT_EQ(WL_OK, r);
    }
    // a write across two blocks, unaligned
    static uint8_t span[WL_PS2_MEMCARD_BLOCK + 1000u];
    for (uint32_t i = 0; i < sizeof span; ++i) {
        span[i] = pattern(i, 99);
    }
    model_write(c, 7u * WL_PS2_MEMCARD_BLOCK - 500u, span, sizeof span, &r);
    ASSERT_EQ(WL_OK, r);
    // the file now exists at its full size (evictions wrote back)
    ASSERT_EQ((long)WL_PS2_MEMCARD_BYTES, host_size("memcard.ps2"));
    ASSERT(card_matches_model(c));
    // an erase (a block of 0xFF), then the flush
    static uint8_t erased[WL_PS2_MEMCARD_BLOCK];
    memset(erased, 0xFF, sizeof erased);
    model_write(c, 65u * WL_PS2_MEMCARD_BLOCK, erased, sizeof erased, &r);
    ASSERT_EQ(WL_OK, r);
    ASSERT_EQ(WL_OK, wl_ps2_memcard_flush(c));
    ASSERT(host_matches_model("memcard.ps2"));
    WlPs2MemcardStats st;
    wl_ps2_memcard_stats(c, &st);
    ASSERT(st.misses > 0 && st.write_backs > 0 && st.errors == 0);
    // the last write stays in the cache until the close
    page[0] ^= 0x5A;
    model_write(c, WL_PS2_MEMCARD_BYTES - sizeof page, page, sizeof page, &r);
    ASSERT_EQ(WL_OK, r);
    wl_ps2_memcard_close(c);
    ASSERT(host_matches_model("memcard.ps2"));
    // reopened with the default cache: the same card
    ASSERT_EQ(WL_OK, wl_ps2_memcard_open(&c, "sd:/memcard.ps2", 0));
    ASSERT(card_matches_model(c));
    wl_ps2_memcard_close(c);
    PASS();
}

TEST short_file_reads_erased_and_grows(void) {
    char path[512];
    snprintf(path, sizeof path, "%s/short.ps2", g_dir);
    FILE *f = fopen(path, "wb");
    ASSERT(f != NULL);
    memset(g_model, 0xFF, sizeof g_model);
    for (uint32_t i = 0; i < 3000u; ++i) {
        g_model[i] = pattern(i, 5);
    }
    ASSERT_EQ(3000u, fwrite(g_model, 1, 3000u, f));
    fclose(f);
    WlPs2Memcard *c = NULL;
    ASSERT_EQ(WL_OK, wl_ps2_memcard_open(&c, "sd:/short.ps2", 3u * WL_PS2_MEMCARD_BLOCK));
    ASSERT(card_matches_model(c));
    uint8_t b = 0x12;
    WlResult r = WL_OK;
    model_write(c, WL_PS2_MEMCARD_BLOCK * 100u, &b, 1, &r);
    ASSERT_EQ(WL_OK, r);
    ASSERT_EQ(WL_OK, wl_ps2_memcard_flush(c));
    ASSERT(host_matches_model("short.ps2"));
    wl_ps2_memcard_close(c);
    PASS();
}

TEST bad_arguments(void) {
    WlPs2Memcard *c = NULL;
    uint8_t b = 0;
    ASSERT_EQ(WL_ERR_ARG, wl_ps2_memcard_open(NULL, "sd:/x.ps2", 0));
    ASSERT_EQ(WL_ERR_ARG, wl_ps2_memcard_open(&c, "", 0));
    ASSERT_EQ(WL_OK, wl_ps2_memcard_open(&c, "sd:/x.ps2", 0));
    ASSERT_EQ(WL_ERR_RANGE, wl_ps2_memcard_read(c, WL_PS2_MEMCARD_BYTES, &b, 1));
    ASSERT_EQ(WL_ERR_RANGE, wl_ps2_memcard_write(c, WL_PS2_MEMCARD_BYTES - 1u, "ab", 2));
    ASSERT_EQ(WL_ERR_RANGE, wl_ps2_memcard_read(c, 0xFFFFFFFFu, &b, 2));
    ASSERT_EQ(WL_OK, wl_ps2_memcard_read(c, WL_PS2_MEMCARD_BYTES, &b, 0));
    ASSERT_EQ(WL_OK, wl_ps2_memcard_flush(c)); // nothing dirty: nothing written
    wl_ps2_memcard_close(c);
    ASSERT_EQ(-1, host_size("x.ps2"));
    wl_ps2_memcard_close(NULL);
    PASS();
}

SUITE(ps2_memcard) {
    RUN_TEST(new_card_formats_and_reopens);
    RUN_TEST(short_file_reads_erased_and_grows);
    RUN_TEST(bad_arguments);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    const char *base = getenv("TMPDIR");
    snprintf(g_dir, sizeof g_dir, "%s/wl_ps2_memcard_XXXXXX", base != NULL ? base : "/tmp");
    if (mkdtemp(g_dir) == NULL) {
        perror("mkdtemp");
        return 2;
    }
    wl_host_fs_set_root(WL_DEVICE_SD, g_dir);
    if (wl_platform_fs_mount(WL_DEVICE_SD) != WL_OK) {
        printf("cannot mount %s\n", g_dir);
        return 2;
    }
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(ps2_memcard);
    wl_platform_fs_unmount(WL_DEVICE_SD);
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", g_dir); // our own mkdtemp name
    int rc = system(cmd);
    (void)rc;
    GREATEST_MAIN_END();
}
