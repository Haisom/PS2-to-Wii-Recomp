#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <atomic>
#include <type_traits>

namespace ps2 {

using u8x16 = std::uint8_t __attribute__((vector_size(16)));
using s8x16 = std::int8_t __attribute__((vector_size(16)));
using u16x8 = std::uint16_t __attribute__((vector_size(16)));
using s16x8 = std::int16_t __attribute__((vector_size(16)));
using u32x4 = std::uint32_t __attribute__((vector_size(16)));
using s32x4 = std::int32_t __attribute__((vector_size(16)));
using u64x2 = std::uint64_t __attribute__((vector_size(16)));
using s64x2 = std::int64_t __attribute__((vector_size(16)));
using f32x4 = float __attribute__((vector_size(16)));

#if defined(PS2WII_WII)
namespace detail {

// Little-endian guest bytes as a value of the big-endian host, and back. GCC makes one byte-reversed load or store
// (lwbrx, stwbrx) of a whole word swapped by its builtin. Copied byte by byte it was a loop through the stack.
template <std::size_t Bytes>
using RawBits = std::conditional_t<Bytes == 1, std::uint8_t,
                std::conditional_t<Bytes == 2, std::uint16_t,
                std::conditional_t<Bytes == 4, std::uint32_t, std::uint64_t>>>;

inline std::uint8_t swap_bytes(std::uint8_t v) { return v; }
inline std::uint16_t swap_bytes(std::uint16_t v) { return __builtin_bswap16(v); }
inline std::uint32_t swap_bytes(std::uint32_t v) { return __builtin_bswap32(v); }
inline std::uint64_t swap_bytes(std::uint64_t v) { return __builtin_bswap64(v); }

template <typename T>
[[gnu::always_inline]] inline T reg_load_le(const void *bytes) {
    RawBits<sizeof(T)> raw;
    static_assert(sizeof raw == sizeof(T));
    std::memcpy(&raw, bytes, sizeof raw);
    raw = swap_bytes(raw);
    T value;
    std::memcpy(&value, &raw, sizeof value);
    return value;
}

template <typename T>
[[gnu::always_inline]] inline void reg_store_le(void *bytes, T value) {
    RawBits<sizeof(T)> raw;
    static_assert(sizeof raw == sizeof(T));
    std::memcpy(&raw, &value, sizeof raw);
    raw = swap_bytes(raw);
    std::memcpy(bytes, &raw, sizeof raw);
}

template <typename T, std::size_t N>
struct LittleEndianArray {
    std::uint8_t bytes[sizeof(T) * N];

    struct Reference {
        std::uint8_t *bytes;
        operator T() const { return reg_load_le<T>(bytes); }
        Reference &operator=(T value) { reg_store_le(bytes, value); return *this; }
        Reference &operator=(const Reference &value) { return *this = static_cast<T>(value); }
        template <typename U> Reference &operator+=(U value) { return *this = static_cast<T>(*this) + static_cast<T>(value); }
        template <typename U> Reference &operator-=(U value) { return *this = static_cast<T>(*this) - static_cast<T>(value); }
        template <typename U> Reference &operator*=(U value) { return *this = static_cast<T>(*this) * static_cast<T>(value); }
        template <typename U> Reference &operator/=(U value) { return *this = static_cast<T>(*this) / static_cast<T>(value); }
        template <typename U> Reference &operator&=(U value) { return *this = static_cast<T>(*this) & static_cast<T>(value); }
        template <typename U> Reference &operator|=(U value) { return *this = static_cast<T>(*this) | static_cast<T>(value); }
        template <typename U> Reference &operator^=(U value) { return *this = static_cast<T>(*this) ^ static_cast<T>(value); }
        template <typename U> Reference &operator<<=(U value) { return *this = static_cast<T>(*this) << static_cast<T>(value); }
        template <typename U> Reference &operator>>=(U value) { return *this = static_cast<T>(*this) >> static_cast<T>(value); }
        Reference &operator++() { return *this += 1; }
        T operator++(int) { const T old = *this; *this += 1; return old; }
        Reference &operator--() { return *this -= 1; }
        T operator--(int) { const T old = *this; *this -= 1; return old; }
    };

    Reference operator[](std::size_t index) { return Reference{bytes + index * sizeof(T)}; }
    T operator[](std::size_t index) const { return reg_load_le<T>(bytes + index * sizeof(T)); }
    T atomic_load(std::size_t index, std::memory_order order) const {
        auto *raw_at = reinterpret_cast<T *>(const_cast<std::uint8_t *>(bytes + index * sizeof(T)));
        const T raw = std::atomic_ref<T>(*raw_at).load(order);
        return reg_load_le<T>(reinterpret_cast<const std::uint8_t *>(&raw));
    }
};

template <typename T, typename Vector>
struct LittleEndianVector128 {
    std::uint8_t bytes[16];
    operator Vector() const {
        Vector value{};
        for (std::size_t i = 0; i < sizeof(Vector) / sizeof(T); ++i) value[i] = reg_load_le<T>(bytes + i * sizeof(T));
        return value;
    }
    LittleEndianVector128 &operator=(const Vector &value) {
        for (std::size_t i = 0; i < sizeof(Vector) / sizeof(T); ++i) reg_store_le(bytes + i * sizeof(T), value[i]);
        return *this;
    }
    template <typename U>
    friend auto operator&(const LittleEndianVector128 &left, U right) -> decltype(Vector{} & right) {
        return static_cast<Vector>(left) & right;
    }
    template <typename U>
    friend auto operator&(U left, const LittleEndianVector128 &right) -> decltype(left & Vector{}) {
        return left & static_cast<Vector>(right);
    }
};

} // namespace detail
#endif

union alignas(16) Reg128 {
#if defined(PS2WII_WII)
    detail::LittleEndianArray<std::uint64_t, 2> d;
    detail::LittleEndianArray<std::int64_t, 2> sd;
    detail::LittleEndianArray<std::uint32_t, 4> w;
    detail::LittleEndianArray<std::int32_t, 4> sw;
    detail::LittleEndianArray<std::uint16_t, 8> h;
    detail::LittleEndianArray<std::int16_t, 8> sh;
    detail::LittleEndianArray<std::uint8_t, 16> b;
    detail::LittleEndianArray<std::int8_t, 16> sb;
    detail::LittleEndianArray<float, 4> f;
    detail::LittleEndianVector128<std::uint8_t, u8x16> ub16;
    detail::LittleEndianVector128<std::int8_t, s8x16> sb16;
    detail::LittleEndianVector128<std::uint16_t, u16x8> uh8;
    detail::LittleEndianVector128<std::int16_t, s16x8> sh8;
    detail::LittleEndianVector128<std::uint32_t, u32x4> uw4;
    detail::LittleEndianVector128<std::int32_t, s32x4> sw4;
    detail::LittleEndianVector128<std::uint64_t, u64x2> ud2;
    detail::LittleEndianVector128<std::int64_t, s64x2> sd2;
    detail::LittleEndianVector128<float, f32x4> f4;
#else
    std::uint64_t d[2];
    std::int64_t sd[2];
    std::uint32_t w[4];
    std::int32_t sw[4];
    std::uint16_t h[8];
    std::int16_t sh[8];
    std::uint8_t b[16];
    std::int8_t sb[16];
    float f[4];
    u8x16 ub16;
    s8x16 sb16;
    u16x8 uh8;
    s16x8 sh8;
    u32x4 uw4;
    s32x4 sw4;
    u64x2 ud2;
    s64x2 sd2;
    f32x4 f4;
#endif
};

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

    std::uint32_t f[32];
    std::uint32_t facc{};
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
