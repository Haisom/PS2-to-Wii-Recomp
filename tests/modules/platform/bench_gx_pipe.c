// SPDX-License-Identifier: MIT
// The instructions a vertex's words cost on their way into the write-gather pipe: the plain loops
// wii/gx_direct_wii.c had ("old") and the ones it has (gx_pipe_words.h, "new"), over a pipe that is
// one word of memory. tools/qemu_icount.py counts them on ppc-be, a cost per vertex by the
// difference of two sizes:
//   qemu_icount.py --per 4096 --base "./bench_gx_pipe new_words 6 4096" ./bench_gx_pipe new_words 6 8192
// usage: bench_gx_pipe <old_words|new_words|old_index|new_index|old_index_all|new_index_all|wide_words|wide_index|
//                      wide_index_all|refs_old|refs|refs_old_matrix|refs_matrix|refs3|refs3_matrix|list_bytes|list_words>
//                      <words> <vertices>
// (refs: wii/gx_direct_wii.c's wl_gx_direct_vertices_refs, its words by reference, wide: refs_old the loops of
// wl_gx_pipe_refs64, refs those of wl_gx_pipe_refs2_64, two vertices an iteration with the pipe made in the loop,
// the Wii's lis counted as one instruction here; _matrix: a matrix palette's index byte first; refs3: gxmat's
// wl_gx_pipe_refs3_64, vertices of 17 to 24 words by loops of their size too; list_bytes, list_words: a display list's
// indices recorded a byte at a time or a store a store, gx_direct_list*.c)
// ("wide": the 64 forms, two words a move; the index_all modes take `words` as the indices a vertex, 1 to 12, else 3)
// (`words` is a vertex's words, or the colour words of an indexed vertex: order 0, words, 0)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench_gx_pipe.h"

#define BATCH 64u
#define WORDS 24u

#define WL_PIPE_T BenchPipe *
#define WL_PIPE_W32(pipe, v) ((pipe)->U32 = (v))
#define WL_PIPE_W16(pipe, v) ((pipe)->U16 = (v))
#define WL_PIPE_W8(pipe, v) ((pipe)->U8 = (v))
#if defined(__powerpc__) && !defined(__powerpc64__)
#define WL_PIPE_PPC_FP64 // (lfd and stfd, as the Wii)
// (the Wii's lis in the refs loops' body: one instruction, gx_direct_host.c's count-only pipe alike)
static inline __attribute__((always_inline)) BenchPipe *bench_pipe_local(BenchPipe *pipe) {
    BenchPipe *made;

    __asm__ volatile("mr %0,%1" : "=b"(made) : "r"(pipe));
    return made;
}
#define WL_PIPE_LOCAL(pipe) bench_pipe_local(pipe)
#endif
#include "wl/platform/gx_pipe_words.h"
#include "wl/platform/gx_direct_list.h"
#include "wl/platform/gx_shadow.h"

static uint32_t storage[BATCH][WORDS];
// the refs modes' references: every vertex of storage once, in a shuffled order (the vertices of a strip's
// reuse), relative to a base
static uint32_t refs[BATCH];
#define REFS_BASE 7u
static const uint32_t *batch[BATCH];
static uint32_t indices[BATCH];

static void old_words(const uint32_t *const *vertices, uint32_t n, uint32_t count) {
    uint32_t v, i;

    for (v = 0; v < n; v++) {
        const uint32_t *words = vertices[v];

        for (i = 0; i < count; i++) {
            bench_pipe->U32 = words[i];
        }
    }
}

static void old_vertex_index(uint16_t index, const uint8_t *order, unsigned order_count, const uint32_t *words,
                             uint32_t count) {
    unsigned i, n;

    for (i = 0; i < order_count; i++) {
        if (order[i] == 0) {
            bench_pipe->U16 = index;
            continue;
        }
        for (n = 0; n < order[i] && count != 0; n++, count--) {
            bench_pipe->U32 = *words++;
        }
    }
}

static void old_index(const uint8_t *order, unsigned order_count, const uint32_t *ix, uint32_t base, uint32_t n,
                      const uint32_t *words, uint32_t count) {
    uint32_t v;
    unsigned k, words_sent = 0;

    for (k = 0; k < order_count; k++) {
        words_sent += order[k];
    }
    if (count == 0 && words_sent == 0) {
        for (v = 0; v < n; v++) {
            uint16_t index = (uint16_t)(ix != NULL ? ix[v] - base : v);
            unsigned i;

            for (i = 0; i < order_count; i++) {
                bench_pipe->U16 = index;
            }
        }
        return;
    }
    for (v = 0; v < n; v++) {
        old_vertex_index((uint16_t)(ix != NULL ? ix[v] - base : v), order, order_count, words, count);
    }
}

// the refs modes, each a function of its own as wii/gx_direct_wii.c's wl_gx_direct_vertices_refs (not inlined into
// main's loop, where the compiler shapes the loops otherwise)
#define REFS_MODE(name, loops)                                                                                       \
    static __attribute__((noinline)) void name(BenchPipe *pipe, const uint32_t *words, const uint32_t *r,            \
                                               uint32_t base, uint32_t n, uint32_t count) {                         \
        loops(pipe, words, r, base, n, count);                                                                       \
    }
REFS_MODE(refs_old_mode, wl_gx_pipe_refs64)
REFS_MODE(refs_mode, wl_gx_pipe_refs2_64)
REFS_MODE(refs_old_matrix_mode, wl_gx_pipe_refs_matrix64)
REFS_MODE(refs_matrix_mode, wl_gx_pipe_refs2_matrix64)
REFS_MODE(refs3_mode, wl_gx_pipe_refs3_64)
REFS_MODE(refs3_matrix_mode, wl_gx_pipe_refs3_matrix64)
#undef REFS_MODE

// gxmat: the display lists' recorders (gx_direct_list.c a byte a store, the switch d3d8gxmatold; gx_direct_list_words.c
// a store a store): a primitive of n vertices recorded into a list
static __attribute__((noinline)) void list_mode(bool bytes, const uint8_t *order, unsigned order_count, uint32_t n) {
    static uint8_t mem[BATCH * 12u * 2u + 64u] __attribute__((aligned(32)));
    WlGxListRec r;

    wl_gx_shadow_set_gxmat_old(bytes);
    if (wl_gx_list_rec_begin(&r, mem, sizeof mem)) {
        wl_gx_list_rec_primitive(&r, WL_GX_DIRECT_TRIANGLES, n);
        wl_gx_list_rec_index(&r, order, order_count, indices, 4000, n, storage[0], 0);
    }
}

int main(int argc, char **argv) {
    static const uint8_t mixed[3] = {0, 8, 0}, all[12] = {0};
    static const char *const modes[] = {"old_words", "new_words", "old_index", "new_index", "old_index_all", "new_index_all",
                                        "wide_words", "wide_index", "wide_index_all", "refs_old", "refs",
                                        "refs_old_matrix", "refs_matrix", "refs3", "refs3_matrix", "list_bytes",
                                        "list_words"};
    unsigned words, vertices, v, i, done, mode;

    if (argc != 4) {
        fprintf(stderr, "usage: bench_gx_pipe mode words vertices\n");
        return 2;
    }
    words = (unsigned)atoi(argv[2]);
    vertices = (unsigned)atoi(argv[3]);
    if (words > WORDS) {
        return 2;
    }
    for (v = 0; v < BATCH; v++) {
        refs[v] = REFS_BASE + (v * 37u) % BATCH; // (vertex k at storage[0] + k words words: inside, words <= WORDS)
        batch[v] = storage[v];
        indices[v] = 4000u + v * 3u;
        for (i = 0; i < WORDS; i++) {
            storage[v][i] = v * 0x01000193u + i;
        }
    }
    for (mode = 0; mode < sizeof modes / sizeof modes[0] && strcmp(argv[1], modes[mode]) != 0; mode++) {
    }
    if (mode == sizeof modes / sizeof modes[0]) {
        return 2;
    }
    for (done = 0; done < vertices; done += BATCH) {
        uint32_t n = vertices - done < BATCH ? vertices - done : BATCH;

        switch (mode) {
        case 0:
            old_words(batch, n, words);
            break;
        case 1:
            wl_gx_pipe_vertices(bench_pipe, batch, n, words);
            break;
        case 2:
            old_index(mixed, 3, indices, 4000, n, storage[0], words);
            break;
        case 3:
            wl_gx_pipe_vertices_index(bench_pipe, mixed, 3, indices, 4000, n, storage[0], words);
            break;
        case 4:
            old_index(all, words - 1u < 12u ? words : 3u, indices, 4000, n, storage[0], 0);
            break;
        case 5:
            wl_gx_pipe_vertices_index(bench_pipe, all, words - 1u < 12u ? words : 3u, indices, 4000, n, storage[0], 0);
            break;
        case 6:
            wl_gx_pipe_vertices64(bench_pipe, batch, n, words);
            break;
        case 7:
            wl_gx_pipe_vertices_index64(bench_pipe, mixed, 3, indices, 4000, n, storage[0], words);
            break;
        case 8:
            // (`words` here: the indices a vertex, all of it indexed)
            wl_gx_pipe_vertices_index64(bench_pipe, all, words - 1u < 12u ? words : 3u, indices, 4000, n, storage[0], 0);
            break;
        case 9:
            refs_old_mode(bench_pipe, storage[0], refs, REFS_BASE, n, words);
            break;
        case 10:
            refs_mode(bench_pipe, storage[0], refs, REFS_BASE, n, words);
            break;
        case 11:
            refs_old_matrix_mode(bench_pipe, storage[0], refs, REFS_BASE, n, words);
            break;
        case 12:
            refs_matrix_mode(bench_pipe, storage[0], refs, REFS_BASE, n, words);
            break;
        case 13:
            refs3_mode(bench_pipe, storage[0], refs, REFS_BASE, n, words);
            break;
        case 14:
            refs3_matrix_mode(bench_pipe, storage[0], refs, REFS_BASE, n, words);
            break;
        default:
            // (a display list's recording of the vertices' indices alone, `words` of them a vertex, 1 to 12, else 3)
            list_mode(mode == 15, all, words - 1u < 12u ? words : 3u, n);
            break;
        }
    }
    return 0;
}
