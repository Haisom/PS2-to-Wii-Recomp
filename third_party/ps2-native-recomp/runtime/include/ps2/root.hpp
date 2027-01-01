#pragma once

// Square roots, correctly rounded, for a processor without an instruction for them. The Wii's library finds a root a bit at
// a time: some 290 instructions for a float, 1,100 for a double. Here: frsqrte's estimate of 1/sqrt(x), Newton's steps
// in double with fused multiply-adds, one of Markstein's, then a test that is exact and accepts only the correctly
// rounded root. What it refuses, and what lies outside its range, goes to the library: the result is the library's, bit
// for bit, for every input. From xi-on-anything's fastsqrt.h. Elsewhere these are std::sqrt.
//
// The double's is rounded as the processor is told to, to nearest or (in a compiled vector program) toward zero; the float's
// is for code that runs in the rounding to nearest.

#include <bit>
#include <cmath>
#include <cstdint>

namespace ps2 {

#if defined(__powerpc__) || defined(__PPC__)
namespace roots {
#if defined(PS2_ROOT_ESTIMATE)
inline double estimate(double x) { return PS2_ROOT_ESTIMATE(x); }  // (a test's, as coarse as the architecture allows)
#else
inline double estimate(double x) {
    double y;
    __asm__("frsqrte %0,%1" : "=f"(y) : "f"(x));
    return y;
}
#endif
inline unsigned rounding() {  // 0: to nearest, 1: toward zero, 2 and 3: up and down
    double state;
    __asm__ volatile("mffs %0" : "=f"(state));
    return static_cast<unsigned>(std::bit_cast<std::uint64_t>(state)) & 3u;
}
// c - a b in one rounding: its sign is exact
inline double less(double a, double b, double c) {
    double r;
    __asm__("fnmsub %0,%1,%2,%3" : "=f"(r) : "f"(a), "f"(b), "f"(c));
    return r;
}
// sqrt(x) from g ~ sqrt(x) and h ~ 1 / (2 sqrt(x)), each step squaring the error
template <int kSteps>
inline double refined(double x) {
    const double y = estimate(x);
    double g = x * y, h = 0.5 * y;
    for (int i = 0; i < kSteps; ++i) {
        const double r = less(g, h, 0.5);
        g = __builtin_fma(g, r, g);
        h = __builtin_fma(h, r, h);
    }
    return __builtin_fma(less(g, g, x), h, g);
}
}

inline float root(float value) {
    const auto bits = std::bit_cast<std::uint32_t>(value);
    if (bits - 0x00800000u < 0x7F000000u) {  // (a normal number above zero)
        const double x = value;
        const float r = static_cast<float>(roots::refined<2>(x));
        // half a unit in the root's last place: a float beside it, so both squares are exact, and x is never one of them
        const double half = std::bit_cast<float>(static_cast<std::uint32_t>(((static_cast<std::int32_t>(bits >> 23) - 127) >> 1) + 103) << 23);
        const double above = r + half, below = r - half;
        if (x < above * above && x > below * below) [[likely]] return r;
    }
    return std::sqrt(value);
}

inline double root(double x) {
    if (x >= 0x1p-900 && x <= 0x1.fffffffffffffp1023) {
        const double r = roots::refined<3>(x);
        const auto exponent = static_cast<std::int32_t>(std::bit_cast<std::uint64_t>(x) >> 52);
        const double unit = std::bit_cast<double>(static_cast<std::uint64_t>(((exponent - 1023) >> 1) + 971) << 52);
        if (roots::less(r, r + unit, x) <= 0 && roots::less(r, r - unit, x) > 0) [[likely]] {
            const unsigned way = roots::rounding();
            if (way == 0) return r;
            if (way == 1) return roots::less(r, r, x) < 0 ? r - unit : r;
        }
    }
    return std::sqrt(x);
}
#else
inline float root(float x) { return std::sqrt(x); }
inline double root(double x) { return std::sqrt(x); }
#endif

}
