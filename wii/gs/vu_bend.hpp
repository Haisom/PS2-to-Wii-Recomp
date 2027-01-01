// SPDX-License-Identifier: MIT
#pragma once
#include "gs/vu_strips.hpp"

// A vector program that bends a model's vertices in place, each by the matrices of up to four joints and their weights. GX can
// give a vertex a matrix of its own but not the sum of several, so this stays the processor's work; the program is made for a
// unit that does four sums at once, though, and translated sum by sum it costs the Wii about ten times what its own paired
// singles do. wii/tools/vu_strips.py finds such programs and writes what differs between them as a Bend.
namespace ps2wii::strips {

struct Bend {
    Word stride, pace;    // quadwords from a vertex to the next, and from its weights to the next one's
    Word place, normal;   // the quadword of each in a vertex (normal: kBack, there is none)
    Word to, normal_to;   // where the bent ones go
    Word weights;         // from the header to the first vertex's weights
    Word joints;          // the most a vertex has: one is left out, and those behind it, when its weight is 0
    Word weight[4], index[4];  // words of a vertex's weights: how much, and the joint's first quadword less `base`
    Word base;
};

// One vertex in the order of sums the program has.
template <Bend B>
inline void bend_one(std::uint8_t *mem, std::uint8_t *v, const std::uint8_t *w) {
    const auto read = [&](const std::uint8_t *at, float(&to)[3]) {
        for (Word k = 0; k < 3; ++k) to[k] = vf(at, k);
    };
    float place[3], normal[3]{}, p[3]{}, n[3]{};
    read(v + B.place * 16u, place);
    if constexpr (B.normal != kBack) read(v + B.normal * 16u, normal);
    for (Word j = 0; j < B.joints; ++j) {
        const float much = vf(w, B.weight[j]);
        if (j && much == 0.0f) break;
        const Word q = vw(w, B.index[j]) + B.base;
        float m[4][3];
        for (Word r = 0; r < 4; ++r) read(at(mem, q + r, 0), m[r]);
        for (Word k = 0; k < 3; ++k) {
            const float first = m[0][k] * (place[0] * much), first_n = m[0][k] * (normal[0] * much);
            p[k] = j ? p[k] + first : first;
            p[k] += m[1][k] * (place[1] * much);
            p[k] += m[2][k] * (place[2] * much);
            p[k] += m[3][k] * much;
            n[k] = j ? n[k] + first_n : first_n;
            n[k] += m[1][k] * (normal[1] * much);
            n[k] += m[2][k] * (normal[2] * much);
        }
    }
    for (Word k = 0; k < 3; ++k) ps2::vu_st32(v + B.to * 16u + k * 4u, bits(p[k]));
    if constexpr (B.normal != kBack)
        for (Word k = 0; k < 3; ++k) ps2::vu_st32(v + B.normal_to * 16u + k * 4u, bits(n[k]));
}

#if defined(GEKKO) && defined(PS2_VU_MEM_NATIVE)
// The joints' matrices are summed by weight (f0-f7: each column's X and Y, and its Z), then the place and the normal go through
// the sum once. One asm statement: a compiler that spills a register keeps only the first half of a pair. It ends early, with
// `n` left, before a vertex one of whose matrices does not lie between the vertices' end and the memory's.
// %[w]: weights, %[t] and %[u]: scratch.
#define PS2WII_JOINT(j)                                                                                                       \
    "lwz %[t],%c[i" #j "](%[w])\n\tlfs 8,%c[w" #j "](%[w])\n\taddi %[t],%[t],%c[base]\n\trlwinm %[t],%[t],4,18,27\n\t"           \
    "subf %[u],%[low],%[t]\n\tcmplw %[u],%[room]\n\tbgt 9f\n\tadd %[t],%[t],%[mem]\n\t"
#define PS2WII_JOINT_MORE(j)                                                                                                  \
    ".if %c[joints] > " #j "\n\tlwz %[t],%c[w" #j "](%[w])\n\tslwi. %[t],%[t],1\n\tbeq 2f\n\t" PS2WII_JOINT(j)                  \
    "psq_l 9,0(%[t]),0,0\n\tpsq_l 10,8(%[t]),1,0\n\tpsq_l 11,16(%[t]),0,0\n\tpsq_l 12,24(%[t]),1,0\n\t"                       \
    "ps_madds0 0,9,8,0\n\tps_madds0 1,10,8,1\n\tps_madds0 2,11,8,2\n\tps_madds0 3,12,8,3\n\t"                                 \
    "psq_l 9,32(%[t]),0,0\n\tpsq_l 10,40(%[t]),1,0\n\tpsq_l 11,48(%[t]),0,0\n\tpsq_l 12,56(%[t]),1,0\n\t"                     \
    "ps_madds0 4,9,8,4\n\tps_madds0 5,10,8,5\n\tps_madds0 6,11,8,6\n\tps_madds0 7,12,8,7\n\t.endif\n\t"
template <Bend B>
inline void bend_pairs(std::uint8_t *mem, std::uint8_t *&v, const std::uint8_t *&w, Word &n, Word low) {
    constexpr bool kNormal = B.normal != kBack;
    static_assert((B.stride + B.pace) * 16u < 2048u);
    Word t, u;
    __asm__ volatile(
        "1:\n\t" PS2WII_JOINT(0)
        "psq_l 0,0(%[t]),0,0\n\tpsq_l 1,8(%[t]),1,0\n\tpsq_l 2,16(%[t]),0,0\n\tpsq_l 3,24(%[t]),1,0\n\t"
        "ps_muls0 0,0,8\n\tpsq_l 4,32(%[t]),0,0\n\tps_muls0 1,1,8\n\tpsq_l 5,40(%[t]),1,0\n\t"
        "ps_muls0 2,2,8\n\tpsq_l 6,48(%[t]),0,0\n\tps_muls0 3,3,8\n\tpsq_l 7,56(%[t]),1,0\n\t"
        "ps_muls0 4,4,8\n\tps_muls0 5,5,8\n\tps_muls0 6,6,8\n\tps_muls0 7,7,8\n\t"
        PS2WII_JOINT_MORE(1) PS2WII_JOINT_MORE(2) PS2WII_JOINT_MORE(3)
        "2:\n\tpsq_l 9,%c[p](%[v]),0,0\n\tlfs 10,%c[p]+8(%[v])\n\t"
        ".if %c[lit]\n\tpsq_l 8,%c[n_](%[v]),0,0\n\tlfs 13,%c[n_]+8(%[v])\n\t.endif\n\t"
        "ps_madds0 11,0,9,6\n\tps_madds0 12,1,9,7\n\t"
        ".if %c[lit]\n\tps_muls0 6,0,8\n\tps_muls0 7,1,8\n\t.endif\n\t"
        "ps_madds1 11,2,9,11\n\tps_madds1 12,3,9,12\n\t"
        ".if %c[lit]\n\tps_madds1 6,2,8,6\n\tps_madds1 7,3,8,7\n\t.endif\n\t"
        "ps_madds0 11,4,10,11\n\tps_madds0 12,5,10,12\n\t"
        ".if %c[lit]\n\tps_madds0 6,4,13,6\n\tps_madds0 7,5,13,7\n\t.endif\n\t"
        "addic. %[n],%[n],-1\n\tpsq_st 11,%c[to](%[v]),0,0\n\tstfs 12,%c[to]+8(%[v])\n\t"
        ".if %c[lit]\n\tpsq_st 6,%c[nto](%[v]),0,0\n\tstfs 7,%c[nto]+8(%[v])\n\t.endif\n\t"
        "addi %[v],%[v],%c[stride]\n\taddi %[w],%[w],%c[pace]\n\tbne 1b\n9:"
        : [v] "+b"(v), [w] "+b"(w), [n] "+r"(n), [t] "=&b"(t), [u] "=&r"(u)
        : [mem] "r"(mem), [low] "r"(low * 16u), [room] "r"((1020u - low) * 16u), [joints] "i"(B.joints), [lit] "i"(kNormal ? 1 : 0),
          [base] "i"(static_cast<std::int16_t>(B.base & 1023u)), [p] "i"(B.place * 16u), [n_] "i"(kNormal ? B.normal * 16u : 0u), [to] "i"(B.to * 16u),
          [nto] "i"(kNormal ? B.normal_to * 16u : 0u), [stride] "i"(B.stride * 16u), [pace] "i"(B.pace * 16u),
          [w0] "i"(B.weight[0] * 4u), [w1] "i"(B.weight[1] * 4u), [w2] "i"(B.weight[2] * 4u), [w3] "i"(B.weight[3] * 4u),
          [i0] "i"(B.index[0] * 4u), [i1] "i"(B.index[1] * 4u), [i2] "i"(B.index[2] * 4u), [i3] "i"(B.index[3] * 4u)
        : "fr0", "fr1", "fr2", "fr3", "fr4", "fr5", "fr6", "fr7", "fr8", "fr9", "fr10", "fr11", "fr12", "fr13", "cr0", "xer", "memory");
}
#undef PS2WII_JOINT
#undef PS2WII_JOINT_MORE
#endif

template <Bend B>
inline void bend_all(std::uint8_t *mem, Word top, Word n) {
    std::uint8_t *v = at(mem, top + 1, 0);
    const std::uint8_t *w = at(mem, top + B.weights, 0);
#if defined(GEKKO) && defined(PS2_VU_MEM_NATIVE)
    const Word low = top + 1 + n * B.stride;
    while (low <= 1020u) {
        bend_pairs<B>(mem, v, w, n, low);
        if (!n) return;
        bend_one<B>(mem, v, w);
        v += B.stride * 16u, w += B.pace * 16u;
        if (!--n) return;
    }
#endif
    for (; n; --n, v += B.stride * 16u, w += B.pace * 16u) bend_one<B>(mem, v, w);
}

// (PS2_VU_STRIP_CHECK: how far the bent vertices of `mine` are from the program's in `mem`)
void bend_check(const Place &place, const Bend &b, const std::uint8_t *mem, const std::uint8_t *mine, Word top, Word n);

template <Bend B, class After, class Junk>
inline bool bend(ps2::Vu0Regs &r, std::uint8_t *mem, Word top, Word n, const Place &place, const After &after, const Junk &junk) {
    if (!start()) return false;
    // (what is written lies apart from the weights, or a vertex lies with its own)
    const Word end = top + 1 + n * B.stride, first = top + B.weights, last = first + n * B.pace;
    if (!n || end > 1024u || last > 1024u || (B.weights >= 1u + B.stride && first < end)) return false;
    if (g_way == Way::check) [[unlikely]] {
        if (!asked(place)) return false;
        static std::uint8_t mine[16384];
        std::memcpy(mine, mem, sizeof mine);
        bend_all<B>(mine, top, n);
        ps2::vu::native_fallback()(r, mem);
        bend_check(place, B, mem, mine, top, n);
        junk();
        after();
        return true;
    }
    bend_all<B>(mem, top, n);
    after();
    ps2::vu::interpret(1, static_cast<Word>(r.vi[15]) * 8u);
    return true;
}
}
