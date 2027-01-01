#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace ps2 {

// Guest memory is little-endian on every host. On a big-endian host (the Wii) every multi-byte guest access swaps
// (ps2::load/store, load128/store128), and a Reg128 holds its 16 bytes reversed, so lane i of every width sits at
// element N-1-i of the host array and each lane's value is native. The member arrays index through that mapping;
// the vector members see the reversed order.
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
inline constexpr bool kBigEndianHost = true;
#else
inline constexpr bool kBigEndianHost = false;
#endif

template <typename T>
constexpr T bswap(T v) {
    if constexpr (sizeof(T) == 1) return v;
    else if constexpr (sizeof(T) == 2) return static_cast<T>(__builtin_bswap16(static_cast<std::uint16_t>(v)));
    else if constexpr (sizeof(T) == 4) return static_cast<T>(__builtin_bswap32(static_cast<std::uint32_t>(v)));
    else return static_cast<T>(__builtin_bswap64(static_cast<std::uint64_t>(v)));
}

// A little-endian integer as the host holds it, and back (the same swap).
template <typename T>
constexpr T le(T v) {
    if constexpr (kBigEndianHost) return bswap(v);
    else return v;
}

// A little-endian guest value at p, on any host.
template <typename T>
inline T load(const void *p) {
    static_assert(std::is_integral_v<T>, "guest loads are integers");
    T v;
    std::memcpy(&v, p, sizeof v);
    return le(v);
}

#if defined(PS2_STORES_INDEXED)
// PS2_STORES_INDEXED (a 32-bit PowerPC whose translator is Dolphin's, the Wii): a byte-reversed store is written with
// both registers of its address. The compiler's own choice for an address in one register is "stwbrx v,0,p", and that
// form (no first register; sthbrx, stwx and stbx alike) is one Dolphin's translator hands to its interpreter: 11 ns
// instead of 0.5, with every register it holds written back around it. The loads have no such exception.
// (The memory operand only tells the compiler what is written.)
[[gnu::always_inline]] inline void store_reversed(void *base, std::uint32_t index, std::uint32_t v) {
    typedef std::uint32_t __attribute__((__may_alias__, __aligned__(1))) Word;
    __asm__("stwbrx %1,%2,%3" : "=m"(*reinterpret_cast<Word *>(static_cast<char *>(base) + index)) : "r"(v), "b"(base), "r"(index));
}
[[gnu::always_inline]] inline void store_reversed(void *base, std::uint32_t index, std::uint16_t v) {
    typedef std::uint16_t __attribute__((__may_alias__, __aligned__(1))) Half;
    __asm__("sthbrx %1,%2,%3" : "=m"(*reinterpret_cast<Half *>(static_cast<char *>(base) + index)) : "r"(v), "b"(base), "r"(index));
}
#endif

// A little-endian guest value at base + index, on any host.
template <typename T>
[[gnu::always_inline]] inline void store_at(void *base, std::uint32_t index, T v) {
    static_assert(std::is_integral_v<T>, "guest stores are integers");
#if defined(PS2_STORES_INDEXED)
    if constexpr (sizeof(T) == 8) {
        store_reversed(base, index, static_cast<std::uint32_t>(v));
        store_reversed(base, index + 4u, static_cast<std::uint32_t>(static_cast<std::uint64_t>(v) >> 32));
        return;
    } else if constexpr (sizeof(T) == 4) {
        store_reversed(base, index, static_cast<std::uint32_t>(v));
        return;
    } else if constexpr (sizeof(T) == 2) {
        store_reversed(base, index, static_cast<std::uint16_t>(v));
        return;
    }
#endif
    v = le(v);
    std::memcpy(static_cast<char *>(base) + index, &v, sizeof v);
}

template <typename T>
inline void store(void *p, T v) {
    store_at(p, 0u, v);
}
template <typename T>
[[gnu::always_inline]] inline T load_at(const void *base, std::uint32_t index) {
    return load<T>(static_cast<const char *>(base) + index);
}

// A float in guest memory: its bits are a little-endian word.
inline float loadf(const void *p) {
    const std::uint32_t bits = load<std::uint32_t>(p);
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

inline void storef(void *p, float f) {
    std::uint32_t bits;
    std::memcpy(&bits, &f, 4);
    store<std::uint32_t>(p, bits);
}

// The lanes are reached through a reference, not a union member access, so they are may_alias: a write through one
// width must be seen by a read through another (GCC's union exemption to strict aliasing does not cover accesses
// through a pointer or reference).
template <typename T, std::size_t N>
struct ReversedLanes {
    typedef T __attribute__((__may_alias__)) Lane;
    Lane v[N];
    constexpr Lane &operator[](std::size_t i) { return v[N - 1 - i]; }
    constexpr const Lane &operator[](std::size_t i) const { return v[N - 1 - i]; }
};

template <typename T, std::size_t N>
using Lanes = std::conditional_t<kBigEndianHost, ReversedLanes<T, N>, T[N]>;

using u8x16 = std::uint8_t __attribute__((vector_size(16)));
using s8x16 = std::int8_t __attribute__((vector_size(16)));
using u16x8 = std::uint16_t __attribute__((vector_size(16)));
using s16x8 = std::int16_t __attribute__((vector_size(16)));
using u32x4 = std::uint32_t __attribute__((vector_size(16)));
using s32x4 = std::int32_t __attribute__((vector_size(16)));
using u64x2 = std::uint64_t __attribute__((vector_size(16)));
using s64x2 = std::int64_t __attribute__((vector_size(16)));
using f32x4 = float __attribute__((vector_size(16)));


union alignas(16) Reg128 {
    Lanes<std::uint64_t, 2> d;
    Lanes<std::int64_t, 2> sd;
    Lanes<std::uint32_t, 4> w;
    Lanes<std::int32_t, 4> sw;
    Lanes<std::uint16_t, 8> h;
    Lanes<std::int16_t, 8> sh;
    Lanes<std::uint8_t, 16> b;
    Lanes<std::int8_t, 16> sb;
    Lanes<float, 4> f;
    u8x16 ub16;
    s8x16 sb16;
    u16x8 uh8;
    s16x8 sh8;
    u32x4 uw4;
    s32x4 sw4;
    u64x2 ud2;
    s64x2 sd2;
    f32x4 f4;
};

// 16 guest bytes (little-endian, lane 0 first) into a Reg128, and back.
[[gnu::always_inline]] inline void load128(Reg128 &r, const void *p) {
    if constexpr (kBigEndianHost) {
        std::uint32_t t[4];
        std::memcpy(t, p, 16);
        const std::uint32_t u[4] = {__builtin_bswap32(t[3]), __builtin_bswap32(t[2]), __builtin_bswap32(t[1]), __builtin_bswap32(t[0])};
        std::memcpy(&r, u, 16);
    } else {
        std::memcpy(&r, p, 16);
    }
}

inline void store128(void *p, const Reg128 &r) {
    if constexpr (kBigEndianHost) {
        std::uint32_t t[4];
        std::memcpy(t, &r, 16);
        const std::uint32_t u[4] = {__builtin_bswap32(t[3]), __builtin_bswap32(t[2]), __builtin_bswap32(t[1]), __builtin_bswap32(t[0])};
        std::memcpy(p, u, 16);
    } else {
        std::memcpy(p, &r, 16);
    }
}

// The same at base + index, word by word (a store of a word names both: store_at). The register's words are read
// where they lie (a copy of them first is four stores more), and a load's are swapped as they are loaded (a
// byte-reversed load each: swapped in registers a word is three instructions).
[[gnu::always_inline]] inline void store128_at(void *base, std::uint32_t index, const Reg128 &r) {
    if constexpr (kBigEndianHost) {
        typedef std::uint32_t __attribute__((__may_alias__)) Word;
        const Word *const t = reinterpret_cast<const Word *>(&r);
        store_at(base, index, static_cast<std::uint32_t>(t[3]));
        store_at(base, index + 4u, static_cast<std::uint32_t>(t[2]));
        store_at(base, index + 8u, static_cast<std::uint32_t>(t[1]));
        store_at(base, index + 12u, static_cast<std::uint32_t>(t[0]));
    } else {
        std::memcpy(static_cast<char *>(base) + index, &r, 16);
    }
}
[[gnu::always_inline]] inline void load128_at(Reg128 &r, const void *base, std::uint32_t index) {
    if constexpr (kBigEndianHost) {
        typedef std::uint32_t __attribute__((__may_alias__)) Word;
        typedef std::uint32_t __attribute__((__may_alias__, __aligned__(1))) GuestWord;
        const char *const b = static_cast<const char *>(base);
        const std::uint32_t w0 = __builtin_bswap32(*reinterpret_cast<const GuestWord *>(b + index));
        const std::uint32_t w1 = __builtin_bswap32(*reinterpret_cast<const GuestWord *>(b + (index + 4u)));
        const std::uint32_t w2 = __builtin_bswap32(*reinterpret_cast<const GuestWord *>(b + (index + 8u)));
        const std::uint32_t w3 = __builtin_bswap32(*reinterpret_cast<const GuestWord *>(b + (index + 12u)));
        Word *const t = reinterpret_cast<Word *>(&r);
        t[3] = w0;
        t[2] = w1;
        t[1] = w2;
        t[0] = w3;
    } else {
        std::memcpy(&r, static_cast<const char *>(base) + index, 16);
    }
}

// The vector units' data memories. They hold little-endian words like the rest of guest memory, unless the build says
// PS2_VU_MEM_NATIVE: then each 32-bit word is in the host's order, so that a compiled vector program loads and stores a
// float with one instruction on a big-endian host (the Wii: lwbrx, stw, lfs otherwise). Whoever reads or writes that
// memory goes through these: the VIF's unpacks, the interpreter, the GIF for a kicked packet (PATH1), the EE's rare own
// accesses. A state file keeps the memory little-endian either way.
#if defined(PS2_VU_MEM_NATIVE)
inline constexpr bool kVuMemNative = kBigEndianHost;
#else
inline constexpr bool kVuMemNative = false;
#endif
[[gnu::always_inline]] inline std::uint32_t vu_ld32(const void *p) {
    std::uint32_t v;
    std::memcpy(&v, p, 4);
    if constexpr (kVuMemNative) return v;
    else return le(v);
}
[[gnu::always_inline]] inline void vu_st32(void *p, std::uint32_t v) {
    if constexpr (!kVuMemNative) v = le(v);
    std::memcpy(p, &v, 4);
}
// a 32-bit value as the bytes that memory holds for it (for copying with memcpy)
[[gnu::always_inline]] inline std::uint32_t vu_raw(std::uint32_t v) {
    if constexpr (kVuMemNative) return v;
    else return le(v);
}
// A float straight between the memory and a float register when the memory is in the host's order. It is read as a
// float where it lies (the words of a vector unit's memory are aligned): from bytes, memcpy's way, GCC for PowerPC
// loads an integer, stores it on the stack and loads the float from there, three instructions for one, and as many
// again to store. That was most of what a compiled vector program did on the Wii.
typedef float __attribute__((__may_alias__)) VuFloat;
[[gnu::always_inline]] inline float vu_ldf(const void *p) {
    if constexpr (kVuMemNative || !kBigEndianHost) {
        return *static_cast<const VuFloat *>(p);
    } else {
        const std::uint32_t bits = vu_ld32(p);
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }
}
[[gnu::always_inline]] inline void vu_stf(void *p, float f) {
    if constexpr (kVuMemNative || !kBigEndianHost) {
        *static_cast<VuFloat *>(p) = f;
    } else {
        std::uint32_t bits;
        std::memcpy(&bits, &f, 4);
        vu_st32(p, bits);
    }
}
// (the low half of the word at p: what ILW reads)
[[gnu::always_inline]] inline std::uint32_t vu_ld16(const void *p) { return vu_ld32(p) & 0xFFFFu; }
inline void vu_load128(Reg128 &r, const void *p) {
    if constexpr (!kBigEndianHost) {
        std::memcpy(&r, p, 16);
        return;
    }
    const auto *b = static_cast<const std::uint8_t *>(p);
    for (int i = 0; i < 4; ++i) r.w[i] = vu_ld32(b + i * 4);
}
inline void vu_store128(void *p, const Reg128 &r) {
    if constexpr (!kBigEndianHost) {
        std::memcpy(p, &r, 16);
        return;
    }
    auto *b = static_cast<std::uint8_t *>(p);
    for (int i = 0; i < 4; ++i) vu_st32(b + i * 4, r.w[i]);
}
// A whole data memory between its little-endian form (a state file) and the form it has in memory.
inline void vu_memory_swap(std::uint8_t *memory, std::size_t bytes) {
    if constexpr (kVuMemNative) {
        for (std::size_t i = 0; i + 4 <= bytes; i += 4) {
            std::uint32_t v;
            std::memcpy(&v, memory + i, 4);
            v = bswap(v);
            std::memcpy(memory + i, &v, 4);
        }
    }
}

// Vector helpers that clang has as builtins and GCC (devkitPPC) does not.
template <typename V>
inline V vec_min(V a, V b) {
#if defined(__clang__)
    return __builtin_elementwise_min(a, b);
#else
    return a < b ? a : b;
#endif
}

template <typename V>
inline V vec_max(V a, V b) {
#if defined(__clang__)
    return __builtin_elementwise_max(a, b);
#else
    return a > b ? a : b;
#endif
}

template <typename V>
inline auto vec_or(V v) {
#if defined(__clang__)
    return __builtin_reduce_or(v);
#else
    auto r = v[0];
    for (unsigned i = 1; i < sizeof(V) / sizeof(v[0]); ++i) r |= v[i];
    return r;
#endif
}

// A register of the main processor's FPU. With PS2_FAST_FP (fpu.hpp) it is the host's float where it lies: an add is
// a load of two floats, the add and a store, where bits in an integer went through the stack on their way to and from
// the float registers (GCC for PowerPC moves between the two register files through memory). As bits it reads and
// writes like the integer it otherwise is (a load or store of the word).
#ifdef PS2_FAST_FP
struct FpuValue {  // a result of the fast arithmetic, on its way into a register
    float v;
};
// The console has no infinity and no NaN (ps2/fpu.hpp, fast::not_a_number): the largest number and zero stand for them.
[[gnu::noinline, gnu::cold]] inline void fpu_settle(float &v) {
    v = v != v ? 0.0f : v < 0.0f ? -3.40282347e+38f : 3.40282347e+38f;
}
struct FpuReg {
    float v;
    FpuReg() = default;
    [[gnu::always_inline]] FpuReg &operator=(std::uint32_t bits) {
        std::memcpy(&v, &bits, 4);
        return *this;
    }
    [[gnu::always_inline]] FpuReg &operator=(FpuValue x) {
        v = x.v;
#if defined(PS2_FP_DOUBLE) && !defined(PS2_FP_LOOSE)
        // (the sum came unsettled: an infinity or a NaN shows in the bits it is kept as, and is put right where it is kept)
        std::uint32_t bits;
        std::memcpy(&bits, &v, 4);
        if (((bits >> 23) & 0xFFu) == 0xFFu) [[unlikely]] fpu_settle(v);
#endif
        return *this;
    }
    [[gnu::always_inline]] operator std::uint32_t() const {
        std::uint32_t bits;
        std::memcpy(&bits, &v, 4);
        return bits;
    }
};
#else
using FpuReg = std::uint32_t;
#endif

struct Vu0Regs {
    Reg128 vf[32];
    Reg128 acc;
    std::uint16_t vi[16];
    std::uint32_t q{};
    std::uint32_t p{};
    std::uint32_t i{};
    std::uint32_t r{};
    std::uint32_t mac{};
    std::uint32_t status{};
    std::uint32_t clip{};
    std::uint32_t cmsar0{};
    std::uint32_t tpc{};
};

struct Cpu {
    Reg128 r[32];
    Reg128 hi;
    Reg128 lo;
    std::uint32_t sa{};
    std::uint32_t pc{};
    std::int32_t budget{};
    std::uint32_t base{};

    FpuReg f[32];
    FpuReg facc{};
    std::uint32_t fcr31{};

    Vu0Regs vu0;
    std::uint32_t cop0[32];
    std::uint32_t pcr[2];
    std::uint64_t pcr_at{};
};

inline constexpr std::uint32_t kUnwind = 1u;
inline constexpr std::uint32_t kFpuCondition = 1u << 23;

// COP0 register 25: mfps/mtps (PCCR) and mfpc/mtpc (PCR0 and PCR1), told apart by the low bits of the instruction word.
std::uint32_t mfperf(Cpu &c, std::uint32_t spec);
void mtperf(Cpu &c, std::uint32_t spec, std::uint32_t value);

}
