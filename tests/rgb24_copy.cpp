// Differential test of the Wii sprite path against the scalar GS renderer.
#include "gs/raster.hpp"
#include "ps2/memory.hpp"

#include <algorithm>
#include <cassert>
#include <vector>

namespace ps2::gs {
static std::vector<std::uint8_t> ram(kMemorySize);
static std::uint32_t table[32][64];
static unsigned visits;

std::uint8_t *memory() { return ram.data(); }
const Swizzle &swizzle() { std::abort(); }  // (the row-wise paths are off here: tests/runtime/gs_fast.cpp)
void mip_levels(const Context &, std::uint32_t *, std::uint32_t *) {}

std::uint32_t address32_page_row(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y,
                                 const std::uint32_t *&offsets) {
    ++visits;
    offsets = table[y % 32];
    return bp * 256 + (x / 64 + y / 32 * std::max(1u, bw)) * 8192;
}

// Independent per-pixel lookup with a nonlinear permutation in each page.
static auto *address(unsigned bp, unsigned bw, unsigned x, unsigned y, bool depth = false) {
    const auto page = (y >> 5) * std::max(1u, bw) + (x >> 6);
    auto slot = ((x & 63) * 32 + (y & 31)) ^ 731;
    // The depth page reverses the order of the four 2 KiB groups.
    if (depth) slot = (3 - slot / 512) * 512 + slot % 512;
    return ram.data() + ((bp * 256 + page * 8192 + slot * 4) % kMemorySize);
}

std::uint32_t read_pixel(std::uint32_t fmt, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y) {
    const auto word = load<std::uint32_t>(address(bp, bw, x, y, fmt == PSMZ24 || fmt == PSMZ32));
    return fmt == PSMCT24 || fmt == PSMZ24 ? word & 0xffffffu : word;
}

void write_pixel(std::uint32_t fmt, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y,
                 std::uint32_t value) {
    auto *dst = address(bp, bw, x, y, fmt == PSMZ24 || fmt == PSMZ32);
    if (fmt == PSMZ24) value = (value & 0xffffffu) | (load<std::uint32_t>(dst) & 0xff000000u);
    store(dst, value);
}
}  // namespace ps2::gs

using namespace ps2::gs;
using u64 = std::uint64_t;

static void compare(unsigned width, unsigned height, unsigned left, unsigned top,
                    unsigned tbp, unsigned pitch, unsigned fbp, unsigned stride,
                    bool fast, auto change) {
    State s{};
    s.prim = 0x116;
    s.prmodecont = 1;
    auto &c = s.ctx[0];
    c.tex0 = tbp | (pitch << 14) | (PSMCT24 << 20) | (10u << 26) | (u64{10} << 30);
    c.frame = fbp | (stride << 16) | (u64{PSMCT24} << 24);
    c.test = 3u << 16;
    c.zbuf = u64{1} << 32;
    c.scissor = (u64{1023} << 16) | (u64{1023} << 48);
    Vertex v[2]{};
    v[0].x = left * 16;
    v[0].y = top * 16;
    v[1].u = width * 16;
    v[1].v = height * 16;
    v[1].x = v[0].x + v[1].u;
    v[1].y = v[0].y + v[1].v;
    v[1].r = v[1].g = v[1].b = 128;
    change(s, c, v);
    const auto before = ram;
    raster::reset();
    raster::g_probe.on = true;
    visits = 0;
    raster::draw(s, v, 2);
    assert(!visits);
    const auto expected = ram;
    ram = before;
    raster::g_probe.on = false;
    raster::draw(s, v, 2);
    assert(fast == (visits != 0));
    assert(ram == expected);  // also checks alpha bytes and untouched pages
    ram = before;
}

static void check_color_sprites() {
    State st{};
    st.prmodecont = st.colclamp = 1;
    st.prim = 6 | 0x40;
    auto &c = st.ctx[0];
    c.frame = 511 | (3u << 16);
    c.scissor = (u64{191} << 16) | (u64{95} << 48);
    c.test = 0x31001;  // alpha NEVER, FB_ONLY, depth ALWAYS
    c.alpha = 0x64 | (u64{128} << 32);
    Vertex v[2]{};
    v[1].x = 128 * 16;
    v[1].y = 64 * 16;
    v[1].r = 37; v[1].g = 196; v[1].b = 222; v[1].a = 58;
    const auto check = [&](const State &sample, bool fast) {
        const auto before = ram;
        raster::g_probe.on = true;
        visits = 0;
        raster::draw(sample, v, 2);
        assert(!visits);
        const auto expected = ram;
        ram = before;
        raster::g_probe.on = false;
        raster::draw(sample, v, 2);
        assert((visits != 0) == fast);
        assert(ram == expected);
        ram = before;
    };
    check(st, true);  // full pages wrapping past the end of VRAM
    for (unsigned format : {PSMCT32, PSMCT24}) {
        for (unsigned scan : {0u, 2u, 3u}) {
            auto sample = st;
            sample.scanmsk = scan;
            auto &ctx = sample.ctx[0];
            ctx.frame |= (u64{format} << 24) | (u64{0x5a0f80ff} << 32);
            ctx.scissor = 3u | (u64{83} << 16) | (u64{17} << 32) | (u64{56} << 48);
            ctx.fba = 1;
            check(sample, true);
            ctx.alpha = 0x44;
            check(sample, true);  // use source alpha before applying FBA
            ctx.alpha = 0x64 | (u64{63} << 32);
            check(sample, true);
            ctx.alpha = 0x54;
            check(sample, format == PSMCT24);
        }
    }
    std::swap(v[0].x, v[1].x);
    v[0].y = 9;
    v[1].a = 128;
    c.alpha = 0x44;
    check(st, true);
    for (unsigned a : {0u, 1u, 63u, 64u, 127u, 129u, 255u}) {
        v[1].a = a;
        check(st, a <= 128);
    }
    v[1].a = 127;
    st.pabe = 1;
    check(st, true);
    st.pabe = 0;
    c.alpha = 0x48;  // additive blend
    check(st, false);
    for (unsigned format : {PSMZ24, PSMZ32}) {
        State sample = st;
        auto &ctx = sample.ctx[0];
        ctx.zbuf = 10 | (u64{format & 15u} << 24);
        v[1].z = 0x789abc;
        // Less than, equal to and greater than the incoming depth.
        for (unsigned x = 0; x < 128; ++x)
            write_pixel(format, 10 * 32, 3, x, 1, v[1].z + x % 3 - 1);
        ctx.test = 0x51001;  // FB_ONLY and GEQUAL
        check(sample, true);
        ctx.test = 0x71001;  // FB_ONLY and GREATER
        check(sample, true);
        v[1].z = 0;
        check(sample, false);  // GREATER can never pass, no page reads
        v[1].z = 0x87345678;
        ctx.test = 0x50000;
        check(sample, false);  // enabled depth writes
        ctx.zbuf |= u64{1} << 32;
        check(sample, true);
        ctx.alpha = 0x58;
        check(sample, false);  // variable destination alpha
        ctx.frame |= (u64{PSMCT24} << 24) | (u64{0x3f7040a1} << 32);
        ctx.fba = 1;
        check(sample, true);
        ctx.alpha = 0x68 | (u64{255} << 32);
        sample.colclamp = 0;
        sample.scanmsk = 2;
        check(sample, true);
        // Shared color and depth pages, wrapping at the end of memory.
        ctx.zbuf = 511 | (u64{format & 15u} << 24) | (u64{1} << 32);
        ctx.frame = 511 | (3u << 16);
        ctx.test = 0x70000;
        sample.scanmsk = 0;
        check(sample, true);
    }
    v[1].z = 0;
    for (unsigned factor : {0u, 1u, 64u, 127u, 129u, 255u}) {
        c.alpha = 0x64 | (u64{factor} << 32);
        check(st, factor <= 128);
    }
    c.alpha = 0x64 | (u64{128} << 32);
    for (unsigned test : {0x30000u, 0x11001u, 0x35001u, 0x51001u, 0x30001u, 0x33001u}) {
        c.test = test;
        check(st, false);
    }
    c.test = 0x30000;
    c.zbuf = u64{1} << 32;
    check(st, true);
    st.prim = 6;
    c.frame = 0;
    check(st, true);  // GS pitch zero with overlapping pages
    st.prim |= 0x20;
    check(st, false);

    st.prim = 6 | 0x40;
    c.frame = 511 | (3u << 16);
    c.alpha = 0x48;
    // Unconditional depth clears. The scalar path resolves color and depth
    // independently, including their different block permutations.
    for (unsigned format : {PSMZ24, PSMZ32}) {
        State clear = st;
        auto &ctx = clear.ctx[0];
        ctx.test = 0x32001;  // alpha NEVER, ZB_ONLY, depth ALWAYS
        ctx.zbuf = 511 | (u64{format & 15u} << 24);
        v[0].x = v[0].y = 0;
        v[1].x = 128 * 16;
        v[1].y = 64 * 16;
        // Deterministic work bound for CI. These four full pages should
        // use at most one row lookup per page for each written buffer.
        for (auto z : {0u, 0x789abcu, 0x81234567u, 0xffffffffu}) {
            v[1].z = z;
            check(clear, true);  // full pages, wrapped depth, blend enabled
            assert(visits <= 4);
        }
        clear.prim = 6;
        ctx.test = 0x30000;  // write both buffers
        check(clear, false);  // identical bases
        ctx.zbuf = 3 | (u64{format & 15u} << 24);
        check(clear, false);  // last color page aliases first depth page
        ctx.zbuf = 4 | (u64{format & 15u} << 24);
        check(clear, true);   // adjacent after wrap
        assert(visits <= 8);
        ctx.frame = 3 | (3u << 16);
        ctx.zbuf = 511 | (u64{format & 15u} << 24);
        check(clear, false);  // last depth page aliases first color page
        ctx.frame = 4 | (3u << 16);
        check(clear, true);
        assert(visits <= 8);
        ctx.frame |= (u64{PSMCT24} << 24) | (u64{0x0f550300} << 32);
        ctx.fba = 1;
        ctx.scissor = 13u | (u64{111} << 16) | (u64{3} << 32) | (u64{51} << 48);
        for (unsigned scan : {0u, 2u, 3u}) {
            clear.scanmsk = scan;
            ctx.test = 0x30003;  // both tests always pass
            check(clear, true);
            ctx.test = 0x32001;
            check(clear, true);
        }
        ctx.test |= 0x4000;
        check(clear, false);  // destination alpha test
        ctx.test = 0x52001;
        check(clear, false);  // conditional depth
        ctx.test = 0x32001;
        ctx.zbuf |= u64{1} << 32;
        check(clear, false);  // masked depth, no writes
        ctx.test = 0x2001;
        check(clear, false);  // disabled depth, no writes
    }
}

// Exercise every source byte, destination byte and supported weight in each
// channel. Use different permutations so a carry or swapped lane is visible.
static void check_blend_weights() {
    State s{};
    s.prim = 6 | 0x40 | 0x08;
    s.prmodecont = s.colclamp = 1;
    auto &c = s.ctx[0];
    c.frame = 4u << 16;
    c.scissor = u64{255} << 16;
    c.test = 0x31001;
    c.alpha = 0x44;
    Vertex v[2]{};
    v[1].x = 256 * 16;
    v[1].y = 16;
    raster::g_probe.on = false;
    for (int weight = 0; weight <= 128; ++weight) {
        // Independent signed reference. Integer division truncates toward
        // zero, while the GS rounds negative differences down.
        const auto channel = [weight](int src, int dst) -> unsigned {
            const int product = (src - dst) * weight;
            return dst + (product < 0 ? product - 127 : product) / 128;
        };
        for (unsigned src = 0; src < 256; ++src) {
            v[1].r = src;
            v[1].g = 255 - src;
            v[1].b = src ^ 85;
            v[1].a = weight;
            for (unsigned x = 0; x < 256; ++x)
                ps2::store(address(0, 4, x, 0), x | ((x ^ 170) << 8) | ((255 - x) << 16) | 0xf0000000u);
            visits = 0;
            raster::draw(s, v, 2);
            assert(visits == 4);
            for (unsigned x = 0; x < 256; ++x) {
                const auto expected = channel(src, x) | (channel(255 - src, x ^ 170) << 8) |
                                      (channel(src ^ 85, 255 - x) << 16) | (unsigned(weight) << 24);
                assert(ps2::load<std::uint32_t>(address(0, 4, x, 0)) == expected);
            }
        }
    }
}

int main() {
    ps2::gs::raster::set_fast(false);
    for (unsigned y = 0; y < 32; ++y)
        for (unsigned x = 0; x < 64; ++x) table[y][x] = ((x * 32 + y) ^ 731u) * 4;
    unsigned seed = 17;
    for (auto &byte : ram) {
        seed = seed * 1664525u + 1013904223u;
        byte = seed >> 24;
    }
    check_color_sprites();
    const auto keep = [](State &, Context &, Vertex *) {};
    compare(512, 448, 0, 0, 0, 8, 112, 8, true, keep); // adjacent surfaces, rounding corrections
    compare(128, 64, 64, 32, 17, 2, 503, 3, true, keep); // ends at the VRAM boundary
    compare(64, 32, 0, 0, 511 * 32, 1, 0, 1, true, [](State &, Context &c, Vertex *v) {
        c.tex0 |= u64{1} << 35;  // decal
        v[1].g = 3;
    });
    compare(64, 32, 0, 0, 0, 1, 0, 1, false, keep);
    compare(64, 32, 0, 0, 511 * 32 + 1, 1, 1, 1, false, keep);
    compare(128, 64, 0, 0, 0, 2, 511, 2, false, keep);
    compare(128, 64, 0, 0, 0, 1, 64, 2, false, keep);
    compare(64, 32, 1, 0, 0, 1, 64, 2, false, keep);
    compare(64, 36, 0, 0, 0, 1, 64, 1, false, keep);
    compare(192, 32, 0, 0, 0, 3, 64, 3, false, keep);
    compare(64, 32, 0, 0, 0, 0, 64, 1, false, keep);
    compare(64, 32, 0, 0, 0, 1, 64, 0, false, keep);
    auto fallback = [](auto edit) { compare(64, 32, 0, 0, 0, 1, 64, 1, false, edit); };
    fallback([](State &, Context &c, Vertex *) { c.frame |= u64{1} << 32; });
    fallback([](State &, Context &c, Vertex *) { c.scissor |= 1; });
    fallback([](State &, Context &c, Vertex *) { c.tex1 = 1u << 5; });
    fallback([](State &, Context &c, Vertex *) { c.zbuf = 0; });
    fallback([](State &, Context &c, Vertex *) { c.test |= 1; });
    fallback([](State &, Context &c, Vertex *) { c.test |= 1u << 14; });
    fallback([](State &, Context &c, Vertex *) { c.test = 5u << 16; });
    fallback([](State &, Context &c, Vertex *) { c.clamp = 2; });
    fallback([](State &, Context &c, Vertex *) { c.frame &= ~(u64{63} << 24); });
    fallback([](State &, Context &c, Vertex *) { c.tex0 &= ~(u64{63} << 20); });
    fallback([](State &, Context &c, Vertex *) { c.tex0 &= ~(u64{15} << 26); });
    fallback([](State &, Context &, Vertex *v) { --v[1].r; });
    fallback([](State &, Context &, Vertex *v) { ++v[0].u; });
    fallback([](State &, Context &, Vertex *v) { v[1].u /= 2; });
    fallback([](State &, Context &, Vertex *v) { std::swap(v[0], v[1]); });
    fallback([](State &s, Context &, Vertex *) { s.prim |= 0x40; });
    fallback([](State &s, Context &, Vertex *) { s.scanmsk = 2; });
    check_blend_weights();
}
