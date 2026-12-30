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
void mip_levels(const Context &, std::uint32_t *, std::uint32_t *) {}

std::uint32_t address32_page_row(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y,
                                 const std::uint32_t *&offsets) {
    ++visits;
    offsets = table[y % 32];
    return bp * 256 + (x / 64 + y / 32 * std::max(1u, bw)) * 8192;
}

// Independent per-pixel lookup with a nonlinear permutation in each page.
static auto *address(unsigned bp, unsigned bw, unsigned x, unsigned y) {
    const auto page = (y >> 5) * std::max(1u, bw) + (x >> 6);
    const auto slot = ((x & 63) * 32 + (y & 31)) ^ 731;
    return ram.data() + ((bp * 256 + page * 8192 + slot * 4) % kMemorySize);
}

std::uint32_t read_pixel(std::uint32_t fmt, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y) {
    const auto word = load<std::uint32_t>(address(bp, bw, x, y));
    return fmt == PSMCT24 ? word & 0xffffffu : word;
}

void write_pixel(std::uint32_t, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y,
                 std::uint32_t value) {
    store(address(bp, bw, x, y), value);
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

int main() {
    for (unsigned y = 0; y < 32; ++y)
        for (unsigned x = 0; x < 64; ++x) table[y][x] = ((x * 32 + y) ^ 731u) * 4;
    unsigned seed = 17;
    for (auto &byte : ram) {
        seed = seed * 1664525u + 1013904223u;
        byte = seed >> 24;
    }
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
}
