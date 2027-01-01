// SPDX-License-Identifier: MIT
#include "gs/vu_strips.hpp"
#include "gs/vu_bend.hpp"
#include "gs/strip_lights.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>

__attribute__((weak)) void register_generated_strips() {}

namespace ps2wii::strips {

Way g_way = Way::off;

namespace {
Word g_spare[kMost * 10];

const char *check_file() {
    static const char *const file = std::getenv("PS2_VU_STRIP_CHECK");
    return file;
}

// GX's depth is a number over W and a constant (gx_gpu.cpp, strip_transform), which a perspective matrix's is, or the
// matrix's own row where W is the same for every vertex.
bool depth_fits(const gs::StripTransform &t) {
    const float ww = t.w[0] * t.w[0] + t.w[1] * t.w[1] + t.w[2] * t.w[2];
    if (ww == 0.0f) return t.w[3] > 0.0f;
    const float za = (t.z[0] * t.w[0] + t.z[1] * t.w[1] + t.z[2] * t.w[2]) / ww;
    const float off = std::fabs(t.z[0] - za * t.w[0]) + std::fabs(t.z[1] - za * t.w[1]) + std::fabs(t.z[2] - za * t.w[2]);
    // (a place is about W over the length of W's row away from the eye: so many of the GS's 16777215 depths off at most)
    return off * off <= 32.0f * 32.0f * ww;
}
// PRIM as the packet's tags before the strip's set it (one or more of registers, A+D among them): the last there is.
bool prim_before(const Strip &d, std::uint8_t *mem, Word &prim) {
    bool found = false;
    for (Word q = d.out; q < d.out + d.tag;) {
        const Word lo = mem_w(mem, q, 0), hi = mem_w(mem, q, 1), loops = lo & 0x7FFFu, count = hi >> 28 ? hi >> 28 : 16u;
        const std::uint64_t regs = mem_w(mem, q, 2) | static_cast<std::uint64_t>(mem_w(mem, q, 3)) << 32;
        // (only whole PACKED tags that end where the strip's begins: the packet does not end before it)
        if ((hi >> 26 & 3u) != 0u || (lo & 0x8000u) || q + 1 + loops * count > d.out + d.tag) return false;
        if (loops && (hi >> 14 & 1u)) prim = hi >> 15 & 0x7FFu, found = true;
        ++q;
        for (Word i = 0; i < loops * count; ++i, ++q) {
            const Word name = static_cast<Word>(regs >> (i % count * 4u)) & 15u;
            if (name == 0u) prim = mem_w(mem, q, 0) & 0x7FFu, found = true;
            else if (name == 14u && (mem_w(mem, q, 2) & 0xFFu) == 0u) prim = mem_w(mem, q, 0) & 0x7FFu, found = true;
            else if (name != 14u) return false;
        }
    }
    return found;
}
// The registers the last strip's packet set, as the packet had them, and PRIM. A model's strips come one after the other with the
// same: PRIM need not be looked for again, and while no register was written and no picture sent in between, the GS holds all of
// it and the packet's head need not go there again (`setup`: it only writes registers that are no vertex's).
struct Head {
    static constexpr Word kMost = 16;
    Word tag = kBack, prim = 0, generation = 0;
    bool found = false, setup = false, sent = false;
    std::uint8_t bytes[kMost * 16];
} g_head;

bool only_setup(const Strip &d, std::uint8_t *mem) {
    // (one tag of A+D before the strip's, and no register of a vertex, a transfer, the frame or a signal)
    const Word lo = mem_w(mem, d.out, 0), hi = mem_w(mem, d.out, 1);
    if ((lo & 0xFFFFu) != d.tag - 1 || hi != 0x10000000u || (mem_w(mem, d.out, 2) & 15u) != 14u) return false;
    for (Word q = 1; q < d.tag; ++q) {
        const Word reg = mem_w(mem, d.out + q, 2) & 0xFFu;
        // PRIM, TEX0, CLAMP, TEX1, TEX2, XYOFFSET, MIPTBP, TEXA, TEXFLUSH, SCISSOR, ALPHA, TEST, FBA
        if (!(reg == 0x00u || (reg >= 0x06u && reg <= 0x09u) || (reg >= 0x14u && reg <= 0x19u) || (reg >= 0x34u && reg <= 0x37u) || reg == 0x3Bu || reg == 0x3Fu ||
              (reg >= 0x40u && reg <= 0x43u) || (reg >= 0x47u && reg <= 0x48u) || (reg >= 0x4Au && reg <= 0x4Bu)))
            return false;
    }
    return true;
}
bool lights_fit(const gs::StripTransform &t) {
    // (a model's strips have one set of lights: what was found for the last set holds)
    static float last[21];
    static bool known = false, answer = false;
    float now[21];
    std::memcpy(now, t.light, 36);
    std::memcpy(now + 9, t.colour, 36);
    std::memcpy(now + 18, t.ambient, 12);
    if (known && !std::memcmp(last, now, sizeof now)) return answer;
    std::memcpy(last, now, sizeof now);
    known = true;
    answer = gx_lights(t).fit;
    return answer;
}
}

void add(const ps2::vu::NativeBody *strips, Word count) {
    ps2::vu::register_native_bodies(strips, count);
    std::fprintf(stderr, "[vu] %u VU1 programs draw strips GX moves, or bend vertices in paired singles\n", static_cast<unsigned>(count));
}

bool start() {
    // (the backend may refuse for a while, a trace for instance: asked every time)
    static const bool off = std::getenv("PS2_NO_VU_STRIPS") != nullptr;
    g_way = off ? Way::off : gs::strip_backend() ? Way::gpu : check_file() ? Way::check : Way::off;
    return g_way != Way::off;
}

bool fits(const Strip &d, std::uint8_t *mem, Word &prim) {
    const Word q = d.out + d.tag, lo = mem_w(mem, q, 1), regs = mem_w(mem, q, 2);
    // (PACKED, three registers a vertex: ST, RGBAQ, XYZF2; a Gouraud strip with S, T and Q)
    if (lo >> 28 != 3u || (lo >> 26 & 3u) != 0u || (regs & 0xFFFu) != 0x412u) return false;
    if (lo >> 14 & 1u) prim = lo >> 15 & 0x7FFu;
    else {
        const bool whole = d.tag <= Head::kMost && d.tag && d.out + d.tag <= 1024u;
        if (!(whole && g_head.tag == d.tag && !std::memcmp(g_head.bytes, at(mem, d.out, 0), d.tag * 16u))) {
            g_head.sent = false;
            g_head.tag = whole ? d.tag : kBack;
            if (whole) std::memcpy(g_head.bytes, at(mem, d.out, 0), d.tag * 16u);
            g_head.found = prim_before(d, mem, g_head.prim);
            g_head.setup = whole && only_setup(d, mem);
        }
        if (!g_head.found) return false;
        prim = g_head.prim;
    }
    if ((prim & 7u) != 4u || !(prim & 8u) || (prim & 0x100u)) return false;
    if (d.t.lit && !lights_fit(d.t)) return false;
    if (!depth_fits(d.t)) return false;
    return d.held == 255.0f || (d.t.env && (prim & 0x10u));
}

bool open(Strip &d, std::uint8_t *mem, Word prim, gs::StripSpace &space) {
    const Word q = d.out + d.tag;
    const bool own = mem_w(mem, q, 1) >> 14 & 1u;  // (PRIM is in the strip's own tag)
    if (d.tag && !(!own && g_head.sent && g_head.generation == gs::g_setup_generation)) {
        mem_put(mem, q, 0, 0x8000u);  // (an empty tag ends the packet here: its first tags set registers)
        ps2::vu::kick(1, d.out);
    }
    mem_put(mem, q, 0, d.count | 0x8000u);
    if (own) gs::write(0, prim);
    g_head.sent = !own && g_head.setup;
    g_head.generation = gs::g_setup_generation;
    if (!gs::strip_open(space, d.t.env != 0)) return false;
    if (!space.draw) return true;
    if (d.t.env)
        for (int k = 0; k < 4; ++k) {
            d.t.env_rows[0][k] = d.env[0][k] * space.su;
            d.t.env_rows[1][k] = d.env[1][k] * space.sv;
        }
    return gs::strip_transform(d.t, space);
}

Word *spare() { return g_spare; }

void send_spare(const Strip &d, const std::uint8_t *cut, Word each) {
    // each run of drawn triangles as a strip of its own; one that starts at an odd vertex gets that vertex twice, so that
    // its triangles turn as they do in the whole strip
    static const std::uint8_t none[kMost + 1] = {};
    static Word run[(kMost + 1) * 10];
    for (Word i = 2; i < d.count;) {
        if (cut[i]) {
            ++i;
            continue;
        }
        Word end = i;
        while (end < d.count && !cut[end]) ++end;
        const Word first = i - 2, twice = first & 1u, n = end - first;
        std::memcpy(run, g_spare + first * each, each * 4u);
        std::memcpy(run + twice * each, g_spare + first * each, n * each * 4u);
        gs::strip_send(run, none, n + twice);
        i = end;
    }
}

// ---- held against the translated program ---------------------------------------------------------------------------------
struct Check {
    ps2::Vu0Regs regs;
    std::uint8_t mem[16384];
};

namespace {
struct Row {
    std::uint64_t strips = 0, vertices = 0, place = 0, depth = 0, colour = 0, texture = 0, cut = 0, refused = 0;
    float far_place = 0.0f, far_depth = 0.0f;
};
std::map<std::string, Row> &rows() {
    static auto *const all = new std::map<std::string, Row>;
    static const bool once = [] {
        std::atexit([] {
            std::FILE *const f = std::fopen(check_file(), "w");
            if (!f) return;
            for (const auto &[name, r] : rows())
                std::fprintf(f, "%s %llu %llu wrong: %llu %llu %llu %llu %llu; %llu; %g %g\n", name.c_str(), static_cast<unsigned long long>(r.strips),
                             static_cast<unsigned long long>(r.vertices), static_cast<unsigned long long>(r.place), static_cast<unsigned long long>(r.depth),
                             static_cast<unsigned long long>(r.colour), static_cast<unsigned long long>(r.texture), static_cast<unsigned long long>(r.cut),
                             static_cast<unsigned long long>(r.refused), static_cast<double>(r.far_place), static_cast<double>(r.far_depth));
            std::fclose(f);
        });
        return true;
    }();
    (void)once;
    return *all;
}
Row &row(const Place &place) { return rows()[std::string(place.key) + " " + place.way]; }
}

bool asked(const Place &place) {
    static const char *const only = std::getenv("PS2_VU_STRIP_ONLY");
    return !only || std::strstr(only, place.key) != nullptr;
}
void refused(const Place &place) { ++row(place).refused; }

void bend_check(const Place &place, const Bend &b, const std::uint8_t *mem, const std::uint8_t *mine, Word top, Word n) {
    Row &to = row(place);
    ++to.strips;
    to.vertices += n;
    const auto apart = [&](Word q) {
        float most_ = 0.0f;
        for (Word k = 0; k < 3; ++k) {
            const float theirs = vf(mem + q * 16u, k), ours = vf(mine + q * 16u, k);
            const float off = std::fabs(theirs - ours) / std::max(1.0f, std::fabs(theirs));
            most_ = std::max(most_, bits(theirs) == bits(ours) ? 0.0f : off >= 0.0f ? off : 1e9f);  // (1e9: one is no number)
        }
        return most_;
    };
    for (Word i = 0; i < n; ++i) {
        const Word v = top + 1 + i * b.stride;
        const float off = apart(v + b.to);
        to.far_place = std::max(to.far_place, off);
        if (off > 1e-4f) ++to.place;
        if (b.normal != kBack && apart(v + b.normal_to) > 1e-4f) ++to.colour;
    }
}

Check *check_begin(const Strip &, const ps2::Vu0Regs &r, const std::uint8_t *mem) {
    static Check c;
    c.regs = r;
    std::memcpy(c.mem, mem, sizeof c.mem);
    return &c;
}

void check_end(Check *c, const Strip &d, const Place &place, ps2::Vu0Regs &r, std::uint8_t *mem, const Word *words, const std::uint8_t *cut, Word each, bool textured) {
    Row &to = row(place);
    ++to.strips;
    to.vertices += d.count;
    const gs::StripTransform &t = d.t;
    const auto times = [](const float *m, const float *p) { return m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3]; };
    // (the depth GX makes: gx_gpu.cpp, strip_transform)
    const float ww = t.w[0] * t.w[0] + t.w[1] * t.w[1] + t.w[2] * t.w[2];
    const float za = ww > 0.0f ? (t.z[0] * t.w[0] + t.z[1] * t.w[1] + t.z[2] * t.w[2]) / ww : 0.0f, zb = t.z[3] - za * t.w[3];
    GxLights lights;
    if (t.lit) lights = gx_lights(t);
    float x[kMost], y[kMost];
    bool inside[kMost];
    for (Word i = 0; i < d.count; ++i) {
        const Word *const w = words + i * each;
        const float p[3] = {number(w[0]), number(w[1]), number(w[2])};
        const float over = times(t.w, p);
        x[i] = times(t.x, p) / over;
        y[i] = times(t.y, p) / over;
        const float z = times(t.z, p) / over;
        inside[i] = over > 0.0f && x[i] > 0.5f && x[i] < 4095.0f && y[i] > 0.5f && y[i] < 4095.0f && z > 0.0f && z < 16777215.0f;
        const Word q = d.out + d.tag + 1 + i * 3;
        const Word flags = mem_w(mem, q + 2, 3);
        if (i >= 2) {
            const float area = (x[i - 1] - x[i - 2]) * (y[i] - y[i - 2]) - (y[i - 1] - y[i - 2]) * (x[i] - x[i - 2]);
            const bool all = inside[i] && inside[i - 1] && inside[i - 2] && (i < 3 || inside[i - 3]);
            const bool turned = t.cull && (i & 1u ? -area : area) > 0.0f, thin = std::fabs(area) < 1.0f;
            const bool left = (flags >> 15 & 1u) != 0;
            // (a triangle that reaches out of the range, or the one behind it, is GX's to clip: drawn or not, its packet
            // does not say)
            if (cut[i] ? !left : all && !thin && left != turned) ++to.cut;
        }
        if (!inside[i]) continue;
        const float place_off = std::max(std::fabs(x[i] - static_cast<float>(mem_w(mem, q + 2, 0) & 0xFFFFu) / 16.0f), std::fabs(y[i] - static_cast<float>(mem_w(mem, q + 2, 1) & 0xFFFFu) / 16.0f));
        to.far_place = std::max(to.far_place, place_off);
        if (!(place_off <= 0.25f)) ++to.place;
        const float depth_off = std::fabs((ww > 0.0f ? za + zb / over : z) - static_cast<float>(mem_w(mem, q + 2, 2) >> 4 & 0xFFFFFFu));
        to.far_depth = std::max(to.far_depth, depth_off);
        if (!(depth_off <= 64.0f)) ++to.depth;
        const Word got[4] = {mem_w(mem, q + 1, 0) & 0xFFu, mem_w(mem, q + 1, 1) & 0xFFu, mem_w(mem, q + 1, 2) & 0xFFu, gs::strip_alpha(mem_w(mem, q + 1, 3) & 0xFFu)};
        bool right = true;
        if (t.lit) {
            float n[3] = {number(w[3]), number(w[4]), number(w[5])};
            const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            for (float &x : n) x = length > 0.0f ? x / length : 0.0f;  // (GX lights with a normal of unit length)
            for (int k = 0; k < 3; ++k) {
                float sum = lights.ambient[k];
                for (int l = 0; l < lights.count; ++l)
                    sum += lights.colour[l][k] * std::max(lights.direction[l][0] * n[0] + lights.direction[l][1] * n[1] + lights.direction[l][2] * n[2], 0.0f);
                // (normals a game's skinning made shorter are lit as if they were not: a few numbers off, rarely more)
                right = right && std::fabs(std::min(sum, d.held) - static_cast<float>(got[k])) <= 32.0f;
            }
            right = right && (t.tinted ? w[6] & 0xFFu : t.alpha) == got[3];
        } else {
            right = w[3] == (got[0] << 24 | got[1] << 16 | got[2] << 8 | got[3]);
        }
        if (!right) ++to.colour;
        if (textured) {
            const float over_q = 1.0f / mem_f(mem, q, 2);
            for (Word k = 0; k < 2; ++k) {
                const float want = mem_f(mem, q, k) * over_q;
                const float have = t.env ? d.env[k][0] * number(w[3]) + d.env[k][1] * number(w[4]) + d.env[k][2] * number(w[5]) + d.env[k][3] : number(w[each - 2 + k]);
                if (!(std::fabs(want - have) <= 0.002f * std::max(1.0f, std::fabs(want)))) {
                    ++to.texture;
                    break;
                }
            }
        }
    }
    // what GX's way leaves: the registers as they were. (The packet stays as the program made it, no-draw bits and all: this
    // run draws what the program left out the way the game does, and GX's clips it. PS2_GS=gpu shows what comes of that.)
    r = c->regs;
}
}
