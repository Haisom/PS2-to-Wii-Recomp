#pragma once

// For a unit of translated code (eerecomp writes the include and PS2_UNIT_MEMORY at the top of the unit's function):
// its loads and stores take main memory's last address and its place from two locals of the function, which the
// compiler keeps in registers (ps2/memory.hpp). A unit built for size keeps the calls.
//
// The unit's time left is a local too (PS2_SPEND, written by eerecomp for every block): the Cpu's own number
// (Cpu::budget) is what everything outside the function goes by, so the local is written out before every way out of
// the function and before every call that is handed the Cpu (PS2_OUT), and read back after such a call (PS2_IN); a
// load or store that is not main memory's does both itself, and so does the test at a jump backwards (PS2_LATE).
//
// A load or store whose address is made of the stack pointer or the global pointer has a name that ends in `s`. Those
// two registers point into main memory in every game seen, and with PS2_STACK_IN_RAM (the Wii's build) nothing else
// is asked of such an address: the compare and the branch of every third load or store of a game are left out.
// PS2_STACK_TRAP (to make sure of a game): such an address that is not main memory's stops the run and says so.

#include "memory.hpp"

#include <cstdio>
#include <cstdlib>

namespace ps2 {
bool preempt(Cpu &c);
[[gnu::always_inline]] inline bool unit_late(Cpu &c, std::int32_t &budget) {
    c.budget = budget;
    const bool unwind = preempt(c);
    budget = c.budget;
    return unwind;
}
#if defined(PS2_STACK_TRAP)
[[gnu::noinline, gnu::cold]] inline void stack_trap(std::uint32_t a) {
    std::fprintf(stderr, "[ee] a load or store by the stack or global pointer outside main memory: %08X\n", a);
    std::abort();
}
#endif
}

// Where a stretch of straight code begins (eerecomp writes PS2_AT(address) there, PS2_COLD_AT for the ones a cover
// of runs does not name: recomp/codegen.hpp, CodegenOptions::cover).
//   PS2_COVER: the build that makes a cover. A stretch marks its bit in its image's table (runtime/src/cover.cpp),
//     written as the program ends to the file PS2_COVER_OUT names.
//   PS2_COLD_BLOCKS: a stretch no run began calls a function the compiler is told is never called: the block's
//     count is zero for it, and -freorder-blocks-and-partition moves the block out of the unit's function.
#if defined(PS2_COVER)
namespace ps2::cover {
std::uint8_t *table(const char *image);
extern std::uint8_t *g_at;
extern std::uint8_t g_bit;
}
namespace {
std::uint8_t *const ps2_cover = ps2::cover::table(PS2_IMAGE_NAME);
}
#define PS2_AT(a) \
    (ps2::cover::g_at = ps2_cover + (((a) & 0x03FFFFFFu) >> 5), ps2::cover::g_bit = static_cast<std::uint8_t>(1u << (((a) >> 2) & 7u)), \
     *ps2::cover::g_at |= ps2::cover::g_bit)
#define PS2_COLD_AT(a) PS2_AT(a)
#elif defined(PS2_COLD_BLOCKS)
namespace ps2 {
[[gnu::cold, gnu::noinline]] void cold_block() noexcept;
}
#define PS2_AT(a) ((void)0)
#define PS2_COLD_AT(a) ps2::cold_block()
#else
#define PS2_AT(a) ((void)0)
#define PS2_COLD_AT(a) ((void)0)
#endif

#if defined(PS2_SMALL_CODE)
#define PS2_UNIT_MEMORY
#define PS2_SPEND(n) (c.budget -= (n))
#define PS2_LATE (c.budget < 0 && preempt(c))
#define PS2_OUT ((void)0)
#define PS2_IN ((void)0)
#define ld8s(a) ld8(a)
#define ld16s(a) ld16(a)
#define ld32s(a) ld32(a)
#define ld64s(a) ld64(a)
#define st8s(a, v) st8((a), (v))
#define st16s(a, v) st16((a), (v))
#define st32s(a, v) st32((a), (v))
#define st64s(a, v) st64((a), (v))
#define ld128s(a, out) ld128((a), (out))
#define st128s(a, v) st128((a), (v))
#define ldqs(a, q) ldq((a), (q))
#define stqs(a, q) stq((a), (q))
#else
#define PS2_UNIT_MEMORY \
    [[maybe_unused]] const std::uint32_t ps2_ram_top = ps2::ram_top(); \
    [[maybe_unused]] std::uint8_t *const ps2_ram = ps2::ram_base(); \
    std::int32_t ps2_budget = c.budget
#define PS2_SPEND(n) (ps2_budget -= (n))
#define PS2_LATE (ps2_budget < 0 && ps2::unit_late(c, ps2_budget))
#define PS2_OUT (c.budget = ps2_budget)
#define PS2_IN (ps2_budget = c.budget)
#define ld8(a) ld8((a), ps2_ram_top, ps2_ram, c, ps2_budget)
#define ld16(a) ld16((a), ps2_ram_top, ps2_ram, c, ps2_budget)
#define ld32(a) ld32((a), ps2_ram_top, ps2_ram, c, ps2_budget)
#define ld64(a) ld64((a), ps2_ram_top, ps2_ram, c, ps2_budget)
#define st8(a, v) st8((a), (v), ps2_ram_top, ps2_ram, c, ps2_budget)
#define st16(a, v) st16((a), (v), ps2_ram_top, ps2_ram, c, ps2_budget)
#define st32(a, v) st32((a), (v), ps2_ram_top, ps2_ram, c, ps2_budget)
#define st64(a, v) st64((a), (v), ps2_ram_top, ps2_ram, c, ps2_budget)
#define ld128(a, out) ld128((a), (out), ps2_ram_top, ps2_ram, c, ps2_budget)
#define st128(a, v) st128((a), (v), ps2_ram_top, ps2_ram, c, ps2_budget)
#define ldq(a, q) ldq((a), (q), ps2_ram_top, ps2_ram, c, ps2_budget)
#define stq(a, q) stq((a), (q), ps2_ram_top, ps2_ram, c, ps2_budget)
#define ld64u(a) ld64u((a), ps2_ram_top, ps2_ram, c, ps2_budget)
#define ld32u(a) ld32u((a), ps2_ram_top, ps2_ram, c, ps2_budget)
#define st64u(a, v) st64u((a), (v), ps2_ram_top, ps2_ram, c, ps2_budget)
#define st32u(a, v) st32u((a), (v), ps2_ram_top, ps2_ram, c, ps2_budget)
#if defined(PS2_STACK_IN_RAM) || defined(PS2_STACK_TRAP)
#if defined(PS2_STACK_TRAP)
#define PS2_STACK(a) ps2::stack_checked((a), ps2_ram_top)
namespace ps2 {
[[gnu::always_inline]] inline std::uint32_t stack_checked(std::uint32_t a, std::uint32_t top) {
    if (a > top) [[unlikely]] stack_trap(a);
    return a;
}
}
#else
#define PS2_STACK(a) (a)
#endif
#define ld8s(a) (ps2_ram[PS2_STACK(a)])
#define ld16s(a) ps2::load_at<std::uint16_t>(ps2_ram, PS2_STACK(a))
#define ld32s(a) ps2::load_at<std::uint32_t>(ps2_ram, PS2_STACK(a))
#define ld64s(a) ps2::load_at<std::uint64_t>(ps2_ram, PS2_STACK(a))
#define st8s(a, v) (ps2_ram[PS2_STACK(a)] = (v))
#define st16s(a, v) ps2::store_at(ps2_ram, PS2_STACK(a), static_cast<std::uint16_t>(v))
#define st32s(a, v) ps2::store_at(ps2_ram, PS2_STACK(a), static_cast<std::uint32_t>(v))
#define st64s(a, v) ps2::store_at(ps2_ram, PS2_STACK(a), static_cast<std::uint64_t>(v))
#define ld128s(a, out) ps2::load128_at((out), ps2_ram, PS2_STACK(a))
#define st128s(a, v) ps2::store128_at(ps2_ram, PS2_STACK(a), (v))
#define ldqs(a, q) std::memcpy(&(q), ps2_ram + PS2_STACK(a), 16)
#define stqs(a, q) std::memcpy(ps2_ram + PS2_STACK(a), &(q), 16)
#else
#define ld8s(a) ld8(a)
#define ld16s(a) ld16(a)
#define ld32s(a) ld32(a)
#define ld64s(a) ld64(a)
#define st8s(a, v) st8((a), (v))
#define st16s(a, v) st16((a), (v))
#define st32s(a, v) st32((a), (v))
#define st64s(a, v) st64((a), (v))
#define ld128s(a, out) ld128((a), (out))
#define st128s(a, v) st128((a), (v))
#define ldqs(a, q) ldq((a), (q))
#define stqs(a, q) stq((a), (q))
#endif
#endif

// The near forms: the loads and stores of a stretch that ran in the runs of eerecomp --far and never left main memory
// and the scratchpad. PS2_RAM_UNCHECKED (a host that maps the guest's addresses so that main memory and the
// scratchpad are `base + address` and everything else faults and is served from the fault: the Wii with
// PS2WII_RAM_PAGES, wii/host/guest_mem_wii.c): the access alone, no test, in a unit built small too (and the stack's
// forms there likewise). Elsewhere a near form is the plain one.
#if defined(PS2_RAM_UNCHECKED)
#if defined(PS2_SMALL_CODE)
#define PS2_NEAR_AT (ps2::ram_base())
#else
#define PS2_NEAR_AT ps2_ram
#endif
#define ld8n(a) (PS2_NEAR_AT[(a)])
#define ld16n(a) ps2::load_at<std::uint16_t>(PS2_NEAR_AT, (a))
#define ld32n(a) ps2::load_at<std::uint32_t>(PS2_NEAR_AT, (a))
#define ld64n(a) ps2::load_at<std::uint64_t>(PS2_NEAR_AT, (a))
#define st8n(a, v) (PS2_NEAR_AT[(a)] = (v))
#define st16n(a, v) ps2::store_at(PS2_NEAR_AT, (a), static_cast<std::uint16_t>(v))
#define st32n(a, v) ps2::store_at(PS2_NEAR_AT, (a), static_cast<std::uint32_t>(v))
#define st64n(a, v) ps2::store_at(PS2_NEAR_AT, (a), static_cast<std::uint64_t>(v))
#define ld128n(a, out) ps2::load128_at((out), PS2_NEAR_AT, (a))
#define st128n(a, v) ps2::store128_at(PS2_NEAR_AT, (a), (v))
#define ldqn(a, q) std::memcpy(&(q), PS2_NEAR_AT + (a), 16)
#define stqn(a, q) std::memcpy(PS2_NEAR_AT + (a), &(q), 16)
#if defined(PS2_SMALL_CODE)
#undef ld8s
#undef ld16s
#undef ld32s
#undef ld64s
#undef st8s
#undef st16s
#undef st32s
#undef st64s
#undef ld128s
#undef st128s
#undef ldqs
#undef stqs
#define ld8s(a) ld8n((a))
#define ld16s(a) ld16n((a))
#define ld32s(a) ld32n((a))
#define ld64s(a) ld64n((a))
#define st8s(a, v) st8n((a), (v))
#define st16s(a, v) st16n((a), (v))
#define st32s(a, v) st32n((a), (v))
#define st64s(a, v) st64n((a), (v))
#define ld128s(a, out) ld128n((a), (out))
#define st128s(a, v) st128n((a), (v))
#define ldqs(a, q) ldqn((a), (q))
#define stqs(a, q) stqn((a), (q))
#endif
#else
#define ld8n(a) ld8((a))
#define ld16n(a) ld16((a))
#define ld32n(a) ld32((a))
#define ld64n(a) ld64((a))
#define st8n(a, v) st8((a), (v))
#define st16n(a, v) st16((a), (v))
#define st32n(a, v) st32((a), (v))
#define st64n(a, v) st64((a), (v))
#define ld128n(a, out) ld128((a), (out))
#define st128n(a, v) st128((a), (v))
#define ldqn(a, q) ldq((a), (q))
#define stqn(a, q) stq((a), (q))
#endif
