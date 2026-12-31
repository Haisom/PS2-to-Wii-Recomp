#pragma once

#include "cpu.hpp"
#include "fpu.hpp"

#include <cstdint>

namespace ps2::vu {

inline bool lane(unsigned dest, int i) { return dest & (8u >> i); }

template <typename F>
inline void apply(Vu0Regs &v, unsigned dest, unsigned fd, F f) {
    Reg128 r = v.vf[fd];
    for (int i = 0; i < 4; ++i)
        if (lane(dest, i)) r.w[i] = f(i);
    if (fd) v.vf[fd] = r;
}

inline void macro_flags(Vu0Regs &v, const Reg128 &r, unsigned dest) {
    std::uint32_t mac = 0;
    for (int i = 0; i < 4; ++i) {
        if (!lane(dest, i)) continue;
        const std::uint32_t bit = 3u - static_cast<std::uint32_t>(i);
        const std::uint32_t x = r.w[i];
        if (!(x & 0x7F800000u)) mac |= 1u << bit;
        if (x & 0x80000000u) mac |= 1u << (bit + 4);
        if ((x & 0x7FFFFFFFu) == 0x7FFFFFFFu) mac |= 1u << (bit + 12);
    }
    v.mac = mac;
    std::uint32_t status = v.status & 0xFF0u;
    if (mac & 0x000Fu) status |= 0x1u;
    if (mac & 0x00F0u) status |= 0x2u;
    if (mac & 0xF000u) status |= 0x8u;
    status |= (status & 0xFu) << 6;
    v.status = (status & ~0x30u) | (v.status & 0x30u);
}

template <typename F>
inline void arith(Vu0Regs &v, unsigned dest, unsigned fd, F f) {
    Reg128 r = v.vf[fd];
    for (int i = 0; i < 4; ++i)
        if (lane(dest, i)) r.w[i] = f(i);
    macro_flags(v, r, dest);
    if (fd) v.vf[fd] = r;
}

template <typename F>
inline void arith_acc(Vu0Regs &v, unsigned dest, F f) {
    Reg128 r = v.acc;
    for (int i = 0; i < 4; ++i)
        if (lane(dest, i)) r.w[i] = f(i);
    macro_flags(v, r, dest);
    v.acc = r;
}

inline void add(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, [&](int i) { return fp::add(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void addbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, [&](int i) { return fp::add(v.vf[fs].w[i], t); });
}
inline void sub(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, [&](int i) { return fp::sub(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void subbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, [&](int i) { return fp::sub(v.vf[fs].w[i], t); });
}
inline void mul(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, [&](int i) { return fp::mul(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void mulbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, [&](int i) { return fp::mul(v.vf[fs].w[i], t); });
}
inline void madd(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, [&](int i) { return fp::add(v.acc.w[i], fp::mul(v.vf[fs].w[i], v.vf[ft].w[i])); });
}
inline void maddbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, [&](int i) { return fp::add(v.acc.w[i], fp::mul(v.vf[fs].w[i], t)); });
}
inline void msub(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    arith(v, dest, fd, [&](int i) { return fp::sub(v.acc.w[i], fp::mul(v.vf[fs].w[i], v.vf[ft].w[i])); });
}
inline void msubbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    arith(v, dest, fd, [&](int i) { return fp::sub(v.acc.w[i], fp::mul(v.vf[fs].w[i], t)); });
}
inline void max(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    apply(v, dest, fd, [&](int i) { return fp::vu_max(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void maxbc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    apply(v, dest, fd, [&](int i) { return fp::vu_max(v.vf[fs].w[i], t); });
}
inline void mini(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    apply(v, dest, fd, [&](int i) { return fp::vu_min(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void minibc(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t t) {
    apply(v, dest, fd, [&](int i) { return fp::vu_min(v.vf[fs].w[i], t); });
}

inline void adda(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, [&](int i) { return fp::add(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void addabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, [&](int i) { return fp::add(v.vf[fs].w[i], t); });
}
inline void suba(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, [&](int i) { return fp::sub(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void subabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, [&](int i) { return fp::sub(v.vf[fs].w[i], t); });
}
inline void mula(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, [&](int i) { return fp::mul(v.vf[fs].w[i], v.vf[ft].w[i]); });
}
inline void mulabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, [&](int i) { return fp::mul(v.vf[fs].w[i], t); });
}
inline void madda(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, [&](int i) { return fp::add(v.acc.w[i], fp::mul(v.vf[fs].w[i], v.vf[ft].w[i])); });
}
inline void maddabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, [&](int i) { return fp::add(v.acc.w[i], fp::mul(v.vf[fs].w[i], t)); });
}
inline void msuba(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) {
    arith_acc(v, dest, [&](int i) { return fp::sub(v.acc.w[i], fp::mul(v.vf[fs].w[i], v.vf[ft].w[i])); });
}
inline void msubabc(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t t) {
    arith_acc(v, dest, [&](int i) { return fp::sub(v.acc.w[i], fp::mul(v.vf[fs].w[i], t)); });
}

inline void opmula(Vu0Regs &v, unsigned fs, unsigned ft) {
    const Reg128 s = v.vf[fs], t = v.vf[ft];
    v.acc.w[0] = fp::mul(s.w[1], t.w[2]);
    v.acc.w[1] = fp::mul(s.w[2], t.w[0]);
    v.acc.w[2] = fp::mul(s.w[0], t.w[1]);
    macro_flags(v, v.acc, 14u);
}

inline void opmsub(Vu0Regs &v, unsigned fd, unsigned fs, unsigned ft) {
    const Reg128 s = v.vf[fs], t = v.vf[ft];
    Reg128 r = v.vf[fd];
    r.w[0] = fp::sub(v.acc.w[0], fp::mul(s.w[1], t.w[2]));
    r.w[1] = fp::sub(v.acc.w[1], fp::mul(s.w[2], t.w[0]));
    r.w[2] = fp::sub(v.acc.w[2], fp::mul(s.w[0], t.w[1]));
    macro_flags(v, r, 14u);
    if (fd) v.vf[fd] = r;
}

inline void abs(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) {
    apply(v, dest, ft, [&](int i) { return v.vf[fs].w[i] & fp::kAbs; });
}
inline void move(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) {
    apply(v, dest, ft, [&](int i) { return v.vf[fs].w[i]; });
}
inline void mr32(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) {
    const Reg128 s = v.vf[fs];
    apply(v, dest, ft, [&](int i) { return s.w[(i + 1) & 3]; });
}
inline void ftoi(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs, int fraction) {
    apply(v, dest, ft, [&](int i) { return fp::to_fixed(v.vf[fs].w[i], fraction); });
}
inline void itof(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs, int fraction) {
    apply(v, dest, ft, [&](int i) { return fp::from_fixed(v.vf[fs].sw[i], fraction); });
}

inline void clip(Vu0Regs &v, unsigned fs, unsigned ft) {
    const std::int32_t w = fp::key(v.vf[ft].w[3] & fp::kAbs);
    std::uint32_t flags = 0;
    for (int i = 0; i < 3; ++i) {
        const std::int32_t x = fp::key(v.vf[fs].w[i]);
        if (x > w) flags |= 1u << (i * 2);
        if (x < -w) flags |= 2u << (i * 2);
    }
    v.clip = ((v.clip << 6) | flags) & 0xFFFFFFu;
}

inline void div(Vu0Regs &v, std::uint32_t s, std::uint32_t t) {
    const fp::Result r = fp::div(s, t);
    v.q = r.value;
    v.status = (v.status & ~0x30u) | (r.invalid ? 0x20u : 0u);
}
inline void sqrt(Vu0Regs &v, std::uint32_t t) { v.q = fp::sqrt(t); }
inline void rsqrt(Vu0Regs &v, std::uint32_t s, std::uint32_t t) {
    const fp::Result r = fp::rsqrt(s, t);
    v.q = r.value;
    v.status = (v.status & ~0x30u) | (r.invalid ? 0x20u : 0u);
}

inline void mfir(Vu0Regs &v, unsigned dest, unsigned ft, unsigned is) {
    const std::uint32_t value = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(v.vi[is])));
    apply(v, dest, ft, [&](int) { return value; });
}

inline void set_vi(Vu0Regs &v, unsigned index, std::uint32_t value) {
    if (index) v.vi[index] = static_cast<std::uint16_t>(value);
}

inline std::uint32_t rand_next(std::uint32_t r) {
    const std::uint32_t bit = ((r >> 4) ^ (r >> 22)) & 1u;
    return ((r << 1) | bit) & 0x7FFFFFu;
}

// ---------------------------------------------------------------------------------------------------------------------
// The same instructions on four lanes at once, for the code the recompiler writes (recomp/codegen.cpp). Every function
// named <old name>4 leaves the registers, the flags and the sticky bits exactly as the helper above of the old name
// does; the helpers above stay, because the interpreter and code translated earlier call them.
//
// How the numbers are made: fp::add and fp::mul are the console's arithmetic done bit by bit. Here the PC's own float
// unit does the work and the difference is put right afterwards:
//   - a multiply is done in double precision, where the product of two floats is exact, and cut to 24 bits;
//   - an add first cuts the smaller operand at the guard bit of the larger one (the console keeps one bit below the
//     last place and drops the rest before it adds, which is what makes its subtractions differ from a PC's), adds,
//     and takes one step back when the PC rounded the sum away from zero (the rest of the sum tells: it is exact);
//   - denormals go in and come out as zeros with their sign.
// A PC float has no numbers with an exponent of 255, which are ordinary numbers on the console. A lane that meets one
// (as an operand, as a result, or the one product that cannot be told from an underflow) is marked, and an instruction
// with a marked lane it writes is handed to the old helper as a whole. So the fast path never sees an overflow, and
// its flags are only "zero" and "sign".
//
// The template argument says whether the MAC register and the low four status bits are wanted. The recompiler passes
// 0 when the next thing that touches them, on the straight line after the instruction, is another instruction that
// sets them (recomp::vu0_flags_dead). The sticky status bits are kept either way.
#ifndef PS2_VU_SCALAR
// (PS2_FAST_FP too: the four-lane forms do the console's exact arithmetic, the lane-by-lane ones what fpu.hpp is built for)
#if (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__) || defined(PS2_FAST_FP)
#define PS2_VU_SCALAR 1
#else
#define PS2_VU_SCALAR 0
#endif
#endif
#if !PS2_VU_SCALAR

#if defined(__clang__) || defined(__GNUC__)
#define PS2_VU4 inline __attribute__((always_inline))
#else
#define PS2_VU4 inline
#endif
// The way out to the old helper (a lane with an exponent of 255, or the one product on the edge of underflow) is rare
// and stays a call, so the code around an instruction holds the fast path only.
#if defined(__clang__) || defined(__GNUC__)
#define PS2_VU4_COLD __attribute__((noinline, cold))
#else
#define PS2_VU4_COLD
#endif

namespace v4 {

using f64x4 = double __attribute__((vector_size(32)));
using u64x4 = std::uint64_t __attribute__((vector_size(32)));

// Lane x is bit 0 of tops() and bit 3 of a flag nibble and of `dest`, hence the table that turns four bits around.
inline constexpr std::uint8_t kRev[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
#define PS2_VU4_ROW(d) {(d) & 8u ? ~0u : 0u, (d) & 4u ? ~0u : 0u, (d) & 2u ? ~0u : 0u, (d) & 1u ? ~0u : 0u}
alignas(16) inline constexpr std::uint32_t kLanes[16][4] = {
    PS2_VU4_ROW(0u), PS2_VU4_ROW(1u), PS2_VU4_ROW(2u), PS2_VU4_ROW(3u), PS2_VU4_ROW(4u), PS2_VU4_ROW(5u), PS2_VU4_ROW(6u), PS2_VU4_ROW(7u),
    PS2_VU4_ROW(8u), PS2_VU4_ROW(9u), PS2_VU4_ROW(10u), PS2_VU4_ROW(11u), PS2_VU4_ROW(12u), PS2_VU4_ROW(13u), PS2_VU4_ROW(14u), PS2_VU4_ROW(15u),
};
#undef PS2_VU4_ROW

PS2_VU4 u32x4 splat(std::uint32_t x) { return u32x4{x, x, x, x}; }
PS2_VU4 u32x4 lanes(unsigned dest) {
    u32x4 m;
    __builtin_memcpy(&m, kLanes[dest & 15u], 16);
    return m;
}

// The top bit of every lane, x in bit 0.
PS2_VU4 unsigned tops(u32x4 m) {
#if defined(__SSE2__) && (defined(__x86_64__) || defined(__i386__))
    return static_cast<unsigned>(__builtin_ia32_movmskps((f32x4)m));
#else
    return vec_or((m >> 31) << u32x4{0u, 1u, 2u, 3u});
#endif
}

// fp::flush: a denormal is a zero with its sign.
PS2_VU4 u32x4 flush(u32x4 x) { return x & ((u32x4)((x & 0x7F800000u) != 0u) | 0x80000000u); }

// fp::add of two operands that went through flush().
PS2_VU4 u32x4 add_flushed(u32x4 a, u32x4 b, u32x4 &bad) {
    const u32x4 swap = (u32x4)((s32x4)(b & 0x7FFFFFFFu) > (s32x4)(a & 0x7FFFFFFFu));
    const u32x4 x = (a ^ b) & swap;
    const u32x4 big = a ^ x;
    u32x4 small = b ^ x;
    // fp::add shifts the smaller significand right by the difference of the exponents and keeps one bit below the last
    // place of the larger: of `small` the bits from 2^(difference - 1) up stay, and nothing from a difference of 25.
    const u32x4 diff = ((big >> 23) - (small >> 23)) & 0xFFu;
#if defined(__AVX2__)
    // With AVX2 every lane shifts by its own count, and a count of 32 or more gives 0: ~0 << diff is -(2^diff), the same
    // mask as below without its way through a float.
    const s32x4 cut = (s32x4)__builtin_ia32_psllv4si((s32x4)splat(~0u), (s32x4)diff);
    small &= (u32x4)(cut >> 1) & (u32x4)((s32x4)diff < 25);
#else
    const s32x4 d = (s32x4)vec_min((s16x8)diff, (s16x8)splat(25u));
    const u32x4 pow2 = (u32x4)__builtin_convertvector((f32x4)(((u32x4)d + 127u) << 23), s32x4);
    small &= (u32x4)((s32x4)(0u - pow2) >> 1) & (u32x4)(d < 25);
#endif
    // What is left adds without losing anything but the PC's own rounding. `rest` is that sum's error, exact because
    // `big` is the larger operand: when it is not zero and points the other way than the sum, the sum was rounded away
    // from zero and the float one step below is the cut-off one.
    const f32x4 fb = (f32x4)big, fs = (f32x4)small;
    const f32x4 sum = fb + fs;
    const f32x4 rest = fs - (sum - fb);
    const u32x4 away = (u32x4)((s32x4)((u32x4)rest ^ (u32x4)sum) >> 31) & (u32x4)(rest != 0.0f);
    bad |= (u32x4)(((u32x4)sum & 0x7F800000u) == 0x7F800000u);
    return flush((u32x4)sum + away);
}

// fp::mul of two operands that went through flush(). The product of two floats is exact as a double; without its low
// 29 bits it is a float. A result of exactly 2^-126 is marked: a product just below it rounds up to it on the way back.
PS2_VU4 u32x4 mul_flushed(u32x4 a, u32x4 b, u32x4 &bad) {
    const f64x4 p = __builtin_convertvector((f32x4)a, f64x4) * __builtin_convertvector((f32x4)b, f64x4);
    const u32x4 r = (u32x4)__builtin_convertvector((f64x4)((u64x4)p & static_cast<std::uint64_t>(0xFFFFFFFFE0000000ull)), f32x4);
    const u32x4 m = r & 0x7FFFFFFFu;
    bad |= (u32x4)((s32x4)m > 0x7F7FFFFF) | (u32x4)(m == 0x00800000u);
    return flush(r);
}

// An operand the recompiler knows to be flushed already (K: a result of the unit's own arithmetic, which never holds a denormal;
// recomp::vu0_known_flushed in recomp/r5900.hpp) skips flush(). PS2_VU4_CHECK_KNOWN: a build that tests every such claim and reports one
// that is wrong.
#if defined(PS2_VU4_CHECK_KNOWN)
void known_flush_miss(u32x4 x);
#endif
// `m`: the lanes the claim is about (the instruction's dest; the rest of the result is thrown away).
template <bool K> PS2_VU4 u32x4 fl(u32x4 x, [[maybe_unused]] u32x4 m) {
#if defined(PS2_VU4_CHECK_KNOWN)
    if (K && __builtin_reduce_or((u32x4)(flush(x) != x) & m)) known_flush_miss(x);
#endif
    return K ? x : flush(x);
}

PS2_VU4 u32x4 add(u32x4 a, u32x4 b, u32x4 &bad) { return add_flushed(flush(a), flush(b), bad); }
PS2_VU4 u32x4 sub(u32x4 a, u32x4 b, u32x4 &bad) { return add_flushed(flush(a), flush(b) ^ 0x80000000u, bad); }
PS2_VU4 u32x4 mul(u32x4 a, u32x4 b, u32x4 &bad) { return mul_flushed(flush(a), flush(b), bad); }
PS2_VU4 u32x4 madd(u32x4 acc, u32x4 a, u32x4 b, u32x4 &bad) {
    const u32x4 product = mul(a, b, bad);
    return add_flushed(flush(acc), product, bad);
}
PS2_VU4 u32x4 msub(u32x4 acc, u32x4 a, u32x4 b, u32x4 &bad) {
    const u32x4 product = mul(a, b, bad);
    return add_flushed(flush(acc), product ^ 0x80000000u, bad);
}

// The same with the K arguments (KS, KT: the operands; KA: the accumulator). With all of them false these are the ones above.
template <bool KS, bool KT> PS2_VU4 u32x4 add_k(u32x4 a, u32x4 b, u32x4 &bad, u32x4 m) { return add_flushed(fl<KS>(a, m), fl<KT>(b, m), bad); }
template <bool KS, bool KT> PS2_VU4 u32x4 sub_k(u32x4 a, u32x4 b, u32x4 &bad, u32x4 m) { return add_flushed(fl<KS>(a, m), fl<KT>(b, m) ^ 0x80000000u, bad); }
template <bool KS, bool KT> PS2_VU4 u32x4 mul_k(u32x4 a, u32x4 b, u32x4 &bad, u32x4 m) { return mul_flushed(fl<KS>(a, m), fl<KT>(b, m), bad); }
template <bool KA, bool KS, bool KT> PS2_VU4 u32x4 madd_k(u32x4 acc, u32x4 a, u32x4 b, u32x4 &bad, u32x4 m) {
    const u32x4 product = mul_k<KS, KT>(a, b, bad, m);
    return add_flushed(fl<KA>(acc, m), product, bad);
}
template <bool KA, bool KS, bool KT> PS2_VU4 u32x4 msub_k(u32x4 acc, u32x4 a, u32x4 b, u32x4 &bad, u32x4 m) {
    const u32x4 product = mul_k<KS, KT>(a, b, bad, m);
    return add_flushed(fl<KA>(acc, m), product ^ 0x80000000u, bad);
}

// fp::order_key, fp::vu_max and fp::vu_min.
PS2_VU4 s32x4 order(u32x4 x) {
    const s32x4 negative = (s32x4)x >> 31;
    return ((s32x4)(x & 0x7FFFFFFFu) ^ negative) - negative;
}
PS2_VU4 u32x4 max(u32x4 a, u32x4 b) {
    const u32x4 second = (u32x4)(order(a) < order(b));
    return (b & second) | (a & ~second);
}
PS2_VU4 u32x4 min(u32x4 a, u32x4 b) {
    const u32x4 second = (u32x4)(order(a) > order(b));
    return (b & second) | (a & ~second);
}

// macro_flags for a result of the fast path (zeros and ordinary numbers only, so no overflow bit). With F false only
// the sticky bits are added: the instruction that follows sets the MAC register and the low status bits anew.
template <bool F>
PS2_VU4 void flags(Vu0Regs &v, u32x4 r, unsigned dest) {
    const unsigned d = kRev[dest & 15u];
    const unsigned z = tops((u32x4)((r & 0x7F800000u) == 0u)) & d, s = tops(r) & d;
    if (F) {
        v.mac = static_cast<std::uint32_t>(kRev[z]) | (static_cast<std::uint32_t>(kRev[s]) << 4);
        const std::uint32_t status = (v.status & 0xFF0u) | (z ? 1u : 0u) | (s ? 2u : 0u);
        v.status = status | ((status & 0xFu) << 6);
    } else {
        v.status |= (z ? 0x40u : 0u) | (s ? 0x80u : 0u);
    }
}

// The end of every flag-setting instruction: the lanes of `dest` go into `to` (when `store`), with their flags. A
// marked lane among them hands the instruction to the old helper instead, before anything was written.
template <bool F, typename Slow>
PS2_VU4 void put(Vu0Regs &v, unsigned dest, Reg128 &to, bool store, u32x4 r, u32x4 bad, Slow slow) {
    const u32x4 m = lanes(dest);
    if (__builtin_expect(tops(bad & m) != 0u, 0)) {
        slow();
        return;
    }
    r = (r & m) | (to.uw4 & ~m);
    flags<F>(v, r, dest);
    if (store) to.uw4 = r;
}

// apply(): the lanes of `dest` go into vf[fd], no flags.
PS2_VU4 void keep(Vu0Regs &v, unsigned dest, unsigned fd, u32x4 r) {
    const u32x4 m = lanes(dest);
    if (fd) v.vf[fd].uw4 = (r & m) | (v.vf[fd].uw4 & ~m);
}

}

#define PS2_VU4_FD(name, expr) \
    template <bool F, bool KS = false, bool KT = false, bool KA = false> PS2_VU4 void name##4(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { \
        u32x4 bad{}; \
        const u32x4 s = v.vf[fs].uw4, t = v.vf[ft].uw4; \
        const u32x4 r = expr; \
        v4::put<F>(v, dest, v.vf[fd], fd != 0u, r, bad, [&]() PS2_VU4_COLD { name(v, dest, fd, fs, ft); }); \
    } \
    template <bool F, bool KS = false, bool KT = false, bool KA = false> PS2_VU4 void name##bc4(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t bc) { \
        u32x4 bad{}; \
        const u32x4 s = v.vf[fs].uw4, t = v4::splat(bc); \
        const u32x4 r = expr; \
        v4::put<F>(v, dest, v.vf[fd], fd != 0u, r, bad, [&]() PS2_VU4_COLD { name##bc(v, dest, fd, fs, bc); }); \
    }
#define PS2_VU4_ACC(name, expr) \
    template <bool F, bool KS = false, bool KT = false, bool KA = false> PS2_VU4 void name##a4(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) { \
        u32x4 bad{}; \
        const u32x4 s = v.vf[fs].uw4, t = v.vf[ft].uw4; \
        const u32x4 r = expr; \
        v4::put<F>(v, dest, v.acc, true, r, bad, [&]() PS2_VU4_COLD { name##a(v, dest, fs, ft); }); \
    } \
    template <bool F, bool KS = false, bool KT = false, bool KA = false> PS2_VU4 void name##abc4(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t bc) { \
        u32x4 bad{}; \
        const u32x4 s = v.vf[fs].uw4, t = v4::splat(bc); \
        const u32x4 r = expr; \
        v4::put<F>(v, dest, v.acc, true, r, bad, [&]() PS2_VU4_COLD { name##abc(v, dest, fs, bc); }); \
    }
PS2_VU4_FD(add, (v4::add_k<KS, KT>(s, t, bad, v4::lanes(dest))))
PS2_VU4_FD(sub, (v4::sub_k<KS, KT>(s, t, bad, v4::lanes(dest))))
PS2_VU4_FD(mul, (v4::mul_k<KS, KT>(s, t, bad, v4::lanes(dest))))
PS2_VU4_FD(madd, (v4::madd_k<KA, KS, KT>(v.acc.uw4, s, t, bad, v4::lanes(dest))))
PS2_VU4_FD(msub, (v4::msub_k<KA, KS, KT>(v.acc.uw4, s, t, bad, v4::lanes(dest))))
PS2_VU4_ACC(add, (v4::add_k<KS, KT>(s, t, bad, v4::lanes(dest))))
PS2_VU4_ACC(sub, (v4::sub_k<KS, KT>(s, t, bad, v4::lanes(dest))))
PS2_VU4_ACC(mul, (v4::mul_k<KS, KT>(s, t, bad, v4::lanes(dest))))
PS2_VU4_ACC(madd, (v4::madd_k<KA, KS, KT>(v.acc.uw4, s, t, bad, v4::lanes(dest))))
PS2_VU4_ACC(msub, (v4::msub_k<KA, KS, KT>(v.acc.uw4, s, t, bad, v4::lanes(dest))))
#undef PS2_VU4_FD
#undef PS2_VU4_ACC

template <bool F, bool KS = false, bool KT = false> PS2_VU4 void opmula4(Vu0Regs &v, unsigned fs, unsigned ft) {
    u32x4 bad{};
    const u32x4 s = v.vf[fs].uw4, t = v.vf[ft].uw4;
    const u32x4 r = v4::mul_k<KS, KT>(__builtin_shufflevector(s, s, 1, 2, 0, 3), __builtin_shufflevector(t, t, 2, 0, 1, 3), bad, v4::lanes(14u));
    v4::put<F>(v, 14u, v.acc, true, r, bad, [&]() PS2_VU4_COLD { opmula(v, fs, ft); });
}
template <bool F, bool KS = false, bool KT = false, bool KA = false> PS2_VU4 void opmsub4(Vu0Regs &v, unsigned fd, unsigned fs, unsigned ft) {
    u32x4 bad{};
    const u32x4 s = v.vf[fs].uw4, t = v.vf[ft].uw4;
    const u32x4 r = v4::msub_k<KA, KS, KT>(v.acc.uw4, __builtin_shufflevector(s, s, 1, 2, 0, 3), __builtin_shufflevector(t, t, 2, 0, 1, 3), bad, v4::lanes(14u));
    v4::put<F>(v, 14u, v.vf[fd], fd != 0u, r, bad, [&]() PS2_VU4_COLD { opmsub(v, fd, fs, ft); });
}

PS2_VU4 void max4(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { v4::keep(v, dest, fd, v4::max(v.vf[fs].uw4, v.vf[ft].uw4)); }
PS2_VU4 void maxbc4(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t bc) { v4::keep(v, dest, fd, v4::max(v.vf[fs].uw4, v4::splat(bc))); }
PS2_VU4 void mini4(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { v4::keep(v, dest, fd, v4::min(v.vf[fs].uw4, v.vf[ft].uw4)); }
PS2_VU4 void minibc4(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t bc) { v4::keep(v, dest, fd, v4::min(v.vf[fs].uw4, v4::splat(bc))); }
PS2_VU4 void abs4(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) { v4::keep(v, dest, ft, v.vf[fs].uw4 & 0x7FFFFFFFu); }
PS2_VU4 void move4(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) { v4::keep(v, dest, ft, v.vf[fs].uw4); }
PS2_VU4 void mr32_4(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) {
    const u32x4 s = v.vf[fs].uw4;
    v4::keep(v, dest, ft, __builtin_shufflevector(s, s, 1, 2, 3, 0));
}
// ftoi(), fp::to_fixed on four lanes (no flags). A lane whose exponent plus `fraction` is 158 or more becomes the largest
// number of its sign; a zero, a denormal, or a value that is below one after the scaling becomes 0. Every other lane is
// the value times 2^fraction (exact: a power of two times a normal float, below 2^31) cut towards zero by the PC's own
// conversion, which is what to_fixed's shift of the significand does. The lanes of the first two kinds are zeroed before
// the conversion, so it never sees a number it cannot convert.
PS2_VU4 void ftoi4(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs, int fraction) {
    const u32x4 x = v.vf[fs].uw4;
    const s32x4 e = (s32x4)((x >> 23) & 0xFFu) + fraction;
    const u32x4 big = (u32x4)(e >= 158);
    const u32x4 none = (u32x4)(e <= 126) | (u32x4)((x & 0x7F800000u) == 0u);
    const f32x4 scaled = (f32x4)(x & ~(big | none)) * (f32x4)v4::splat((127u + static_cast<std::uint32_t>(fraction)) << 23);
    const u32x4 whole = (u32x4)__builtin_convertvector(scaled, s32x4);
    const u32x4 most = (x >> 31) + 0x7FFFFFFFu;
    v4::keep(v, dest, ft, (whole & ~big) | (most & big));
}

// (a run of sums as eerecomp writes it, below: here always the same instructions as calls)
#define PS2_VU0_RUN(pc, text, ...) do { __VA_ARGS__; } while (0)
#define PS2_VU0_RUN_SETTLED(pc, text, ...) do { __VA_ARGS__; } while (0)

#else  // PS2_VU_SCALAR
// (the last three template arguments say which operands are known to be ordinary numbers, for the vector forms above: a lane
// at a time there is nothing to save by it)

// A big-endian host (or -DPS2_VU_SCALAR=1) keeps the lane-by-lane helpers above under the four-lane names: the
// vector forms index lanes in host order, and Broadway has no four-lane vectors to gain from them.

// The names vurecomp's exact programs use for the arithmetic of VU0 (vurecomp_gen.cpp): fp:: lane by lane here, in the
// registers' own lane order. A result with an exponent of 255 is marked as the vector forms mark it, which sends the
// program to its lane-by-lane code (the same numbers) and has it look at the sticky overflow bit.
namespace v4 {

template <typename Op>
inline u32x4 each(u32x4 &bad, Op op) {
    u32x4 r{};
    for (int i = 0; i < 4; ++i) {
        r[i] = op(i);
        if ((r[i] & 0x7F800000u) == 0x7F800000u) bad[i] = 0x80000000u;
    }
    return r;
}
inline u32x4 add(u32x4 s, u32x4 t, u32x4 &bad) { return each(bad, [&](int i) { return fp::add(s[i], t[i]); }); }
inline u32x4 sub(u32x4 s, u32x4 t, u32x4 &bad) { return each(bad, [&](int i) { return fp::sub(s[i], t[i]); }); }
inline u32x4 mul(u32x4 s, u32x4 t, u32x4 &bad) { return each(bad, [&](int i) { return fp::mul(s[i], t[i]); }); }
inline u32x4 madd(u32x4 a, u32x4 s, u32x4 t, u32x4 &bad) { return each(bad, [&](int i) { return fp::add(a[i], fp::mul(s[i], t[i])); }); }
inline u32x4 msub(u32x4 a, u32x4 s, u32x4 t, u32x4 &bad) { return each(bad, [&](int i) { return fp::sub(a[i], fp::mul(s[i], t[i])); }); }
// The top bit of every lane, x in bit 0.
inline unsigned tops(u32x4 m) { return m[0] >> 31 | (m[1] >> 31) << 1 | (m[2] >> 31) << 2 | (m[3] >> 31) << 3; }

}

// F false: nothing can see the MAC register and the low status bits (recomp::vu0_flags_dead). The sticky status bits still
// count, so the flags are worked out all the same, unless the title gave its word that only its own CFC2 look at them
// (eerecomp --vu0-flags-readers, which defines PS2_VU0_STICKY 0): then a line whose flags nobody reads works out none.
#ifndef PS2_VU0_STICKY
#define PS2_VU0_STICKY 1
#endif
// (two builds of these functions can meet in one program: each has a name of its own)
#if PS2_VU0_STICKY
inline namespace sticky_kept {
#else
inline namespace sticky_unread {
#endif

#if defined(PS2_FAST_FP) && !defined(PS2_SMALL_CODE)
#define PS2_VU4_INLINE [[gnu::always_inline]] inline
#define PS2_VU4_LAMBDA __attribute__((always_inline))
#else
#define PS2_VU4_INLINE inline
#define PS2_VU4_LAMBDA
#endif
#ifdef PS2_FAST_FP
#define PS2_VU4_MADD(acc, s, t) fp::fast::u(fp::fast::f(acc) + fp::fast::f(s) * fp::fast::f(t))
#define PS2_VU4_MSUB(acc, s, t) fp::fast::u(fp::fast::f(acc) - fp::fast::f(s) * fp::fast::f(t))
#else
#define PS2_VU4_MADD(acc, s, t) fp::add(acc, fp::mul(s, t))
#define PS2_VU4_MSUB(acc, s, t) fp::sub(acc, fp::mul(s, t))
#endif
// A run of these sums as eerecomp writes it (codegen.cpp, vu_run): `text` is the run in paired singles with the
// registers kept in the processor's float registers from one sum to the next (the Wii, with PS2_VU0_RUNS), the rest is
// the same instructions as the calls below, which every other build runs. A run with sums of single lanes
// (PS2_VU0_RUN_SETTLED) says when one of those made an infinity or a NaN, which the helpers of such lanes cut back:
// it has stored nothing then, and the calls run. PS2_VU0_RUNS=2 runs both and compares what they leave in the
// registers (vu0_run_check: a line for a run that differs).
#if defined(__wii__) && defined(PS2_FAST_FP) && defined(PS2_VU0_RUNS) && !PS2_VU0_STICKY
#define PS2_VU0_RUN_CLOBBERS "fr0", "fr1", "fr2", "fr3", "fr4", "fr5", "fr6", "fr7", "fr8", "fr9", "fr10", "fr11", "fr12", "fr13", "cr0", "memory"
#define PS2_VU0_RUN_TEXT(text) __asm__ volatile(text : : [v] "b"(&c.vu0) : PS2_VU0_RUN_CLOBBERS)
#define PS2_VU0_RUN_TEXT_SETTLED(text, ...) \
    do { \
        unsigned ps2_odd; \
        __asm__ volatile(text : [odd] "=&r"(ps2_odd) : [v] "b"(&c.vu0) : PS2_VU0_RUN_CLOBBERS); \
        if (ps2_odd) [[unlikely]] { __VA_ARGS__; } \
    } while (0)
#if PS2_VU0_RUNS == 2
#define PS2_VU0_RUN_BOTH(pc, run, ...) \
    do { \
        const ps2::Vu0Regs ps2_before = c.vu0; \
        run; \
        const ps2::Vu0Regs ps2_after = c.vu0; \
        c.vu0 = ps2_before; \
        __VA_ARGS__; \
        ps2::vu0_run_check(ps2_after, c.vu0, pc); \
    } while (0)
#define PS2_VU0_RUN(pc, text, ...) PS2_VU0_RUN_BOTH(pc, PS2_VU0_RUN_TEXT(text), __VA_ARGS__)
#define PS2_VU0_RUN_SETTLED(pc, text, ...) PS2_VU0_RUN_BOTH(pc, PS2_VU0_RUN_TEXT_SETTLED(text, __VA_ARGS__), __VA_ARGS__)
#else
#define PS2_VU0_RUN(pc, text, ...) PS2_VU0_RUN_TEXT(text)
#define PS2_VU0_RUN_SETTLED(pc, text, ...) PS2_VU0_RUN_TEXT_SETTLED(text, __VA_ARGS__)
#endif
#else
#define PS2_VU0_RUN(pc, text, ...) do { __VA_ARGS__; } while (0)
#define PS2_VU0_RUN_SETTLED(pc, text, ...) do { __VA_ARGS__; } while (0)
#endif

// On the Wii the same in Broadway's paired singles, for the forms that write xyzw or xyz (nearly all a game has): two
// floats in a register, so an instruction is four loads, two operations and two stores, a third of the lane-by-lane
// code, and small enough to stand in every unit. A register's lanes lie w, z, y, x in memory there (cpu.hpp), so one
// pair is (y, x), the other (w, z); for xyz the old w is merged back before the store. Not cut back to the console's
// range (an overflow stays an infinity until something else looks at it), and a multiply and add is fused.
#if defined(__wii__) && defined(PS2_FAST_FP)
namespace ps {
enum Kind { k_add, k_sub, k_mul, k_madd, k_msub };
#define PS2_PS_LOAD_S "psq_l 0,8(%[s]),0,0\n\tpsq_l 1,0(%[s]),0,0\n\t"
#define PS2_PS_LOAD_T "psq_l 2,8(%[t]),0,0\n\tpsq_l 3,0(%[t]),0,0\n\t"
#define PS2_PS_LOAD_A "psq_l 4,8(%[a]),0,0\n\tpsq_l 5,0(%[a]),0,0\n\t"
#define PS2_PS_SPLAT "ps_merge00 2,%[b],%[b]\n\tps_merge00 3,%[b],%[b]\n\t"
#define PS2_PS_KEEP_W "psq_l 6,0(%[d]),0,0\n\tps_merge01 1,6,1\n\t"
#define PS2_PS_STORE "psq_st 0,8(%[d]),0,0\n\tpsq_st 1,0(%[d]),0,0"
#define PS2_PS_RUN(text) __asm__ volatile(text : : [s] "b"(s), [t] "b"(t), [a] "b"(a), [d] "b"(d) : "fr0", "fr1", "fr2", "fr3", "fr4", "fr5", "fr6", "memory")
#define PS2_PS_RUN_B(text) \
    __asm__ volatile(text : : [s] "b"(s), [a] "b"(a), [d] "b"(d), [b] "f"(b) : "fr0", "fr1", "fr2", "fr3", "fr4", "fr5", "fr6", "memory")
// d = s (op) t, or with BC the scalar b for t; madd and msub take the accumulator a as well. False: not a form for this
// way (the caller does it lane by lane). d null: nothing is written (VF0 as the destination).
template <int K, bool BC>
[[gnu::always_inline]] inline bool op(unsigned dest, Reg128 *d, const Reg128 *s, const Reg128 *t, const Reg128 *a, float b) {
    if (dest != 15u && dest != 14u) return false;
    if (!d) return true;
    const bool whole = dest == 15u;
#define PS2_PS_BOTH(body) \
    do { \
        if (whole) PS2_PS_RUN(body PS2_PS_STORE); \
        else PS2_PS_RUN(body PS2_PS_KEEP_W PS2_PS_STORE); \
    } while (0)
#define PS2_PS_BOTH_B(body) \
    do { \
        if (whole) PS2_PS_RUN_B(body PS2_PS_STORE); \
        else PS2_PS_RUN_B(body PS2_PS_KEEP_W PS2_PS_STORE); \
    } while (0)
    if constexpr (!BC) {
        (void)b;
        if constexpr (K == k_add) PS2_PS_BOTH(PS2_PS_LOAD_S PS2_PS_LOAD_T "ps_add 0,0,2\n\tps_add 1,1,3\n\t");
        else if constexpr (K == k_sub) PS2_PS_BOTH(PS2_PS_LOAD_S PS2_PS_LOAD_T "ps_sub 0,0,2\n\tps_sub 1,1,3\n\t");
        else if constexpr (K == k_mul) PS2_PS_BOTH(PS2_PS_LOAD_S PS2_PS_LOAD_T "ps_mul 0,0,2\n\tps_mul 1,1,3\n\t");
        else if constexpr (K == k_madd) PS2_PS_BOTH(PS2_PS_LOAD_S PS2_PS_LOAD_T PS2_PS_LOAD_A "ps_madd 0,0,2,4\n\tps_madd 1,1,3,5\n\t");
        else PS2_PS_BOTH(PS2_PS_LOAD_S PS2_PS_LOAD_T PS2_PS_LOAD_A "ps_nmsub 0,0,2,4\n\tps_nmsub 1,1,3,5\n\t");
    } else {
        (void)t;
        if constexpr (K == k_add) PS2_PS_BOTH_B(PS2_PS_LOAD_S PS2_PS_SPLAT "ps_add 0,0,2\n\tps_add 1,1,3\n\t");
        else if constexpr (K == k_sub) PS2_PS_BOTH_B(PS2_PS_LOAD_S PS2_PS_SPLAT "ps_sub 0,0,2\n\tps_sub 1,1,3\n\t");
        else if constexpr (K == k_mul) PS2_PS_BOTH_B(PS2_PS_LOAD_S "ps_muls0 0,0,%[b]\n\tps_muls0 1,1,%[b]\n\t");
        else if constexpr (K == k_madd) PS2_PS_BOTH_B(PS2_PS_LOAD_S PS2_PS_LOAD_A "ps_madds0 0,0,%[b],4\n\tps_madds0 1,1,%[b],5\n\t");
        else PS2_PS_BOTH_B(PS2_PS_LOAD_S PS2_PS_LOAD_A PS2_PS_SPLAT "ps_nmsub 0,0,2,4\n\tps_nmsub 1,1,3,5\n\t");
    }
#undef PS2_PS_BOTH
#undef PS2_PS_BOTH_B
    return true;
}
}  // namespace ps
#define PS2_VU4_PS_FD(name) \
    if (ps::op<ps::k_##name, false>(dest, fd ? &v.vf[fd] : nullptr, &v.vf[fs], &v.vf[ft], &v.acc, 0.0f)) return;
#define PS2_VU4_PS_FD_BC(name) \
    if (ps::op<ps::k_##name, true>(dest, fd ? &v.vf[fd] : nullptr, &v.vf[fs], &v.vf[fs], &v.acc, fp::fast::f(bc))) return;
#define PS2_VU4_PS_ACC(name) if (ps::op<ps::k_##name, false>(dest, &v.acc, &v.vf[fs], &v.vf[ft], &v.acc, 0.0f)) return;
#define PS2_VU4_PS_ACC_BC(name) if (ps::op<ps::k_##name, true>(dest, &v.acc, &v.vf[fs], &v.vf[fs], &v.acc, fp::fast::f(bc))) return;
#else
#define PS2_VU4_PS_FD(name)
#define PS2_VU4_PS_FD_BC(name)
#define PS2_VU4_PS_ACC(name)
#define PS2_VU4_PS_ACC_BC(name)
#endif

template <typename Fn>
PS2_VU4_INLINE void apply4(Vu0Regs &v, unsigned dest, unsigned fd, Fn f) {
    if (!fd) return;
    for (int i = 0; i < 4; ++i)
        if (lane(dest, i)) v.vf[fd].w[i] = f(i);
}
template <typename Fn>
PS2_VU4_INLINE void apply_acc(Vu0Regs &v, unsigned dest, Fn f) {
    for (int i = 0; i < 4; ++i)
        if (lane(dest, i)) v.acc.w[i] = f(i);
}
// (a lane's result is in its register before the next lane is worked out: the sources are read first where the
// destination can be one of them)
#define PS2_VU4_SCALAR_FD(name, expr) \
    template <bool F, bool = false, bool = false, bool = false> PS2_VU4_INLINE void name##4(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { \
        if (F || PS2_VU0_STICKY) { name(v, dest, fd, fs, ft); return; } \
        PS2_VU4_PS_FD(name) \
        const Reg128 sv = v.vf[fs], tv = v.vf[ft]; \
        apply4(v, dest, fd, [&](int i) PS2_VU4_LAMBDA { const std::uint32_t s = sv.w[i], t = tv.w[i]; return expr; }); \
    } \
    template <bool F, bool = false, bool = false, bool = false> PS2_VU4_INLINE void name##bc4(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t bc) { \
        if (F || PS2_VU0_STICKY) { name##bc(v, dest, fd, fs, bc); return; } \
        PS2_VU4_PS_FD_BC(name) \
        const Reg128 sv = v.vf[fs]; \
        apply4(v, dest, fd, [&](int i) PS2_VU4_LAMBDA { const std::uint32_t s = sv.w[i], t = bc; return expr; }); \
    }
#define PS2_VU4_SCALAR_ACC(name, expr) \
    template <bool F, bool = false, bool = false, bool = false> PS2_VU4_INLINE void name##a4(Vu0Regs &v, unsigned dest, unsigned fs, unsigned ft) { \
        if (F || PS2_VU0_STICKY) { name##a(v, dest, fs, ft); return; } \
        PS2_VU4_PS_ACC(name) \
        apply_acc(v, dest, [&](int i) PS2_VU4_LAMBDA { const std::uint32_t s = v.vf[fs].w[i], t = v.vf[ft].w[i]; return expr; }); \
    } \
    template <bool F, bool = false, bool = false, bool = false> PS2_VU4_INLINE void name##abc4(Vu0Regs &v, unsigned dest, unsigned fs, std::uint32_t bc) { \
        if (F || PS2_VU0_STICKY) { name##abc(v, dest, fs, bc); return; } \
        PS2_VU4_PS_ACC_BC(name) \
        apply_acc(v, dest, [&](int i) PS2_VU4_LAMBDA { const std::uint32_t s = v.vf[fs].w[i], t = bc; return expr; }); \
    }
PS2_VU4_SCALAR_FD(add, fp::add(s, t))
PS2_VU4_SCALAR_FD(sub, fp::sub(s, t))
PS2_VU4_SCALAR_FD(mul, fp::mul(s, t))
PS2_VU4_SCALAR_FD(madd, PS2_VU4_MADD(v.acc.w[i], s, t))
PS2_VU4_SCALAR_FD(msub, PS2_VU4_MSUB(v.acc.w[i], s, t))
PS2_VU4_SCALAR_ACC(add, fp::add(s, t))
PS2_VU4_SCALAR_ACC(sub, fp::sub(s, t))
PS2_VU4_SCALAR_ACC(mul, fp::mul(s, t))
PS2_VU4_SCALAR_ACC(madd, PS2_VU4_MADD(v.acc.w[i], s, t))
PS2_VU4_SCALAR_ACC(msub, PS2_VU4_MSUB(v.acc.w[i], s, t))
#undef PS2_VU4_SCALAR_FD
#undef PS2_VU4_SCALAR_ACC
template <bool F, bool = false, bool = false, bool = false> inline void opmula4(Vu0Regs &v, unsigned fs, unsigned ft) {
    if (F || PS2_VU0_STICKY) { opmula(v, fs, ft); return; }
    const Reg128 s = v.vf[fs], t = v.vf[ft];
    v.acc.w[0] = fp::mul(s.w[1], t.w[2]);
    v.acc.w[1] = fp::mul(s.w[2], t.w[0]);
    v.acc.w[2] = fp::mul(s.w[0], t.w[1]);
}
template <bool F, bool = false, bool = false, bool = false> inline void opmsub4(Vu0Regs &v, unsigned fd, unsigned fs, unsigned ft) {
    if (F || PS2_VU0_STICKY) { opmsub(v, fd, fs, ft); return; }
    const Reg128 s = v.vf[fs], t = v.vf[ft];
    Reg128 r = v.vf[fd];
    r.w[0] = fp::sub(v.acc.w[0], fp::mul(s.w[1], t.w[2]));
    r.w[1] = fp::sub(v.acc.w[1], fp::mul(s.w[2], t.w[0]));
    r.w[2] = fp::sub(v.acc.w[2], fp::mul(s.w[0], t.w[1]));
    if (fd) v.vf[fd] = r;
}
inline void max4(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { max(v, dest, fd, fs, ft); }
inline void maxbc4(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t bc) { maxbc(v, dest, fd, fs, bc); }
inline void mini4(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, unsigned ft) { mini(v, dest, fd, fs, ft); }
inline void minibc4(Vu0Regs &v, unsigned dest, unsigned fd, unsigned fs, std::uint32_t bc) { minibc(v, dest, fd, fs, bc); }
inline void abs4(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) { abs(v, dest, ft, fs); }
inline void move4(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) { move(v, dest, ft, fs); }
inline void mr32_4(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs) { mr32(v, dest, ft, fs); }
inline void ftoi4(Vu0Regs &v, unsigned dest, unsigned ft, unsigned fs, int fraction) { ftoi(v, dest, ft, fs, fraction); }

}  // the inline namespace
#endif  // PS2_VU_SCALAR

}
