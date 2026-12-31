#pragma once

#include "cpu.hpp"

#include <cstdint>
#include <cstring>
#include <type_traits>

namespace ps2 {

inline constexpr std::uint32_t kRamSize = 32u << 20;
inline constexpr std::uint32_t kScratchpadBase = 0x70000000u;
inline constexpr std::uint32_t kScratchpadSize = 16u << 10;

#ifdef PS2_LIVE_EE
// A library of main processor code compiled while the game runs (ee_live_abi.hpp) reaches the memory through a pointer it is handed
// when it is loaded: it is not linked to the runner's g_ram.
extern std::uint8_t *g_live_ram;
extern std::uint8_t *g_live_spr;
#define PS2_RAM g_live_ram
#define PS2_SPR g_live_spr
#else
// The strict runner (PS2WII_WII) takes main memory from the Wii's MEM2 arena as it starts, so that code overlays can have a fixed
// place behind it: a pointer. Every other build has it at a place the linker knows, which saves a load for each access.
#if defined(PS2WII_WII)
extern std::uint8_t *g_ram;
#else
extern std::uint8_t g_ram[];
#endif
extern std::uint8_t g_spr[];
#define PS2_RAM g_ram
#define PS2_SPR g_spr
#endif

// Takes main memory from the Wii's MEM2 arena in the strict runner. Elsewhere there is nothing to do.
bool initialize_memory();

extern bool g_watch_on;
extern std::uint32_t g_watch_base, g_watch_end;
void watch_hit(std::uint32_t a, std::uint32_t v, const char *via);
void watch_span(std::uint32_t a, std::uint32_t n, const char *via);
void init_watch();
// The end-of-run line: how many accesses went to an address that is not memory (each one prints only up to a limit, memory.cpp).
void unmapped_report();

// PS2_NO_WATCH: a build without the PS2_WATCH store watch (the Wii: every store of the game goes through here).
template <typename T>
[[gnu::always_inline]] inline bool watched(std::uint32_t a, std::uint32_t v) {
#ifndef PS2_NO_WATCH
    if (g_watch_on && a >= g_watch_base && a < g_watch_end) [[unlikely]] watch_hit(a, v, "store");
#else
    (void)a;
    (void)v;
#endif
    return false;
}

std::uint8_t slow_ld8(std::uint32_t a);
std::uint16_t slow_ld16(std::uint32_t a);
std::uint32_t slow_ld32(std::uint32_t a);
std::uint64_t slow_ld64(std::uint32_t a);
void slow_ld128(std::uint32_t a, Reg128 &out);
void slow_st8(std::uint32_t a, std::uint8_t v);
void slow_st16(std::uint32_t a, std::uint16_t v);
void slow_st32(std::uint32_t a, std::uint32_t v);
void slow_st64(std::uint32_t a, std::uint64_t v);
void slow_st128(std::uint32_t a, const Reg128 &v);

template <typename T>
[[gnu::always_inline]] inline T *fast(std::uint32_t a) {
    if (a < kRamSize) [[likely]] return reinterpret_cast<T *>(PS2_RAM + a);
    if ((a >> 14) == (kScratchpadBase >> 14)) return reinterpret_cast<T *>(PS2_SPR + (a & (kScratchpadSize - 1)));
    return nullptr;
}

// The loads and stores of the translated code. An address in main memory, which nearly every one is, is served in the
// code itself (a compare and the access); everything else (the scratchpad, the hardware, the mirrors) is a call that
// stays out of the way. As calls, the loads and stores of a game took a thirtieth of the Wii's frame in themselves and
// kept the values around them out of the registers a call does not preserve.
// (PS2_SMALL_CODE: a unit built for size keeps them calls.)
#ifdef PS2_SMALL_CODE
#define PS2_NEAR inline
#else
#define PS2_NEAR [[gnu::always_inline]] inline
#endif
#define PS2_FAR [[gnu::noinline, gnu::cold]] inline
PS2_FAR std::uint8_t far_ld8(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a)) return *p;
    return slow_ld8(a);
}
PS2_FAR std::uint16_t far_ld16(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a)) return load<std::uint16_t>(p);
    return slow_ld16(a);
}
PS2_FAR std::uint32_t far_ld32(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a)) return load<std::uint32_t>(p);
    return slow_ld32(a);
}
PS2_FAR std::uint64_t far_ld64(std::uint32_t a) {
    if (auto *p = fast<std::uint8_t>(a)) return load<std::uint64_t>(p);
    return slow_ld64(a);
}
PS2_FAR void far_st8(std::uint32_t a, std::uint8_t v) {
    if (auto *p = fast<std::uint8_t>(a)) { *p = v; return; }
    slow_st8(a, v);
}
PS2_FAR void far_st16(std::uint32_t a, std::uint16_t v) {
    if (auto *p = fast<std::uint8_t>(a)) { store(p, v); return; }
    slow_st16(a, v);
}
PS2_FAR void far_st32(std::uint32_t a, std::uint32_t v) {
    if (auto *p = fast<std::uint8_t>(a)) { store(p, v); return; }
    slow_st32(a, v);
}
PS2_FAR void far_st64(std::uint32_t a, std::uint64_t v) {
    if (auto *p = fast<std::uint8_t>(a)) { store(p, v); return; }
    slow_st64(a, v);
}
#undef PS2_FAR

// Each comes in two forms. The second is handed main memory's last address and its place: a unit's function keeps the
// two in locals (ps2/unit_memory.hpp), which is a compare, a branch and the access where the numbers themselves are
// two instructions each on a 32-bit PowerPC, at every one of a frame's 390,000 loads and stores in Tekken 5.
// PS2_RAM_OPAQUE (the Wii): the two are made by instructions the compiler does not look into, so it keeps them in
// registers and does not write the numbers out again at every use.
[[gnu::always_inline]] inline std::uint32_t ram_top() {
#if defined(PS2_RAM_OPAQUE)
    std::uint32_t top;
    __asm__("lis %0,0x1ff\n\tori %0,%0,0xffff" : "=r"(top));
    static_assert(kRamSize - 1u == 0x01FFFFFFu);
    return top;
#else
    return kRamSize - 1u;
#endif
}
[[gnu::always_inline]] inline std::uint8_t *ram_base() {
#if defined(PS2_RAM_OPAQUE)
    std::uint8_t *ram;
    __asm__("lis %0,%1@ha\n\taddi %0,%0,%1@l" : "=b"(ram) : "i"(PS2_RAM));
    return ram;
#else
    return PS2_RAM;
#endif
}

[[gnu::always_inline]] inline std::uint8_t ld8(std::uint32_t a, std::uint32_t top, std::uint8_t *ram) {
    if (a <= top) [[likely]] return ram[a];
    return far_ld8(a);
}
PS2_NEAR std::uint8_t ld8(std::uint32_t a) { return ld8(a, kRamSize - 1u, PS2_RAM); }

[[gnu::always_inline]] inline std::uint16_t ld16(std::uint32_t a, std::uint32_t top, std::uint8_t *ram) {
    if (a <= top) [[likely]] return load<std::uint16_t>(ram + a);
    return far_ld16(a);
}
PS2_NEAR std::uint16_t ld16(std::uint32_t a) { return ld16(a, kRamSize - 1u, PS2_RAM); }

[[gnu::always_inline]] inline std::uint32_t ld32(std::uint32_t a, std::uint32_t top, std::uint8_t *ram) {
    if (a <= top) [[likely]] return load<std::uint32_t>(ram + a);
    return far_ld32(a);
}
PS2_NEAR std::uint32_t ld32(std::uint32_t a) { return ld32(a, kRamSize - 1u, PS2_RAM); }

[[gnu::always_inline]] inline std::uint64_t ld64(std::uint32_t a, std::uint32_t top, std::uint8_t *ram) {
    if (a <= top) [[likely]] return load<std::uint64_t>(ram + a);
    return far_ld64(a);
}
PS2_NEAR std::uint64_t ld64(std::uint32_t a) { return ld64(a, kRamSize - 1u, PS2_RAM); }

inline void ld128(std::uint32_t a, Reg128 &out) {
    if (auto *p = fast<std::uint8_t>(a)) { load128(out, p); return; }
    slow_ld128(a, out);
}
// (in a unit's own code, as the others: the four words in place, the call for what is not main memory)
[[gnu::noinline, gnu::cold]] inline void far_ld128(std::uint32_t a, Reg128 &out) { ld128(a, out); }
[[gnu::always_inline]] inline void ld128(std::uint32_t a, Reg128 &out, std::uint32_t top, std::uint8_t *ram) {
    if (a <= top) [[likely]] { load128_at(out, ram, a); return; }
    far_ld128(a, out);
}

[[gnu::always_inline]] inline void st8(std::uint32_t a, std::uint8_t v, std::uint32_t top, std::uint8_t *ram) {
    watched<std::uint8_t>(a, v);
    if (a <= top) [[likely]] { ram[a] = v; return; }
    far_st8(a, v);
}
PS2_NEAR void st8(std::uint32_t a, std::uint8_t v) { st8(a, v, kRamSize - 1u, PS2_RAM); }

[[gnu::always_inline]] inline void st16(std::uint32_t a, std::uint16_t v, std::uint32_t top, std::uint8_t *ram) {
    watched<std::uint16_t>(a, v);
    if (a <= top) [[likely]] { store_at(ram, a, v); return; }
    far_st16(a, v);
}
PS2_NEAR void st16(std::uint32_t a, std::uint16_t v) { st16(a, v, kRamSize - 1u, PS2_RAM); }

[[gnu::always_inline]] inline void st32(std::uint32_t a, std::uint32_t v, std::uint32_t top, std::uint8_t *ram) {
    watched<std::uint32_t>(a, v);
    if (a <= top) [[likely]] { store_at(ram, a, v); return; }
    far_st32(a, v);
}
PS2_NEAR void st32(std::uint32_t a, std::uint32_t v) { st32(a, v, kRamSize - 1u, PS2_RAM); }

[[gnu::always_inline]] inline void st64(std::uint32_t a, std::uint64_t v, std::uint32_t top, std::uint8_t *ram) {
    watched<std::uint32_t>(a, static_cast<std::uint32_t>(v));
    if (a <= top) [[likely]] { store_at(ram, a, v); return; }
    far_st64(a, v);
}
PS2_NEAR void st64(std::uint32_t a, std::uint64_t v) { st64(a, v, kRamSize - 1u, PS2_RAM); }

inline void st128(std::uint32_t a, const Reg128 &v) {
    watched<std::uint32_t>(a, v.w[0]);
    if (auto *p = fast<std::uint8_t>(a)) { store128(p, v); return; }
    slow_st128(a, v);
}
[[gnu::noinline, gnu::cold]] inline void far_st128(std::uint32_t a, const Reg128 &v) { st128(a, v); }
[[gnu::always_inline]] inline void st128(std::uint32_t a, const Reg128 &v, std::uint32_t top, std::uint8_t *ram) {
    if (a <= top) [[likely]] {
        watched<std::uint32_t>(a, v.w[0]);
        store128_at(ram, a, v);
        return;
    }
    far_st128(a, v);
}

// The same for a unit that keeps its time left in a local (ps2/unit_memory.hpp): what is not main memory can be a
// timer that reads the time or a register whose write changes it, so the local is written out before the call that
// handles it and read back after it.
#define PS2_UNIT_LOAD(name, far, type) \
    [[gnu::always_inline]] inline type name(std::uint32_t a, std::uint32_t top, std::uint8_t *ram, Cpu &c, std::int32_t &budget) { \
        if (a <= top) [[likely]] return load_at<type>(ram, a); \
        c.budget = budget; \
        const type v = far(a); \
        budget = c.budget; \
        return v; \
    }
#define PS2_UNIT_STORE(name, far, type) \
    [[gnu::always_inline]] inline void name(std::uint32_t a, type v, std::uint32_t top, std::uint8_t *ram, Cpu &c, std::int32_t &budget) { \
        watched<type>(a, v); \
        if (a <= top) [[likely]] { store_at(ram, a, v); return; } \
        c.budget = budget; \
        far(a, v); \
        budget = c.budget; \
    }
[[gnu::always_inline]] inline std::uint8_t ld8(std::uint32_t a, std::uint32_t top, std::uint8_t *ram, Cpu &c, std::int32_t &budget) {
    if (a <= top) [[likely]] return ram[a];
    c.budget = budget;
    const std::uint8_t v = far_ld8(a);
    budget = c.budget;
    return v;
}
PS2_UNIT_LOAD(ld16, far_ld16, std::uint16_t)
PS2_UNIT_LOAD(ld32, far_ld32, std::uint32_t)
PS2_UNIT_LOAD(ld64, far_ld64, std::uint64_t)
[[gnu::always_inline]] inline void st8(std::uint32_t a, std::uint8_t v, std::uint32_t top, std::uint8_t *ram, Cpu &c, std::int32_t &budget) {
    watched<std::uint8_t>(a, v);
    if (a <= top) [[likely]] { ram[a] = v; return; }
    c.budget = budget;
    far_st8(a, v);
    budget = c.budget;
}
PS2_UNIT_STORE(st16, far_st16, std::uint16_t)
PS2_UNIT_STORE(st32, far_st32, std::uint32_t)
[[gnu::always_inline]] inline void st64(std::uint32_t a, std::uint64_t v, std::uint32_t top, std::uint8_t *ram, Cpu &c, std::int32_t &budget) {
    watched<std::uint32_t>(a, static_cast<std::uint32_t>(v));
    if (a <= top) [[likely]] { store_at(ram, a, v); return; }
    c.budget = budget;
    far_st64(a, v);
    budget = c.budget;
}
[[gnu::always_inline]] inline void ld128(std::uint32_t a, Reg128 &out, std::uint32_t top, std::uint8_t *ram, Cpu &c, std::int32_t &budget) {
    if (a <= top) [[likely]] { load128_at(out, ram, a); return; }
    c.budget = budget;
    far_ld128(a, out);
    budget = c.budget;
}
[[gnu::always_inline]] inline void st128(std::uint32_t a, const Reg128 &v, std::uint32_t top, std::uint8_t *ram, Cpu &c, std::int32_t &budget) {
    if (a <= top) [[likely]] {
        watched<std::uint32_t>(a, v.w[0]);
        store128_at(ram, a, v);
        return;
    }
    c.budget = budget;
    far_st128(a, v);
    budget = c.budget;
}
#undef PS2_UNIT_LOAD
#undef PS2_UNIT_STORE

// A quadword as its bytes lie in the guest's memory, its words not turned round: what a unit loads only to store
// again (eerecomp: lq X ... sq X, with X loaded anew before anything else reads it; a game copies its matrices so).
struct Quad {
    std::uint32_t w[4];
};
inline void quad_of(Quad &q, const Reg128 &r) { store128_at(&q, 0u, r); }
inline void reg_of(Reg128 &r, const Quad &q) { load128_at(r, &q, 0u); }
inline void ldq(std::uint32_t a, Quad &q) {
    Reg128 t;
    ld128(a, t);
    quad_of(q, t);
}
inline void stq(std::uint32_t a, const Quad &q) {
    Reg128 t;
    reg_of(t, q);
    st128(a, t);
}
[[gnu::always_inline]] inline void ldq(std::uint32_t a, Quad &q, std::uint32_t top, std::uint8_t *ram, Cpu &c, std::int32_t &budget) {
    if (a <= top) [[likely]] { std::memcpy(&q, ram + a, 16); return; }
    c.budget = budget;
    Reg128 t;
    far_ld128(a, t);
    budget = c.budget;
    quad_of(q, t);
}
[[gnu::always_inline]] inline void stq(std::uint32_t a, const Quad &q, std::uint32_t top, std::uint8_t *ram, Cpu &c, std::int32_t &budget) {
    if (a <= top) [[likely]] {
        watched<std::uint32_t>(a, le(q.w[0]));
        std::memcpy(ram + a, &q, 16);
        return;
    }
    c.budget = budget;
    Reg128 t;
    reg_of(t, q);
    far_st128(a, t);
    budget = c.budget;
}

inline std::uint64_t mask_below(std::uint32_t bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }

inline void lwl(Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (3u - (a & 3u)) * 8u;
    const std::uint32_t mem = ld32(a & ~3u);
    const std::uint32_t v = (mem << shift) | (rt.w[0] & static_cast<std::uint32_t>(mask_below(shift)));
    rt.sd[0] = static_cast<std::int32_t>(v);
}

inline void lwr(Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (a & 3u) * 8u;
    const std::uint32_t mem = ld32(a & ~3u);
    const std::uint32_t v = (mem >> shift) | (rt.w[0] & ~static_cast<std::uint32_t>(mask_below(32 - shift)));
    if (shift == 0) rt.sd[0] = static_cast<std::int32_t>(v);
    else rt.w[0] = v;
}

inline void ldl(Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (7u - (a & 7u)) * 8u;
    const std::uint64_t mem = ld64(a & ~7u);
    rt.d[0] = (mem << shift) | (rt.d[0] & mask_below(shift));
}

inline void ldr(Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (a & 7u) * 8u;
    const std::uint64_t mem = ld64(a & ~7u);
    rt.d[0] = (mem >> shift) | (rt.d[0] & ~mask_below(64 - shift));
}

inline void swl(const Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (3u - (a & 3u)) * 8u;
    const std::uint32_t mem = ld32(a & ~3u);
    st32(a & ~3u, (rt.w[0] >> shift) | (mem & ~static_cast<std::uint32_t>(mask_below(32 - shift))));
}

inline void swr(const Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (a & 3u) * 8u;
    const std::uint32_t mem = ld32(a & ~3u);
    st32(a & ~3u, (rt.w[0] << shift) | (mem & static_cast<std::uint32_t>(mask_below(shift))));
}

inline void sdl(const Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (7u - (a & 7u)) * 8u;
    const std::uint64_t mem = ld64(a & ~7u);
    st64(a & ~7u, (rt.d[0] >> shift) | (mem & ~mask_below(64 - shift)));
}

inline void sdr(const Reg128 &rt, std::uint32_t a) {
    const std::uint32_t shift = (a & 7u) * 8u;
    const std::uint64_t mem = ld64(a & ~7u);
    st64(a & ~7u, (rt.d[0] << shift) | (mem & mask_below(shift)));
}

// An LDL/LDR pair of one register at a + 7 and a (eerecomp joins two such instructions that follow each other, in
// either order): the doubleword at a, whatever its alignment; one load where it is main memory's, else the pair's own
// way. The same for SDL/SDR (st64u), and for LWL/LWR and SWL/SWR words (ld32u, st32u). A compiler's copy of a structure
// that is not aligned is made of them: two calls and three loads a doubleword before.
inline std::uint64_t ld64u(std::uint32_t a) {
    Reg128 t{};
    ldl(t, a + 7u);
    ldr(t, a);
    return t.d[0];
}
inline std::uint32_t ld32u(std::uint32_t a) {
    Reg128 t{};
    lwl(t, a + 3u);
    lwr(t, a);
    return t.w[0];
}
inline void st64u(std::uint32_t a, std::uint64_t v) {
    Reg128 t{};
    t.d[0] = v;
    sdl(t, a + 7u);
    sdr(t, a);
}
inline void st32u(std::uint32_t a, std::uint32_t v) {
    Reg128 t{};
    t.w[0] = v;
    swl(t, a + 3u);
    swr(t, a);
}
[[gnu::noinline, gnu::cold]] inline std::uint64_t far_ld64u(std::uint32_t a) { return ld64u(a); }
[[gnu::noinline, gnu::cold]] inline std::uint32_t far_ld32u(std::uint32_t a) { return ld32u(a); }
[[gnu::noinline, gnu::cold]] inline void far_st64u(std::uint32_t a, std::uint64_t v) { st64u(a, v); }
[[gnu::noinline, gnu::cold]] inline void far_st32u(std::uint32_t a, std::uint32_t v) { st32u(a, v); }
[[gnu::always_inline]] inline std::uint64_t ld64u(std::uint32_t a, std::uint32_t top, std::uint8_t *ram, Cpu &c, std::int32_t &budget) {
    if (a <= top - 7u) [[likely]] return load_at<std::uint64_t>(ram, a);
    c.budget = budget;
    const std::uint64_t v = far_ld64u(a);
    budget = c.budget;
    return v;
}
[[gnu::always_inline]] inline std::uint32_t ld32u(std::uint32_t a, std::uint32_t top, std::uint8_t *ram, Cpu &c, std::int32_t &budget) {
    if (a <= top - 3u) [[likely]] return load_at<std::uint32_t>(ram, a);
    c.budget = budget;
    const std::uint32_t v = far_ld32u(a);
    budget = c.budget;
    return v;
}
[[gnu::always_inline]] inline void st64u(std::uint32_t a, std::uint64_t v, std::uint32_t top, std::uint8_t *ram, Cpu &c, std::int32_t &budget) {
    watched<std::uint32_t>(a, static_cast<std::uint32_t>(v));
    if (a <= top - 7u) [[likely]] {
        store_at(ram, a, v);
        return;
    }
    c.budget = budget;
    far_st64u(a, v);
    budget = c.budget;
}
[[gnu::always_inline]] inline void st32u(std::uint32_t a, std::uint32_t v, std::uint32_t top, std::uint8_t *ram, Cpu &c, std::int32_t &budget) {
    watched<std::uint32_t>(a, v);
    if (a <= top - 3u) [[likely]] {
        store_at(ram, a, v);
        return;
    }
    c.budget = budget;
    far_st32u(a, v);
    budget = c.budget;
}

}
