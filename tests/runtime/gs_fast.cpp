// SPDX-License-Identifier: MIT
// The software GS's fast paths against its general path (plot() for every pixel, the
// read-out through read_pixel): synthetic draw lists of random states (sprites, triangles, strips and fans,
// lines and points; every frame, depth and texture format the fast paths take and some they leave to
// plot(); alpha and depth tests, blending, masks, wrap modes, scan masks) drawn both ways over the same
// random GS memory must leave GS memory and the displayed frame the same byte for byte.
//
//   gs_fast                     the comparison (ctest)
//   gs_fast <scene> <frames>    a bench: clear, clut, tri, text, readout (PS2_GS_GENERAL=1: the
//                                        general path), for wii/tools/qemu_icount.py
#include "gs/gs.hpp"
#include "gs/raster.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace ps2;

namespace {

int g_failures = 0;

std::uint32_t g_seed = 1;
std::uint32_t rnd() {
    g_seed ^= g_seed << 13;
    g_seed ^= g_seed >> 17;
    g_seed ^= g_seed << 5;
    return g_seed;
}
std::uint32_t pick(std::uint32_t n) { return rnd() % n; }

void w(std::uint32_t reg, std::uint64_t v) { gs::write(reg, v); }

std::uint64_t f2u(float f) {
    std::uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

// an image transfer (host to local) of bytes in guest order
void upload(std::uint32_t dbp, std::uint32_t dbw, std::uint32_t psm, std::uint32_t w_, std::uint32_t h, const std::vector<std::uint8_t> &data) {
    w(0x50, (std::uint64_t(dbp) << 32) | (std::uint64_t(dbw) << 48) | (std::uint64_t(psm) << 56));
    w(0x51, 0);
    w(0x52, w_ | (std::uint64_t(h) << 32));
    w(0x53, 0);
    gs::write_image(data.data(), static_cast<std::uint32_t>(data.size() / 16));
}

void le32(std::vector<std::uint8_t> &v, std::size_t at, std::uint32_t x) {
    v[at] = static_cast<std::uint8_t>(x), v[at + 1] = static_cast<std::uint8_t>(x >> 8), v[at + 2] = static_cast<std::uint8_t>(x >> 16),
    v[at + 3] = static_cast<std::uint8_t>(x >> 24);
}

// ---- the bench's draw lists (640x448 PSMCT32 frame, Z24) ----
constexpr std::uint32_t kW = 640, kH = 448;
constexpr std::uint64_t kFrame = 0 | (10ull << 16) | (0ull << 24);
constexpr std::uint32_t kZbp = 150;
constexpr std::uint32_t kT8 = 300 * 32, kClut = 310 * 32, kT32 = 312 * 32, kT4 = 322 * 32, kClut4 = 324 * 32;

void display_640x448(std::uint32_t psm) {
    gs::write_privileged(0x0000, 0x1 | (1u << 5) | (0xFFull << 8));
    gs::write_privileged(0x0020, 1);
    gs::write_privileged(0x0070, 0 | (10u << 9) | (psm << 15));
    gs::write_privileged(0x0080, 636ull | (50ull << 12) | (3ull << 23) | (2559ull << 32) | (447ull << 44));
}

void bench_setup() {
    gs::init();
    gs::reset();
    display_640x448(0);
    w(0x1A, 1), w(0x4C, kFrame), w(0x4E, kZbp | (1ull << 24)), w(0x40, (kW - 1ull) << 16 | (std::uint64_t(kH - 1) << 48)), w(0x18, 0), w(0x45, 0);
    std::vector<std::uint8_t> t8(256 * 256), clut(256 * 4), t32(128 * 128 * 4), t4(32 * 32 / 2), clut4(64);
    for (std::uint32_t y = 0; y < 256; ++y)
        for (std::uint32_t x = 0; x < 256; ++x) t8[y * 256 + x] = static_cast<std::uint8_t>((x ^ y) + (x >> 3));
    for (std::uint32_t i = 0; i < 256; ++i) le32(clut, i * 4, i | ((255 - i) << 8) | (((i * 3) & 255) << 16) | (0x80u << 24));
    g_seed = 1;
    for (std::uint32_t i = 0; i < 128 * 128; ++i) le32(t32, i * 4, rnd() | 0x80000000u);
    for (auto &b : t4) b = static_cast<std::uint8_t>(rnd());
    for (std::uint32_t i = 0; i < 16; ++i) le32(clut4, i * 4, (i * 16) | (200u << 8) | (100u << 16) | ((i ? 0x80u : 0u) << 24));
    upload(kT8, 4, 0x13, 256, 256, t8);
    upload(kClut, 1, 0x00, 16, 16, clut);
    upload(kT32, 2, 0x00, 128, 128, t32);
    upload(kT4, 1, 0x14, 32, 32, t4);
    upload(kClut4, 1, 0x00, 8, 2, clut4);
}

void xyz(std::uint32_t x, std::uint32_t y, std::uint32_t z) { w(0x05, x | (std::uint64_t(y) << 16) | (std::uint64_t(z) << 32)); }

// one flat full-screen sprite
void scene_clear() {
    w(0x47, 0x30000), w(0x4C, kFrame);
    w(0x00, 6);
    w(0x01, 0x40 | (0x30u << 8) | (0x20u << 16) | (0x80u << 24));
    xyz(0, 0, 0);
    xyz(kW << 4, kH << 4, 0);
}

// a full-screen sprite from a 256x256 PSMT8 picture and its CT32 CLUT, bilinear (the picture is enlarged)
void scene_clut(bool bilinear) {
    w(0x47, 0x30000), w(0x3F, 0);
    w(0x06, std::uint64_t(kT8) | (4ull << 14) | (0x13ull << 20) | (8ull << 26) | (8ull << 30) | (1ull << 34) | (1ull << 35) | (std::uint64_t(kClut) << 37) | (1ull << 61));
    w(0x14, bilinear ? (1ull << 5) | (1ull << 6) : 0), w(0x08, 0);
    w(0x00, 6 | (1u << 4) | (1u << 8));
    w(0x03, 0), xyz(0, 0, 0);
    w(0x03, (256u << 4) | (256u << 4 << 16)), xyz(kW << 4, kH << 4, 0);
}

// 600 gouraud textured triangles, z test greater, 32-bit texture (bilinear)
void scene_tri(bool bilinear) {
    w(0x47, 0x30000 | (1u << 16) | (2u << 17)), w(0x3F, 0), w(0x4E, kZbp | (1ull << 24));
    w(0x06, std::uint64_t(kT32) | (2ull << 14) | (0x00ull << 20) | (7ull << 26) | (7ull << 30) | (1ull << 34) | (0ull << 35));
    w(0x14, bilinear ? (1ull << 5) | (1ull << 6) : 0), w(0x08, 0);
    g_seed = 7;
    w(0x00, 3 | (1u << 3) | (1u << 4) | (1u << 8));
    for (std::uint32_t t = 0; t < 600; ++t) {
        const int cx = static_cast<int>(rnd() % (kW - 40)) + 20, cy = static_cast<int>(rnd() % (kH - 40)) + 20;
        const std::uint32_t z = rnd() & 0xFFFFFFu;
        for (int k = 0; k < 3; ++k) {
            static const int dx[3] = {-20, 22, -4}, dy[3] = {-18, -6, 20};
            w(0x01, (rnd() & 0xFF) | ((rnd() & 0xFF) << 8) | ((rnd() & 0xFF) << 16) | (0x80u << 24));
            w(0x03, ((rnd() & 127) << 4) | (((rnd() & 127) << 4) << 16));
            xyz(static_cast<std::uint32_t>(cx + dx[k]) << 4, static_cast<std::uint32_t>(cy + dy[k]) << 4, z);
        }
    }
}

// 300 alpha-blended 16x16 PSMT4 sprites, alpha test
void scene_text() {
    w(0x47, 0x30000 | 1u | (5u << 1)), w(0x3F, 0), w(0x42, 0 | (1u << 2) | (0u << 4) | (1u << 6));
    w(0x06, std::uint64_t(kT4) | (1ull << 14) | (0x14ull << 20) | (5ull << 26) | (5ull << 30) | (1ull << 34) | (0ull << 35) | (std::uint64_t(kClut4) << 37) | (1ull << 61));
    w(0x14, 0), w(0x08, 0), w(0x01, 0x80808080ull);
    w(0x00, 6 | (1u << 4) | (1u << 6) | (1u << 8));
    for (std::uint32_t i = 0; i < 300; ++i) {
        const std::uint32_t x = (i % 36) * 17 + 10, y = (i / 36) * 20 + 40;
        w(0x03, 0), xyz(x << 4, y << 4, 0);
        w(0x03, (16u << 4) | (16u << 4 << 16)), xyz((x + 16) << 4, (y + 16) << 4, 0);
    }
}

int bench(const std::string &scene, int frames) {
    bench_setup();
    std::vector<std::uint32_t> rgba;
    std::uint32_t wd = 0, ht = 0;
    for (int f = 0; f < frames; ++f) {
        if (scene == "clear") scene_clear();
        else if (scene == "clut") scene_clut(true);
        else if (scene == "clutp") scene_clut(false);
        else if (scene == "tri") scene_tri(true);
        else if (scene == "trip") scene_tri(false);
        else if (scene == "text") scene_text();
        else if (scene == "readout") gs::copy_frame(rgba, wd, ht);
        else return 2;
    }
    if (std::getenv("BENCH_SUM")) {
        std::uint64_t h = 1469598103934665603ull;
        for (std::uint32_t i = 0; i < gs::kMemorySize; ++i) h = (h ^ gs::memory()[i]) * 1099511628211ull;
        gs::display(rgba, wd, ht);
        for (std::uint32_t p : rgba) h = (h ^ p) * 1099511628211ull;
        std::printf("%s %016llx\n", scene.c_str(), static_cast<unsigned long long>(h));
    }
    return 0;
}

// ---- random draw lists ----
struct TexDesc {
    std::uint32_t tbp, tbw, psm, tw, th;
};
const TexDesc kTex[] = {
    {kT8, 4, gs::PSMT8, 8, 8}, {kT32, 2, gs::PSMCT32, 7, 7}, {kT32, 2, gs::PSMCT24, 7, 7}, {kT4, 1, gs::PSMT4, 5, 5},
    {340 * 32, 2, gs::PSMCT16, 7, 7}, {350 * 32, 2, gs::PSMCT16S, 7, 7}, {kT32, 2, gs::PSMT8H, 6, 6}, {kT8, 4, gs::PSMT8, 9, 4},
};

void random_state() {
    static const std::uint32_t fpsms[] = {gs::PSMCT32, gs::PSMCT32, gs::PSMCT24, gs::PSMCT16, gs::PSMCT16S, gs::PSMZ32};
    static const std::uint32_t zpsms[] = {0, 1, 2, 0xA, 5};
    const std::uint32_t fpsm = fpsms[pick(6)];
    const std::uint32_t fbw = pick(4) ? 10 : 1 + pick(12);
    const std::uint64_t fbmsk = pick(4) ? 0 : pick(2) ? 0xFF000000ull : rnd();
    w(0x4C, (pick(2) ? 0 : 40) | (std::uint64_t(fbw) << 16) | (std::uint64_t(fpsm) << 24) | (fbmsk << 32));
    w(0x4E, (kZbp + pick(3)) | (std::uint64_t(zpsms[pick(5)]) << 24) | (std::uint64_t(pick(4) == 0) << 32));
    std::uint64_t test = 0;
    if (pick(2)) test |= 1 | (pick(8) << 1) | (std::uint64_t(rnd() & 0xFF) << 4) | (std::uint64_t(pick(4)) << 12);
    if (pick(8) == 0) test |= (1ull << 14) | (std::uint64_t(pick(2)) << 15);
    if (pick(3)) test |= (1ull << 16) | (std::uint64_t(pick(8) ? 1 + pick(3) : 0) << 17);
    w(0x47, test);
    w(0x42, pick(3) ? (0 | (1u << 2) | (0u << 4) | (1u << 6)) : (pick(4) | (pick(4) << 2) | (pick(4) << 4) | (pick(4) << 6) | (std::uint64_t(rnd() & 0xFF) << 32)));
    w(0x49, pick(4) == 0), w(0x46, pick(4) != 0), w(0x4A, pick(5) == 0);
    w(0x22, pick(6) == 0 ? 2 + pick(2) : 0);
    const std::uint32_t sx0 = pick(4) ? 0 : pick(200), sy0 = pick(4) ? 0 : pick(200);
    const std::uint32_t sx1 = pick(4) ? 639 : sx0 + pick(700), sy1 = pick(4) ? 447 : sy0 + pick(500);
    w(0x40, sx0 | (std::uint64_t(sx1 & 0x7FF) << 16) | (std::uint64_t(sy0) << 32) | (std::uint64_t(sy1 & 0x7FF) << 48));
    w(0x18, pick(3) ? 0 : (std::uint64_t(rnd() & 0x3FF)) | (std::uint64_t(rnd() & 0x3FF) << 32));
    const TexDesc &t = kTex[pick(8)];
    const std::uint32_t tw = pick(3) ? t.tw : 2 + pick(9), th = pick(3) ? t.th : 2 + pick(9);
    const std::uint32_t cpsm = pick(3) ? 0 : pick(2) ? 2 : 0xA;
    w(0x06, std::uint64_t(t.tbp) | (std::uint64_t(t.tbw) << 14) | (std::uint64_t(t.psm) << 20) | (std::uint64_t(tw) << 26) | (std::uint64_t(th) << 30) |
                (std::uint64_t(pick(2)) << 34) | (std::uint64_t(pick(4)) << 35) | (std::uint64_t(t.psm == gs::PSMT4 ? kClut4 : kClut) << 37) |
                (std::uint64_t(cpsm) << 51) | (std::uint64_t(pick(16)) << 56) | (1ull << 61));
    w(0x14, pick(4) == 0 ? (1ull << 5) : 0);
    w(0x08, pick(2) ? 0 : pick(4) | (pick(4) << 2) | (std::uint64_t(rnd() & 0x3FF) << 4) | (std::uint64_t(rnd() & 0x3FF) << 14) |
                               (std::uint64_t(rnd() & 0x3FF) << 24) | (std::uint64_t(rnd() & 0x3FF) << 34));
    w(0x3B, (rnd() & 0xFF) | (std::uint64_t(pick(2)) << 15) | (std::uint64_t(rnd() & 0xFF) << 32));
    w(0x3D, rnd() & 0xFFFFFF);
}

void random_vertex(std::uint64_t xyoffset_x, std::uint64_t xyoffset_y) {
    const float q = pick(8) == 0 ? 0.0f : 0.25f + static_cast<float>(pick(1000)) / 400.0f;
    w(0x01, rnd() | (f2u(q) << 32));
    w(0x02, f2u(static_cast<float>(pick(3000)) / 1000.0f - 0.5f) | (f2u(static_cast<float>(pick(3000)) / 1000.0f - 0.5f) << 32));
    w(0x03, (rnd() & 0x3FFF) | ((rnd() & 0x3FFF) << 16));
    w(0x0A, std::uint64_t(rnd() & 0xFF) << 56);
    const std::uint32_t x = static_cast<std::uint32_t>(xyoffset_x + static_cast<std::uint32_t>(pick(760) * 16 - 60 * 16 + pick(16)));
    const std::uint32_t y = static_cast<std::uint32_t>(xyoffset_y + static_cast<std::uint32_t>(pick(560) * 16 - 60 * 16 + pick(16)));
    w(0x05, (x & 0xFFFF) | (std::uint64_t(y & 0xFFFF) << 16) | (std::uint64_t(pick(4) ? rnd() & 0xFFFFFF : rnd()) << 32));
}

// a small primitive: big ones would make the general path's run long
void random_small(std::uint32_t &x, std::uint32_t &y) {
    x = pick(600) * 16 + pick(16);
    y = pick(420) * 16 + pick(16);
}

void random_list(std::uint32_t seed, int prims) {
    g_seed = seed * 2654435761u + 1;
    for (int p = 0; p < prims; ++p) {
        if (p % 8 == 0) random_state();
        const std::uint32_t type = pick(10) == 0 ? pick(3) : 3 + pick(4);
        std::uint32_t prim = type | (pick(2) << 3) | (pick(3) ? 1u << 4 : 0) | (pick(12) == 0 ? 1u << 5 : 0) | (pick(2) << 6) | (pick(2) << 8);
        w(0x00, prim);
        const int verts = type == 6 ? 2 : type >= 3 ? 3 + static_cast<int>(pick(3)) : 1 + static_cast<int>(pick(3));
        const bool small = pick(4) != 0;
        std::uint32_t bx = 0, by = 0;
        random_small(bx, by);
        if (type == 3 && pick(4) == 0) {
            // a long sliver, whose weights stray past 0..1 and colours past 0..255
            const std::uint32_t y = pick(440) * 16;
            for (int i = 0; i < 3; ++i) {
                w(0x01, rnd() | (f2u(1.0f) << 32));
                w(0x03, (rnd() & 0x3FFF) | ((rnd() & 0x3FFF) << 16));
                w(0x0A, std::uint64_t(rnd() & 0xFF) << 56);
                const std::uint32_t x = i == 0 ? pick(16) : i == 1 ? 639 * 16 + pick(16) : 320 * 16 + pick(32);
                w(0x05, x | (std::uint64_t(y + (i == 2 ? 8 + pick(24) : pick(3))) << 16) | (std::uint64_t(rnd() & 0xFFFFFF) << 32));
            }
            continue;
        }
        for (int i = 0; i < verts; ++i) {
            if (small) {
                const float q = pick(8) == 0 ? 0.0f : 0.25f + static_cast<float>(pick(1000)) / 400.0f;
                w(0x01, rnd() | (f2u(q) << 32));
                w(0x02, f2u(static_cast<float>(pick(3000)) / 1000.0f - 0.5f) | (f2u(static_cast<float>(pick(3000)) / 1000.0f - 0.5f) << 32));
                w(0x03, (rnd() & 0x3FFF) | ((rnd() & 0x3FFF) << 16));
                w(0x0A, std::uint64_t(rnd() & 0xFF) << 56);
                const std::uint32_t x = bx + pick(40 * 16), y = by + pick(40 * 16);
                w(0x05, (x & 0xFFFF) | (std::uint64_t(y & 0xFFFF) << 16) | (std::uint64_t(pick(4) ? rnd() & 0xFFFFFF : rnd()) << 32));
            } else {
                random_vertex(0, 0);
            }
        }
    }
}

void fill_memory(std::uint32_t seed) {
    g_seed = seed | 1;
    std::uint8_t *m = gs::memory();
    for (std::uint32_t i = 0; i < gs::kMemorySize; i += 4) {
        const std::uint32_t v = rnd();
        std::memcpy(m + i, &v, 4);
    }
}

struct Result {
    std::vector<std::uint8_t> memory;
    std::vector<std::uint32_t> frames[4];
};

#ifndef GS_REF
void run(std::uint32_t seed, bool fast, Result &out) {
    gs::raster::set_fast(fast);
    gs::init();
    gs::reset();
    fill_memory(seed);
    g_seed = seed;
    {
        // the textures and CLUTs the states point at, over the random memory
        w(0x1A, 1);
        std::vector<std::uint8_t> t(256 * 256);
        for (auto &b : t) b = static_cast<std::uint8_t>(rnd());
        upload(kT8, 4, 0x13, 256, 256, t);
        std::vector<std::uint8_t> c(1024);
        for (auto &b : c) b = static_cast<std::uint8_t>(rnd());
        upload(kClut, 1, 0x00, 16, 16, c);
        upload(kClut4, 1, 0x00, 8, 2, std::vector<std::uint8_t>(c.begin(), c.begin() + 64));
    }
    random_list(seed, 300);
    out.memory.assign(gs::memory(), gs::memory() + gs::kMemorySize);
    static const std::uint32_t psms[4] = {gs::PSMCT32, gs::PSMCT24, gs::PSMCT16, gs::PSMCT16S};
    for (int i = 0; i < 4; ++i) {
        display_640x448(psms[i]);
        gs::write_privileged(0x0020, i == 3 ? 3 : 1); // the last one a field (FFMD): every line twice
        std::uint32_t wd = 0, ht = 0;
        gs::display(out.frames[i], wd, ht);
    }
}
#endif

#ifndef GS_REF
void compare(std::uint32_t seed) {
    Result a, b;
    run(seed, false, a);
    run(seed, true, b);
    std::size_t differ = 0, first = 0;
    for (std::size_t i = 0; i < a.memory.size(); ++i)
        if (a.memory[i] != b.memory[i] && !differ++) first = i;
    if (differ) {
        std::printf("FAIL seed %u: %zu bytes of GS memory differ, the first at 0x%06zX (general %02X, fast %02X)\n", seed, differ, first, a.memory[first],
                    b.memory[first]);
        ++g_failures;
    }
    for (int i = 0; i < 4; ++i)
        if (a.frames[i] != b.frames[i] || a.frames[i].empty()) {
            std::printf("FAIL seed %u: display %d differs (%zu and %zu pixels)\n", seed, i, a.frames[i].size(), b.frames[i].size());
            ++g_failures;
        }
}
#endif

}

#ifdef GS_STANDALONE // built from the GS's files alone (a bench of the unpatched GS)
namespace ps2 {
Options g_options;
std::uint64_t frame_count() { return 0; }
namespace hw { void intc_raise(std::uint32_t) {} }
}
#endif

int main(int argc, char **argv) {
    if (argc >= 3) return bench(argv[1], std::atoi(argv[2]));
#ifdef GS_REF
    return 2;
#else
    // the bench's lists, both ways
    for (const char *scene : {"clear", "clut", "clutp", "tri", "trip", "text"}) {
        std::vector<std::uint8_t> mem[2];
        for (int fast = 0; fast < 2; ++fast) {
            gs::raster::set_fast(fast != 0);
            bench(scene, 1);
            mem[fast].assign(gs::memory(), gs::memory() + gs::kMemorySize);
        }
        if (mem[0] != mem[1]) {
            std::printf("FAIL scene %s: GS memory differs\n", scene);
            ++g_failures;
        }
    }
    const int seeds = argc > 1 ? std::atoi(argv[1]) : 12;
    for (int s = 1; s <= seeds; ++s) compare(static_cast<std::uint32_t>(s));
    if (g_failures) return 1;
    std::printf("ok: 6 bench lists and %d random lists, GS memory and frames the same both ways\n", seeds);
    return 0;
#endif
}
