// SPDX-License-Identifier: MIT
// A Wii program that holds the paired-single form of a vector program that bends vertices (wii/gs/vu_bend.hpp) against the plain
// one, on random vertices, and times both. tests/check_wii_port.sh builds it. To run it:
//   KEEP_BEND=bend.dol bash tests/check_wii_port.sh && python3 wii/tools/dolphin_run.py bend.dol --until "BEND done" --fail "BEND wrong"
#include "gs/vu_bend.hpp"

#include <gccore.h>
#include <ogc/lwp_watchdog.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace ps2wii::strips;

namespace {
// with normals and four joints, as a game has it; weights inside the vertices and no normals; one joint
constexpr Bend kFull = {.stride = 5, .pace = 2, .place = 0, .normal = 1, .to = 0, .normal_to = 1, .weights = 204, .joints = 4,
                        .weight = {0, 1, 2, 3}, .index = {4, 5, 6, 7}, .base = 936};
constexpr Bend kWithin = {.stride = 4, .pace = 4, .place = 2, .normal = kBack, .to = 1, .normal_to = kBack, .weights = 1, .joints = 2,
                          .weight = {0, 13, 0, 0}, .index = {3, 15, 0, 0}, .base = 600};
constexpr Bend kOne = {.stride = 3, .pace = 1, .place = 1, .normal = 0, .to = 1, .normal_to = 0, .weights = 150, .joints = 1,
                       .weight = {2, 0, 0, 0}, .index = {0, 0, 0, 0}, .base = 1000};
alignas(32) std::uint8_t g_start[16384], g_pairs[16384], g_plain[16384];

float some() { return static_cast<float>(std::rand() % 20001 - 10000) / 5000.0f; }

// `joints`: how many quadwords behind the base a matrix may start. Beyond the memory's end it goes on at 0.
template <Bend B>
bool hold(const char *name, int joints) {
    unsigned wrong = 0, vertices = 0;
    u64 pairs = 0, plain = 0;
    for (Word turn = 0; turn < 400; ++turn) {
        for (Word q = 0; q < 1024; ++q)
            for (Word l = 0; l < 4; ++l) mem_put(g_start, q, l, bits(some()));
        const Word top = turn % 3 * 100, n = 1 + static_cast<Word>(std::rand()) % 24;
        for (Word i = 0; i < n; ++i)
            for (Word j = 0; j < B.joints; ++j) {
                const Word at_ = top + B.weights + i * B.pace;
                const float much = std::rand() % 3 ? std::fabs(some()) : std::rand() % 2 ? 0.0f : -0.0f;
                mem_put(g_start, at_ + B.weight[j] / 4, B.weight[j] % 4, bits(much));
                mem_put(g_start, at_ + B.index[j] / 4, B.index[j] % 4, static_cast<Word>(std::rand() % joints) | (std::rand() % 2 ? 0xABC00000u : 0u));
            }
        std::memcpy(g_pairs, g_start, sizeof g_start);
        std::memcpy(g_plain, g_start, sizeof g_start);
        const u64 a = gettime();
        bend_all<B>(g_pairs, top, n);
        const u64 b = gettime();
        for (Word i = 0; i < n; ++i) bend_one<B>(g_plain, at(g_plain, top + 1 + i * B.stride, 0), at(g_plain, top + B.weights + i * B.pace, 0));
        const u64 c = gettime();
        pairs += b - a, plain += c - b, vertices += n;
        for (Word q = 0; q < 1024; ++q)
            for (Word l = 0; l < 4; ++l) {
                const Word x = mem_w(g_pairs, q, l), y = mem_w(g_plain, q, l), in = (q - top - 1) % B.stride;
                const bool bent = q > top && q <= top + n * B.stride && l < 3 && (in == B.to || in == B.normal_to);
                if (x != y && !(bent && std::fabs(number(x) - number(y)) < 1e-4f)) ++wrong;
            }
    }
    std::printf("BEND %s %s: %u words; cycles a vertex: %u, plain %u\n", wrong ? "wrong" : "right", name, wrong,
                static_cast<unsigned>(pairs * 12 / vertices), static_cast<unsigned>(plain * 12 / vertices));
    return !wrong;
}
}

int main() {
    VIDEO_Init();
    SYS_STDIO_Report(true);
    const bool right = hold<kFull>("four joints and a normal", 80) & hold<kFull>("matrices over the memory's end", 100) & hold<kWithin>("weights in the vertices", 400) &
                       hold<kOne>("one joint", 22);
    std::printf("BEND done%s\n", right ? "" : ", not right");
    for (;;) VIDEO_WaitVSync();
}
