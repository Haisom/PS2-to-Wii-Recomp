// The cover a run makes of the translation (ps2/unit_memory.hpp, PS2_AT): which stretches of straight code began.
// A build with -DPS2_COVER marks a bit for each; the tables are written, one line a stretch, as the program ends
// (PS2_COVER_OUT, "cover.txt" when the variable is not set). The lines of several runs are joined with sort -u and
// given to eerecomp --cover.
// A second bit says that a load or store went beyond main memory and the scratchpad while the stretch was the one
// running (memory.cpp's slow functions call far()): its line ends in " F". eerecomp --far reads those lines: the
// loads and stores of every other stretch may go without the test of their address where the host maps the guest's
// memory so (PS2_RAM_UNCHECKED, ps2/unit_memory.hpp).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>

namespace ps2 {

// (PS2_COLD_BLOCKS: what a stretch no run began calls; told to the compiler as never called, it does nothing)
void cold_block() noexcept {}

namespace cover {

std::uint8_t *g_at = nullptr;  // the running stretch's byte and bit (PS2_AT)
std::uint8_t g_bit = 0;

namespace {
constexpr std::size_t kBytes = 0x04000000u / 32u;  // a bit an instruction of 64 MB of addresses; the far bits behind

std::map<std::string, std::unique_ptr<std::uint8_t[]>> &tables() {
    static std::map<std::string, std::unique_ptr<std::uint8_t[]>> t;
    return t;
}

void write() {
    const char *const path = std::getenv("PS2_COVER_OUT");
    std::FILE *const f = std::fopen(path && *path ? path : "cover.txt", "w");
    if (!f) return;
    std::size_t n = 0;
    for (const auto &[image, bits] : tables())
        for (std::size_t k = 0; k < kBytes * 8u; ++k)
            if (bits[k >> 3] >> (k & 7u) & 1u) {
                std::fprintf(f, "%s %08zx%s\n", image.c_str(), k * 4u, (bits[kBytes + (k >> 3)] >> (k & 7u) & 1u) ? " F" : "");
                ++n;
            }
    std::fclose(f);
    std::fprintf(stderr, "[cover] %zu stretches of %zu images\n", n, tables().size());
}
}

std::uint8_t *table(const char *image) {
    auto &t = tables();
    if (t.empty()) std::atexit(write);
    auto &bits = t[image];
    if (!bits) bits = std::make_unique<std::uint8_t[]>(2 * kBytes);
    return bits.get();
}

void far() {
    if (g_at) g_at[kBytes] |= g_bit;
}

}
}
