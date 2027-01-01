// SPDX-License-Identifier: MIT
#pragma once
#include "gs/gs.hpp"
#include "ps2/cpu.hpp"
#include "ps2/vu_fast.hpp"
#include "ps2/vu_ops.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>

// What the code wii/tools/vu_strips.py writes calls: a vector program that only moves and lights a strip's vertices, drawn
// by GX's own transform unit and lights (gs.hpp, StripTransform) from the vertices as the game stores them.
//
// On the Wii, and with PS2_GS=gpu, draw() sends the packet's registers and then the strip, and leaves the registers the
// program would have left where they do not depend on the vertices. Of the packet's vertices it writes the no-draw bits, as
// the vertices themselves have them: GX clips, and a game's own clipper, which looks for the triangles its program had to
// leave out, finds none. With PS2_VU_STRIP_CHECK=<file> and the software GS the
// translated program draws; draw() compares its packet with what GX would make of the same vertices, puts junk into the
// registers GX's way does not set, and writes what it found to <file> when the run ends, a line for each way:
//   key way strips vertices wrong: place depth colour texture left-out; refused; the widest place and depth
// PS2_VU_STRIP_ONLY=<key>[,<key> ...] checks those programs alone, to find which one changes a run.
namespace ps2wii::strips {
namespace gs = ps2::gs;
namespace vf1 = ps2::vufast;
using Word = std::uint32_t;

constexpr Word kBack = ~0u;
struct Place {
    const char *key, *way;
    Word word[3];  // where a vertex's x, y and z lie in it
};
struct Strip {
    gs::StripTransform t{};
    float env[2][4]{};
    float held = 255.0f;  // what the lit colour is held to
    Word top = 0, out = 0, count = 0, stride = 0;
    Word tag = 0;         // the strip's GIF tag in the packet
    Word each = 0;        // a vertex's words without its texture's
    bool checks_top = false;
    Word ends_at = kBack;  // where the program ends (the VU's TPC then), or kBack: it jumps back to VI15
};

PS2_VUF void enter(ps2::Vu0Regs &r) { vf1::enter1(r); }
PS2_VUF float reg(const ps2::Vu0Regs &r, unsigned n, unsigned lane) { return static_cast<float>(vf1::in1(r, n, lane)); }
PS2_VUF Word reg_word(const ps2::Vu0Regs &r, unsigned n, unsigned lane) { return vf1::to_bits(vf1::in1(r, n, lane)); }
PS2_VUF void reg_put(ps2::Vu0Regs &r, unsigned n, unsigned lane, float v) { vf1::out1(r, n, lane, v); }
PS2_VUF std::uint8_t *at(std::uint8_t *mem, Word q, Word lane) { return mem + (q & 1023u) * 16u + lane * 4u; }
PS2_VUF float mem_f(std::uint8_t *mem, Word q, Word lane) { return ps2::vu_ldf(at(mem, q, lane)); }
PS2_VUF Word mem_w(std::uint8_t *mem, Word q, Word lane) { return ps2::vu_ld32(at(mem, q, lane)); }
PS2_VUF void mem_put(std::uint8_t *mem, Word q, Word lane, Word v) { ps2::vu_st32(at(mem, q, lane), v); }
PS2_VUF float vf(const std::uint8_t *v, Word i) { return ps2::vu_ldf(v + i * 4u); }
PS2_VUF Word vw(const std::uint8_t *v, Word i) { return ps2::vu_ld32(v + i * 4u); }
PS2_VUF float number(Word v) { return vf1::from_bits(v); }
PS2_VUF void put(Word *w, float v) { std::memcpy(w, &v, 4); }
PS2_VUF Word bits(float v) { return vf1::to_bits(v); }
PS2_VUF float most(float a, float b) { return vf1::vmax<float>(a, b); }
PS2_VUF float least(float a, float b) { return vf1::vmin<float>(a, b); }
PS2_VUF Word whole(float v) { return vf1::to_bits(vf1::ftoi<float>(v, 1.0f)); }

void add(const ps2::vu::NativeBody *strips, Word count);
enum class Way { off, gpu, check };
extern Way g_way;  // set by the first strip
bool start();      // whether strips can go this way at all now
// The strip's tag is one GX's way draws (`prim`: what it sets), and GX's lights can hold the strip's.
bool fits(const Strip &d, std::uint8_t *mem, Word &prim);
// The packet before the strip's tag, and PRIM; then the strip opened. False: not this way. `draw`: there is something to draw.
bool open(Strip &d, std::uint8_t *mem, Word prim, gs::StripSpace &space);
// A strip there was no list for.
Word *spare();
void send_spare(const Strip &d, const std::uint8_t *cut, Word each);
struct Check;
Check *check_begin(const Strip &d, const ps2::Vu0Regs &r, const std::uint8_t *mem);
void check_end(Check *c, const Strip &d, const Place &place, ps2::Vu0Regs &r, std::uint8_t *mem, const Word *words, const std::uint8_t *cut, Word each, bool textured);
void refused(const Place &place);
bool asked(const Place &place);  // (PS2_VU_STRIP_ONLY)
constexpr Word kMost = 256;  // vertices

template <class Vertex, class LeftOut, class Head, class After, class Junk>
[[gnu::always_inline]] inline bool draw(ps2::Vu0Regs &r, std::uint8_t *mem, Strip &d, const Place &place, const Vertex &vertex, const LeftOut &left_out,
                                        const Head &head, const After &after, const Junk &junk) {
    if (!start()) return false;
    if (d.count < 3 || d.count > kMost || d.top + 1 + d.count * d.stride > 1024 || d.out + d.tag + 1 + d.count * 3 > 1024 ||
        (d.checks_top && ps2::vu::top() != d.top))
        return false;
    if (g_way == Way::check && !asked(place)) return false;
    head();
    Word prim = 0;
    if (!fits(d, mem, prim)) {
        if (g_way == Way::check) refused(place);
        return false;
    }
    const bool textured = prim & 0x10u;
    const std::uint8_t *v = at(mem, d.top + 1, 0);
    const Word step = d.stride * 16u, n = d.count;
    if (g_way == Way::check) [[unlikely]] {
        Check *const c = check_begin(d, r, mem);
        static std::uint8_t cut[kMost];
        Word *w = spare();
        const Word each = d.each + (d.t.env ? 0u : 2u);
        for (Word i = 0; i < n; ++i, v += step, w += each) {
            cut[i] = left_out(v) != 0;
            vertex.template operator()<true>(v, w, 1.0f, 1.0f);
        }
        ps2::vu::native_fallback()(r, mem);
        check_end(c, d, place, r, mem, spare(), cut, each, textured);
        junk();
        after();
        if (d.ends_at != kBack) r.tpc = d.ends_at;
        return true;
    }
    // (the packet's no-draw bits: a vertex's last word)
    std::uint8_t *flags = at(mem, d.out + d.tag + 3, 3);
    const auto leave = [&](Word bit) __attribute__((always_inline)) {
        ps2::vu_st32(flags, bit);
        flags += 48;
        return bit != 0;
    };
    gs::StripSpace space;
    if (!open(d, mem, prim, space)) return false;
    if (space.draw) {
        const bool st = space.textured && !d.t.env;
        // (room for the runs' words, a run being three vertices or more: an eighth is more than they take)
        gs::StripWriter *const to = gs::strip_begin(n + n / 8u + 1u);
        if (to) [[likely]] {
            // where the drawn triangles begin and end: each run becomes a strip of its own
            static std::uint16_t run[kMost + 2];
            Word runs = 0, k = 0;
            bool drawn = false;
            for (Word i = 0; i < n; ++i, v += step)
                if (const bool now = !leave(left_out(v)) && i >= 2u; now != drawn) {
                    run[k++] = static_cast<std::uint16_t>(i);
                    drawn = now;
                }
            if (drawn) run[k++] = static_cast<std::uint16_t>(n);
            const Word turns = d.t.cull, lead = to->lead;
            Word *out = to->out - 1, vertices = 0;
            const auto send = [&]<bool kTextured>(float su, float sv) __attribute__((always_inline)) {
                const Word each = d.each + (kTextured ? 2u : 0u);
                for (; runs * 2u < k; ++runs) {
                    // (from an odd vertex on, that one twice: the triangles then turn as they do in the whole strip)
                    const Word from = run[runs * 2u] - 2u, twice = turns & from & 1u, count = run[runs * 2u + 1u] - from;
                    const std::uint8_t *p = at(mem, d.top + 1, 0) + from * step;
                    *out++ = lead + count + twice;
                    vertices += count + twice;
                    if (twice) {
                        vertex.template operator()<kTextured>(p, out, su, sv);
                        out += each;
                    }
                    for (Word i = 0; i < count; ++i, p += step, out += each) vertex.template operator()<kTextured>(p, out, su, sv);
                }
            };
            if (st) send.template operator()<true>(space.su, space.sv);
            else send.template operator()<false>(1.0f, 1.0f);
            gs::strip_end_runs(out, runs, vertices, n);
        } else {
            static std::uint8_t cut[kMost];
            Word *w = spare();
            const Word each = d.each + (st ? 2u : 0u);
            for (Word i = 0; i < n; ++i, v += step, w += each) {
                cut[i] = leave(left_out(v));
                if (st) vertex.template operator()<true>(v, w, space.su, space.sv);
                else vertex.template operator()<false>(v, w, 1.0f, 1.0f);
            }
            send_spare(d, cut, each);
        }
    } else {
        for (Word i = 0; i < n; ++i, v += step) leave(left_out(v));
    }
    after();
    if (d.ends_at != kBack) r.tpc = d.ends_at;
    else ps2::vu::interpret(1, static_cast<Word>(r.vi[15]) * 8u);
    return true;
}
}
