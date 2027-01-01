// ps2/root.hpp: the square roots of the exact arithmetic, against whole numbers: a root is right when its square and its
// neighbours' say so, whatever the library gives. On PowerPC the real thing runs (the estimate instruction, the fused
// multiply-adds), here the host's instruction. Built a second time with an estimate as poor as the architecture allows.
#include <cmath>
#if defined(PS2_COARSE_ESTIMATE)
static double coarse(double x) { return 1.03125 / std::sqrt(x); }
#define PS2_ROOT_ESTIMATE coarse
#endif
#include "ps2/root.hpp"

#include <bit>
#include <cfenv>
#include <cstdint>
#include <cstdio>
#include <initializer_list>

namespace {

int g_failures = 0;
std::uint64_t g_state = 0x9E3779B97F4A7C15ull;
std::uint64_t draw() {
    g_state ^= g_state << 13;
    g_state ^= g_state >> 7;
    g_state ^= g_state << 17;
    return g_state;
}

void wrong(const char *what, std::uint64_t in, std::uint64_t got, std::uint64_t want) {
    if (g_failures++ < 5) std::printf("FAIL: %s of %016llX: %016llX, not %016llX\n", what, static_cast<unsigned long long>(in), static_cast<unsigned long long>(got), static_cast<unsigned long long>(want));
}

// The root of m * 2^shift to `bits` digits by long division's way, a digit of two bits at a time: rounded to nearest, or cut
// (a root never lies halfway).
std::uint64_t digits(std::uint64_t m, int shift, int bits, bool nearest) {
    std::uint64_t root = 0, rest = 0;
    const int width = 64 + shift;  // (even)
    for (int at = width - 2, made = 0; made < bits; at -= 2) {
        const int low = at - shift;
        const std::uint64_t two = low >= 0 ? (m >> low) & 3u : low == -1 ? (m & 1u) << 1 : 0u;
        rest = rest << 2 | two;
        const std::uint64_t trial = root << 2 | 1u;
        root <<= 1;
        if (rest >= trial) {
            rest -= trial;
            root |= 1u;
        }
        if (root) ++made;
    }
    return nearest && rest > root ? root + 1 : root;
}

std::uint64_t want_double(std::uint64_t bits, bool nearest) {
    const int e = static_cast<int>(bits >> 52) - 1023;
    std::uint64_t m = (bits & 0xFFFFFFFFFFFFFull) | 1ull << 52;
    if (e & 1) m <<= 1;
    std::uint64_t r = digits(m, 60, 53, nearest);
    int re = e >> 1;
    if (r >> 53) r >>= 1, ++re;
    return static_cast<std::uint64_t>(re + 1023) << 52 | (r & 0xFFFFFFFFFFFFFull);
}
std::uint32_t want_float(std::uint32_t bits) {
    const int e = static_cast<int>(bits >> 23) - 127;
    std::uint64_t m = (bits & 0x7FFFFFu) | 0x800000u;
    if (e & 1) m <<= 1;
    std::uint64_t r = digits(m << 1, 60, 24, true);  // (23 places after the point made an even 24)
    int re = e >> 1;
    if (r >> 24) r >>= 1, ++re;
    return static_cast<std::uint32_t>(re + 127) << 23 | (static_cast<std::uint32_t>(r) & 0x7FFFFFu);
}

void a_double(std::uint64_t bits) {
    const double x = std::bit_cast<double>(bits);
    for (const bool nearest : {true, false}) {
        std::fesetround(nearest ? FE_TONEAREST : FE_TOWARDZERO);
        volatile double in = x;
        const auto got = std::bit_cast<std::uint64_t>(ps2::root(in));
        std::fesetround(FE_TONEAREST);
        if (const std::uint64_t want = want_double(bits, nearest); got != want) wrong(nearest ? "the root" : "the root toward zero", bits, got, want);
    }
}
void a_float(std::uint32_t bits) {
    const auto got = std::bit_cast<std::uint32_t>(ps2::root(std::bit_cast<float>(bits)));
    if (const std::uint32_t want = want_float(bits); got != want) wrong("the float's root", bits, got, want);
}

}

int main() {
    for (int i = 0; i < 400000; ++i) {
        const std::uint64_t at = draw();
        a_double((at & 0xFFFFFFFFFFFFFull) | (1 + draw() % 2046) << 52);
        a_double((at & 0xFFFFFFFFFFFFFull) | (0x3FE + (at >> 60) % 4) << 52);
        // the squares of short numbers and what lies beside them: roots that are exact, or as near to a tie as they come
        const double side = static_cast<double>((at >> 38) | 1u << 25);
        for (int d = -2; d <= 2; ++d) a_double(std::bit_cast<std::uint64_t>(side * side) + static_cast<std::uint64_t>(d));
    }
    for (std::uint64_t bits = 0x00800000u; bits < 0x7F800000u; bits += 1021) a_float(static_cast<std::uint32_t>(bits));
    for (std::uint32_t bits = 0x3F800000u; bits < 0x40800000u; bits += 7) a_float(bits);
    for (const std::uint64_t special : {0ull, 1ull << 63, 0x7FF0000000000000ull, 1ull, 0x000FFFFFFFFFFFFFull})
        if (const double x = std::bit_cast<double>(special); std::bit_cast<std::uint64_t>(ps2::root(x)) != std::bit_cast<std::uint64_t>(std::sqrt(x))) wrong("a special", special, 0, 0);
    if (!std::isnan(ps2::root(-1.0)) || !std::isnan(ps2::root(-1.0f))) wrong("a negative", 0, 0, 0);
    std::printf("exact_roots: %d failures\n", g_failures);
    return g_failures != 0;
}
