// Synthetic textured points exercise the Wii path and the traced reference.
#include "gs/raster.hpp"

#include <cassert>
#include <cmath>
#include <cstdlib>

using u32 = std::uint32_t;
using u64 = std::uint64_t;

namespace ps2::gs {
static u32 texels[4], pixel, reads;
std::uint8_t *memory() { std::abort(); }
const Swizzle &swizzle() { std::abort(); }  // (the row-wise paths are off here: tests/runtime/gs_fast.cpp)
u32 address32_page_row(u32, u32, u32, u32, const u32 *&) { std::abort(); }
void mip_levels(const Context &, u32 *, u32 *) {}

u32 read_pixel(u32 fmt, u32 bp, u32, u32 x, u32 y) {
    if (bp != 32) return pixel;
    assert(fmt == PSMCT32 && x < 2 && y < 2);
    ++reads;
    return texels[x + 2 * y];
}

void write_pixel(u32 fmt, u32 bp, u32, u32 x, u32 y, u32 value) {
    assert(fmt == PSMCT32 && bp == 512 && x == 0 && y == 0);
    pixel = value;
}
}  // namespace ps2::gs

using namespace ps2::gs;

static u32 expected(unsigned x, unsigned y) {
    const unsigned weights[] = {(16 - x) * (16 - y), x * (16 - y), (16 - x) * y, x * y};
    u32 rgba = 0;
    for (unsigned shift = 0; shift != 32; shift += 8) {
        unsigned sum = 128;
        for (int i = 0; i < 4; ++i) sum += weights[i] * ((texels[i] >> shift) & 255);
        rgba |= (sum / 256) << shift;
    }
    return rgba;
}

static u32 draw(bool trace, Vertex v, bool fixed, unsigned expected_reads) {
    State s{};
    s.prmodecont = 1;
    s.prim = fixed ? 0x110 : 0x10;
    auto &c = s.ctx[0];
    c.frame = 16 | (1u << 16);
    c.tex0 = 32 | (1u << 14) | (1u << 26) | (u64{1} << 30) | (u64{3} << 34);
    c.tex1 = (1u << 5) | (1u << 6);
    c.zbuf = u64{1} << 32;
    raster::g_probe.on = trace;
    reads = 0;
    pixel = trace ? 0x12345678 : 0x87654321;
    raster::draw(s, &v, 1);
    assert(reads == expected_reads);
    return pixel;
}

int main() {
    ps2::gs::raster::set_fast(false);
    unsigned seed = 7;
    for (unsigned pattern = 0; pattern < 256; ++pattern) {
        for (auto &word : texels) {
            seed = seed * 1664525u + 1013904223u;
            word = pattern == 0 ? 0xffffffffu : pattern == 1 ? 0u : seed;
        }
        for (unsigned y = 0; y < 16; ++y) {
            for (unsigned x = 0; x < 16; ++x) {
                const auto result = expected(x, y);
                Vertex v{};
                v.u = 8 + x;
                v.v = 8 + y;
                assert(draw(true, v, true, 4) == result);
                assert(draw(false, v, true, (x ? 2 : 1) * (y ? 2 : 1)) == result);
            }
        }
    }
    // Fractional STQ coordinates can fall between sixteenths. Include
    // values on either side of a rounding threshold and zero-weight axes.
    for (float u : {0.25f, 0.42f, std::nextafter(0.5f, 0.f), 0.5f, std::nextafter(0.5f, 1.f)}) {
        for (float t : {0.25f, 0.68f, 0.5f}) {
            Vertex v{};
            v.q = 1;
            v.s = u;
            v.t = t;
            const auto reference = draw(true, v, false, 4);
            assert(draw(false, v, false, (u == 0.25f ? 1 : 2) * (t == 0.25f ? 1 : 2)) == reference);
        }
    }
}
