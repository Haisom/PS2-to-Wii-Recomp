#pragma once

// What the fast vector unit programs call (recomp/vufast_gen.cpp writes them; `vurecomp --fast`). A fast program does
// its arithmetic with the host's own single-precision floats instead of the console's bit-exact rules (vu_ops.hpp):
// no flush of denormals, no clamp of overflows, the host's rounding. It keeps what programs are written around: the
// flag and Q pipelines' timing, MAX/MINI on bit patterns, saturating float-to-integer conversion, a divide by zero
// that gives the largest number. For hosts where the exact arithmetic costs far more than the game's frame allows
// (the Wii).

#include "cpu.hpp"
#include "vu_ops.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace ps2::vufast {

#define PS2_VUF inline __attribute__((always_inline))

// What a program computes in. PS2_VU_DOUBLE: double precision, rounded to a float only where a number is stored. The
// console's own processor is no slower with it, and a translator of its code (Dolphin) is nearly twice as fast: it
// rounds the result of every single-precision operation by hand, and a double-precision one is one instruction of its
// host. The results then differ in their last bits from the other hosts' (as a fused multiply-add's already do).
#if defined(PS2_VU_DOUBLE)
using Real = double;
#else
using Real = float;
#endif
// (the second operand takes the first one's type: a float constant beside a Real)
template <class T> using Same = std::type_identity_t<T>;

PS2_VUF float from_bits(std::uint32_t x) {
    float f;
    std::memcpy(&f, &x, 4);
    return f;
}
PS2_VUF std::uint32_t to_bits(float f) {
    std::uint32_t x;
    std::memcpy(&x, &f, 4);
    return x;
}

// A double as the float it is, when it is one (a float that was loaded and not computed with: any bits at all, an
// integer's or a GIF tag's too), and cut to a float's bits when it is not. On PowerPC that is what storing a double
// register as a single does (no rounding, nothing changed); elsewhere the conversion, which keeps every float but a
// signalling NaN.
PS2_VUF float narrow(float v) { return v; }
PS2_VUF float narrow(double v) {
#if (defined(__PPC__) || defined(__powerpc__) || defined(__ppc__)) && !defined(__powerpc64__)
    float f;
    __asm__("stfs%U0%X0 %1,%0" : "=m"(f) : "d"(v));
    return f;
#else
    return static_cast<float>(v);
#endif
}
PS2_VUF std::uint32_t to_bits(double v) {
#if (defined(__PPC__) || defined(__powerpc__) || defined(__ppc__)) && !defined(__powerpc64__)
    std::uint32_t x;
    __asm__("stfs%U0%X0 %1,%0" : "=m"(x) : "d"(v));
    return x;
#else
    return to_bits(static_cast<float>(v));
#endif
}

// Data memory (cpu.hpp, vu_ld32: little-endian words, or the host's own with PS2_VU_MEM_NATIVE).
PS2_VUF float ldf(const std::uint8_t *p) { return vu_ldf(p); }
// stf: a register's lane as it is (see narrow). stfa: a number that was computed, rounded to a float.
PS2_VUF void stf(std::uint8_t *p, float v) { vu_stf(p, v); }
PS2_VUF void stf(std::uint8_t *p, double v) {
#if (defined(__PPC__) || defined(__powerpc__) || defined(__ppc__)) && !defined(__powerpc64__) && defined(PS2_VU_MEM_NATIVE)
    __asm__("stfs%U0%X0 %1,%0" : "=m"(*reinterpret_cast<VuFloat *>(p)) : "d"(v));
#else
    vu_stf(p, narrow(v));
#endif
}
PS2_VUF void stfa(std::uint8_t *p, float v) { vu_stf(p, v); }
PS2_VUF void stfa(std::uint8_t *p, double v) {
#if (defined(__PPC__) || defined(__powerpc__) || defined(__ppc__)) && !defined(__powerpc64__) && defined(PS2_VU_MEM_NATIVE)
    // (the rounding and the store written together: a translator of this code, Dolphin's, stores a float as it is
    // only when it saw it rounded in the same block; the compiler may round a branch earlier)
    __asm__("frsp 0,%1\n\tstfs%U0%X0 0,%0" : "=m"(*reinterpret_cast<VuFloat *>(p)) : "d"(v) : "fr0");
#else
    vu_stf(p, static_cast<float>(v));
#endif
}
// A program's registers as it starts and ends. VU0's are the unit's own floats; VU1's are, with PS2_VU_DOUBLE, the
// doubles kept between programs (vu_ops.hpp, g_wide1; register 32 is the accumulator).
PS2_VUF void enter0(Vu0Regs &) {}
PS2_VUF float in0(const Vu0Regs &r, unsigned reg, unsigned lane) { return reg == 32 ? r.acc.f[lane] : r.vf[reg].f[lane]; }
#if defined(PS2_VU_DOUBLE)
PS2_VUF void enter1(Vu0Regs &r) {
    if (!vu::g_wide1_on) [[unlikely]] vu::widen1(r);
}
PS2_VUF double in1(const Vu0Regs &, unsigned reg, unsigned lane) { return vu::g_wide1[reg][lane]; }
PS2_VUF void out1(Vu0Regs &, unsigned reg, unsigned lane, double v) { vu::g_wide1[reg][lane] = v; }
#else
PS2_VUF void enter1(Vu0Regs &) {}
PS2_VUF float in1(const Vu0Regs &r, unsigned reg, unsigned lane) { return in0(r, reg, lane); }
PS2_VUF void out1(Vu0Regs &r, unsigned reg, unsigned lane, float v) { (reg == 32 ? r.acc.f[lane] : r.vf[reg].f[lane]) = v; }
#endif
// (a register's lane back into the unit's registers, as it is)
PS2_VUF void put(float &to, float v) { to = v; }
PS2_VUF void put(float &to, double v) {
#if (defined(__PPC__) || defined(__powerpc__) || defined(__ppc__)) && !defined(__powerpc64__)
    __asm__("stfs%U0%X0 %1,%0" : "=m"(to) : "d"(v));
#else
    to = static_cast<float>(v);
#endif
}
template <class T> PS2_VUF void out0(Vu0Regs &r, unsigned reg, unsigned lane, T v) { put(reg == 32 ? r.acc.f[lane] : r.vf[reg].f[lane], v); }
PS2_VUF std::uint32_t ld16(const std::uint8_t *p) { return vu_ld16(p); }
PS2_VUF void st32(std::uint8_t *p, std::uint32_t v) { vu_st32(p, v); }
PS2_VUF std::uint32_t ldw(const std::uint8_t *p) { return vu_ld32(p); }

constexpr float kMax = 3.40282347e+38f;

// MAX and MINI order the bit patterns as sign and magnitude, so a register that holds an integer (a GIF tag built with
// LOI and MAXi) goes through unchanged. Two numbers the float compare can order give the same answer; the bit compare
// is only for what it cannot (a pattern with all exponent bits set).
//
// They are also where a fast program's overflows come back to the console's numbers. The console has no infinity and
// no NaN: an overflow is the largest number, and that times zero is zero. Here it is an infinity, and times zero the
// host's default NaN, whose sign differs between hosts (x86 makes it negative, PowerPC positive). Programs clamp what
// they compute (a light sum to 0..255) with MAX and MINI, so: an infinity that comes out of one is the largest number,
// and a default NaN that goes into one counts as the zero the console would have had. (Tekken 5's ground shadows:
// light vectors of the largest number, times a colour of zero.)
PS2_VUF bool default_nan(std::uint32_t bits) { return (bits & 0x7FFFFFFFu) == 0x7FC00000u; }
[[gnu::noinline]] inline float max_bits(float a, float b) {
    if (default_nan(to_bits(a))) a = 0.0f;
    if (default_nan(to_bits(b))) b = 0.0f;
    const std::int32_t x = static_cast<std::int32_t>(to_bits(a)), y = static_cast<std::int32_t>(to_bits(b));
    const std::int32_t kx = x < 0 ? static_cast<std::int32_t>(0x80000000u - static_cast<std::uint32_t>(x)) : x;
    const std::int32_t ky = y < 0 ? static_cast<std::int32_t>(0x80000000u - static_cast<std::uint32_t>(y)) : y;
    return kx >= ky ? a : b;
}
[[gnu::noinline]] inline float min_bits(float a, float b) {
    if (default_nan(to_bits(a))) a = 0.0f;
    if (default_nan(to_bits(b))) b = 0.0f;
    const std::int32_t x = static_cast<std::int32_t>(to_bits(a)), y = static_cast<std::int32_t>(to_bits(b));
    const std::int32_t kx = x < 0 ? static_cast<std::int32_t>(0x80000000u - static_cast<std::uint32_t>(x)) : x;
    const std::int32_t ky = y < 0 ? static_cast<std::int32_t>(0x80000000u - static_cast<std::uint32_t>(y)) : y;
    return kx <= ky ? a : b;
}
// (the long way: one of the two is not a number the float compare can order, or their difference overflowed)
[[gnu::noinline, gnu::cold]] inline float max_slow(float a, float b) {
    float r;
    if (a > b) r = a;
    else if (a <= b) r = b;
    else return max_bits(a, b);
    return r > kMax ? kMax : r;
}
[[gnu::noinline, gnu::cold]] inline float min_slow(float a, float b) {
    float r;
    if (a < b) r = a;
    else if (a >= b) r = b;
    else return min_bits(a, b);
    return r < -kMax ? -kMax : r;
}
// d >= 0 ? a : b. PowerPC has an instruction for it (no branch, no constants to load).
template <class T> PS2_VUF T select_ge0(T d, Same<T> a, Same<T> b) {
#if defined(__PPC__) || defined(__powerpc__) || defined(__ppc__)
    T r;
    __asm__("fsel %0,%1,%2,%3" : "=f"(r) : "f"(d), "f"(a), "f"(b));
    return r;
#else
    return d >= 0 ? a : b;
#endif
}
// Two ordinary numbers have an ordinary difference (d - d is zero), and its sign says which is the larger: three
// instructions and a select. Everything else goes the long way. (Of -0 and +0 the first operand's is kept.)
template <class T> PS2_VUF T vmax(T a, Same<T> b) {
    const T d = a - b;
    if (d - d != 0) [[unlikely]] return max_slow(narrow(a), narrow(b));
    return select_ge0(d, a, b);
}
template <class T> PS2_VUF T vmin(T a, Same<T> b) {
    const T d = a - b;
    if (d - d != 0) [[unlikely]] return min_slow(narrow(a), narrow(b));
    return select_ge0(d, b, a);
}

// FTOI: toward zero, saturating; the integer's bits stay in the float register. (A NaN gives the most negative
// integer, as PowerPC's and x86's conversions both do.) On PowerPC the conversion saturates by itself and leaves the
// integer in a float register: stored and read back as a float, two instructions, no compare.
template <class T> PS2_VUF float ftoi(T v, Same<T> scale) {
    const T s = v * scale;
#if (defined(__PPC__) || defined(__powerpc__) || defined(__ppc__)) && defined(__BIG_ENDIAN__)
    double d;
    __asm__("fctiwz %0,%1" : "=d"(d) : "f"(s));
    return *reinterpret_cast<const VuFloat *>(reinterpret_cast<const char *>(&d) + 4);
#else
    std::int32_t i;
    if (s >= 2147483648.0f) i = 0x7FFFFFFF;
    else if (s > -2147483648.0f) [[likely]] i = static_cast<std::int32_t>(s);
    else i = static_cast<std::int32_t>(0x80000000u);
    return from_bits(static_cast<std::uint32_t>(i));
#endif
}
// FTOI's integer itself, and FTOI straight into a word of the data memory: no way through a float register holding an
// integer's bits (stored again as a single that is a conversion with nothing to convert, which a translator of this
// code still does the long way).
template <class T> PS2_VUF std::uint32_t ftoi_word(T v, Same<T> scale) {
#if (defined(__PPC__) || defined(__powerpc__) || defined(__ppc__)) && defined(__BIG_ENDIAN__)
    typedef std::uint32_t __attribute__((__may_alias__)) Word;
    const T s = v * scale;
    double d;
    __asm__("fctiwz %0,%1" : "=d"(d) : "f"(s));
    return *reinterpret_cast<const Word *>(reinterpret_cast<const char *>(&d) + 4);
#else
    return to_bits(ftoi(v, scale));
#endif
}
// (FTOI's float, which carries the integer's bits, and the integer beside it)
template <class T> PS2_VUF float ftoi_both(T v, Same<T> scale, std::uint32_t &word) {
#if (defined(__PPC__) || defined(__powerpc__) || defined(__ppc__)) && defined(__BIG_ENDIAN__)
    typedef std::uint32_t __attribute__((__may_alias__)) Word;
    const T s = v * scale;
    double d;
    __asm__("fctiwz %0,%1" : "=d"(d) : "f"(s));
    word = *reinterpret_cast<const Word *>(reinterpret_cast<const char *>(&d) + 4);
    return *reinterpret_cast<const VuFloat *>(reinterpret_cast<const char *>(&d) + 4);
#else
    const float f = ftoi(v, scale);
    word = to_bits(f);
    return f;
#endif
}
// A register's lane into the data memory by what it holds (the fast generator's k<reg>: 0 bits as they are, 1 a number
// that was computed, 2 FTOI's integer, given as `word`).
template <class T> PS2_VUF void stk(std::uint8_t *p, T v, std::uint32_t kind, std::uint32_t word) {
    if (kind == 2) st32(p, word);
    else if (kind == 1) stfa(p, v);
    else stf(p, v);
}
template <class T> PS2_VUF void sti(std::uint8_t *p, T v, Same<T> scale) {
#if (defined(__PPC__) || defined(__powerpc__) || defined(__ppc__)) && defined(__BIG_ENDIAN__) && defined(PS2_VU_MEM_NATIVE) && !defined(__powerpc64__)
    typedef std::uint32_t __attribute__((__may_alias__)) Word;
    const T s = v * scale;
    double d;
    __asm__("fctiwz %0,%1" : "=d"(d) : "f"(s));
    __asm__("stfiwx %1,%y0" : "=Z"(*reinterpret_cast<Word *>(p)) : "d"(d));
#else
    vu_st32(p, ftoi_word(v, scale));
#endif
}
PS2_VUF float itof(float bits, float scale) { return static_cast<float>(static_cast<std::int32_t>(to_bits(bits))) * scale; }
PS2_VUF double itof(double bits, float scale) { return static_cast<double>(static_cast<std::int32_t>(to_bits(bits))) * scale; }

// The MAC flags of one lane: zero (a zero or a denormal) and sign.
PS2_VUF float magnitude(float v) { return __builtin_fabsf(v); }
PS2_VUF double magnitude(double v) { return __builtin_fabs(v); }
// The MAC flags of one lane: zero (a zero or a denormal) and sign (below zero). From the number's bits with integer
// arithmetic: a comparison of floats made a 0 or 1 is a move out of the condition register on PowerPC, which a
// translator of its code pays dearly for (Dolphin: a call for each, 1.3 ms a frame of Tekken 5 in all).
// (hidden: a difference whose sign bit is taken is a comparison to the compiler, and it makes it one again)
PS2_VUF std::uint32_t hidden(std::uint32_t v) {
    __asm__("" : "+r"(v));
    return v;
}
PS2_VUF std::uint32_t zero_of(std::uint32_t bits) { return hidden(((bits & 0x7FFFFFFFu) >> 23) - 1u) >> 31; }
PS2_VUF std::uint32_t negative_of(std::uint32_t bits) {
    const std::uint32_t mag = bits & 0x7FFFFFFFu;
    // (the sign bit, of a number that is neither a zero nor a NaN: what `v < 0` says)
    return (bits >> 31) & ~(hidden((mag - 1u) | (0x7F800000u - mag)) >> 31);
}
// (a double's sign and exponent: its upper word)
PS2_VUF std::uint32_t upper_word(double v) {
    std::uint64_t b;
    std::memcpy(&b, &v, 8);
    return static_cast<std::uint32_t>(b >> 32);
}
PS2_VUF std::uint32_t zero_flag(float v) { return zero_of(to_bits(v)); }
PS2_VUF std::uint32_t negative_flag(float v) { return negative_of(to_bits(v)); }
// (below the smallest ordinary float, 2^-126: an exponent below 1023 - 126)
PS2_VUF std::uint32_t zero_flag(double v) { return hidden(((upper_word(v) >> 20) & 0x7FFu) - 897u) >> 31; }
PS2_VUF std::uint32_t negative_flag(double v) {
    const std::uint32_t hi = upper_word(v), mag = hi & 0x7FFFFFFFu;
    return (hi >> 31) & ~(hidden((mag - 0x00100000u) | (0x7FF00000u - mag)) >> 31);
}
PS2_VUF bool zero(float v) { return zero_of(to_bits(v)) != 0; }
PS2_VUF bool negative(float v) { return negative_of(to_bits(v)) != 0; }
PS2_VUF bool zero(double v) { return magnitude(v) < 1.17549435e-38f; }
PS2_VUF bool negative(double v) { return v < 0; }
// CLIP's six bits for x, y and z against w's size (+x, -x, +y, -y, +z, -z): a lane is outside when its size is the
// larger one, on the side its sign says.
PS2_VUF std::uint32_t clip_lane(std::uint32_t bits, std::uint32_t w) { return (hidden(w - (bits & 0x7FFFFFFFu)) >> 31) << (bits >> 31); }
PS2_VUF std::uint32_t clip_bits(float x, float y, float z, float w) {
    // (the size of w, or for a NaN the largest there is: nothing is larger than a NaN)
    const std::uint32_t size = to_bits(w) & 0x7FFFFFFFu, most = size | (0u - (hidden(0x7F800000u - size) >> 31));
    return clip_lane(to_bits(x), most & 0x7FFFFFFFu) | (clip_lane(to_bits(y), most & 0x7FFFFFFFu) << 2) | (clip_lane(to_bits(z), most & 0x7FFFFFFFu) << 4);
}

PS2_VUF std::uint32_t clip_lane(double x, double w) { return (upper_word(magnitude(w) - magnitude(x)) >> 31) << (upper_word(x) >> 31); }
PS2_VUF std::uint32_t clip_bits(double x, double y, double z, double w) { return clip_lane(x, w) | (clip_lane(y, w) << 2) | (clip_lane(z, w) << 4); }

template <class T> PS2_VUF T div(T n, Same<T> d) {
    if (d == 0) [[unlikely]] return __builtin_signbit(n) != __builtin_signbit(d) ? -kMax : kMax;
    return n / d;
}

// 1 / sqrt(x) for x > 0. Broadway has no square root instruction: the reciprocal square root estimate and two
// Newton steps (about a dozen instructions) instead of the C library's loop.
template <class T> PS2_VUF T rsqrt_positive(T x) {
#if defined(__wii__)  // (not the ppc-be check build: it gives the same bits as x86, to compare)
    double e;
    const double d = x;
    __asm__("frsqrte %0, %1" : "=f"(e) : "f"(d));
    e = 0.5 * e * (3.0 - d * e * e);
    e = 0.5 * e * (3.0 - d * e * e);
    return static_cast<T>(e);
#else
    return 1 / std::sqrt(x);
#endif
}
template <class T> PS2_VUF T sqrt_abs(T x) {
    x = magnitude(x);
    if (x == 0) return 0;
    return x * rsqrt_positive(x);
}
template <class T> PS2_VUF T rsqrt(T n, Same<T> d) {
    d = magnitude(d);
    if (d == 0) [[unlikely]] return __builtin_signbit(n) ? -kMax : kMax;
    return n * rsqrt_positive(d);
}
template <class T> PS2_VUF T recip(T x) {
    if (x == 0) [[unlikely]] return __builtin_signbit(x) ? -kMax : kMax;
    return 1 / x;
}
// The elementary functions' other instructions with the host's library, not the console's polynomials (ps2/vu_ops.hpp
// has those, bit for bit): EATANxy, EATANxz and EATAN take atan(y / x) as the console forms it, pi/4 + atan((y - x) /
// (y + x)); EEXP is exp(-x).
template <class T> PS2_VUF T eatan2(T y, Same<T> x) {
    const T den = y + x;
    if (den == 0) [[unlikely]] return T(0.785398163397448);
    return T(0.785398163397448) + T(std::atan(static_cast<double>((y - x) / den)));
}
template <class T> PS2_VUF T esin(T x) { return T(std::sin(static_cast<double>(x))); }
template <class T> PS2_VUF T eexp(T x) { return T(std::exp(-static_cast<double>(x))); }

}  // namespace ps2::vufast
