// Guest memory and registers hold little-endian values on the big-endian Wii. Check every width against bytes
// assembled by hand, at every alignment, and check that register lanes of different widths see the same bytes.
#include "ps2/memory.hpp"
#include "ps2/vu_ops.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <type_traits>

namespace {

void require(bool ok, const char *what) {
    if (ok) return;
    std::fprintf(stderr, "guest order: %s\n", what);
    std::exit(1);
}

template <typename U>
U assemble(const std::uint8_t *p) {
    std::uint64_t v = 0;
    for (std::size_t i = 0; i < sizeof(U); ++i) v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    return static_cast<U>(v);
}

// Integers have load and store. A float goes through its bits (loadf, storef).
template <typename T>
T get(const void *p) {
    if constexpr (std::is_same_v<T, float>) return ps2::loadf(p);
    else return ps2::load<T>(p);
}
template <typename T>
void put(void *p, T v) {
    if constexpr (std::is_same_v<T, float>) ps2::storef(p, v);
    else ps2::store<T>(p, v);
}

template <typename T, typename U>
void check_width(const char *what) {
    static_assert(sizeof(T) == sizeof(U));
    std::uint8_t bytes[32];
    for (std::size_t i = 0; i < sizeof bytes; ++i) bytes[i] = static_cast<std::uint8_t>(0x81u + 37u * i);
    for (std::size_t at = 0; at < 16; ++at) {
        const T value = get<T>(bytes + at);
        U bits;
        std::memcpy(&bits, &value, sizeof bits);
        require(bits == assemble<U>(bytes + at), what);
        std::uint8_t out[32];
        std::memset(out, 0xA5, sizeof out);
        put<T>(out + at, value);
        for (std::size_t i = 0; i < sizeof out; ++i) {
            const bool inside = i >= at && i < at + sizeof(T);
            require(out[i] == (inside ? bytes[i] : 0xA5), what);
        }
    }
}

}  // namespace

int main() {
    check_width<std::uint8_t, std::uint8_t>("u8");
    check_width<std::int8_t, std::uint8_t>("s8");
    check_width<std::uint16_t, std::uint16_t>("u16");
    check_width<std::int16_t, std::uint16_t>("s16");
    check_width<std::uint32_t, std::uint32_t>("u32");
    check_width<std::int32_t, std::uint32_t>("s32");
    check_width<std::uint64_t, std::uint64_t>("u64");
    check_width<std::int64_t, std::uint64_t>("s64");
    check_width<float, std::uint32_t>("float");

    std::uint8_t bytes[16], back[16];
    for (std::size_t i = 0; i < 16; ++i) bytes[i] = static_cast<std::uint8_t>(0x10u + i * 13u);
    ps2::Reg128 r;
    ps2::load128(r, bytes);
    for (std::size_t i = 0; i < 16; ++i) require(r.b[i] == bytes[i], "byte lane");
    for (std::size_t i = 0; i < 8; ++i) require(r.h[i] == assemble<std::uint16_t>(bytes + i * 2), "halfword lane");
    for (std::size_t i = 0; i < 4; ++i) require(r.w[i] == assemble<std::uint32_t>(bytes + i * 4), "word lane");
    for (std::size_t i = 0; i < 2; ++i) require(r.d[i] == assemble<std::uint64_t>(bytes + i * 8), "doubleword lane");
    r.w[2] = 0xCAFEF00Du;
    require(r.h[4] == 0xF00Du && r.h[5] == 0xCAFEu && r.b[8] == 0x0Du, "a word seen through narrower lanes");
    r.w[2] = assemble<std::uint32_t>(bytes + 8);
    ps2::store128(back, r);
    require(std::memcmp(bytes, back, 16) == 0, "quadword round trip");
    r.f[1] = -1.5f;
    require(r.w[1] == 0xBFC00000u, "float lane bits");

    // The recompiler names a vector program by a key it works out on the build machine. The Wii has to find the same one.
    static std::uint8_t code[16384];
    for (unsigned i = 0; i < sizeof code; ++i) code[i] = static_cast<std::uint8_t>(i * 7u + (i >> 8));
    require(ps2::vu::program_key_moved(code, {0x100, 0x108, 0x110}, 0x108, 16383) == 0xC741FF31BD09A084ull, "VU1 program key");
    require(ps2::vu::program_key(code, {0x100, 0x108, 0x110}, 0x108) == 0x2994E6086268536Aull, "VU0 program key");
    std::puts("guest order ok");
}
