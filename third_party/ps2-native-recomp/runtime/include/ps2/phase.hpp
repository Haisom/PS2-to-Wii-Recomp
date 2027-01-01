// SPDX-License-Identifier: MIT
// Where a frame's time goes on the console, by a few large phases: the time base read where a phase begins and where
// it ends (a dozen instructions each), summed. Off unless asked for (PS2_PHASES in the environment; the Wii's runner
// prints the sums with its report lines); a phase inside another counts in both. On a PC the time stamp is read
// instead (the checker's last lines); elsewhere nothing.
#pragma once
#include <cstdint>

namespace ps2::phase {

enum : unsigned { kVif1Chain, kGifChain, kSkin, kIop, kEmit, kObjects, kPrepare, kWhole, kTarget, kBind, kApply, kHook, kKeptLoop, kTransform, kRead, kSprite, kUsual, kKinds };
inline const char *const kNames[kKinds] = {"VIF1's chain", "the GIF's chain", "skinning", "the IOP", "parts' records", "objects", "GX made ready", "lists drawn whole",
                                           "targets", "texture binds", "state applied", "list hook", "kept parts", "transform", "lists read", "sprites", "the usual way"};
extern bool g_on;
extern std::uint64_t g_ticks[kKinds];
extern std::uint32_t g_calls[kKinds];

// (g_counted: the processor's counters are read too, the Wii's runner having set them: PMC1 cycles, PMC2 misses of
// the instruction cache, PMC3 misses of the data cache, PMC4 instructions; PS2_PHASES=pmc, and no --census with it,
// whose own counters take turns on the same registers)
extern bool g_counted;
extern std::uint64_t g_counts[kKinds][4];

#if defined(__wii__)
inline std::uint64_t ticks() { return __builtin_ppc_get_timebase(); }
inline void counters(std::uint32_t c[4]) {
    __asm__ volatile("mfspr %0, 953" : "=r"(c[0]));
    __asm__ volatile("mfspr %0, 954" : "=r"(c[1]));
    __asm__ volatile("mfspr %0, 957" : "=r"(c[2]));
    __asm__ volatile("mfspr %0, 958" : "=r"(c[3]));
}
#elif defined(__x86_64__)
// (a PC's time stamp: its shares are not the console's, where the instruction cache decides, but they say what a change
// did to the work of a phase that does not draw; the checker prints them as it ends, PS2_PHASES)
inline std::uint64_t ticks() { return __builtin_ia32_rdtsc(); }
inline void counters(std::uint32_t c[4]) { c[0] = c[1] = c[2] = c[3] = 0; }
#else
inline std::uint64_t ticks() { return 0; }
inline void counters(std::uint32_t c[4]) { c[0] = c[1] = c[2] = c[3] = 0; }
#endif

struct Scope {
    const unsigned kind;
    const std::uint64_t from;
    std::uint32_t counts[4];
    explicit Scope(unsigned k) : kind(k), from(g_on ? ticks() : 0) {
        if (g_counted) [[unlikely]] counters(counts);
    }
    ~Scope() {
        if (g_on) [[unlikely]] {
            g_ticks[kind] += ticks() - from;
            ++g_calls[kind];
            if (g_counted) {
                std::uint32_t now[4];
                counters(now);
                // (a counter that passed its top bit raises an interrupt nobody takes here; the difference is right
                // through the turn-over all the same)
                for (int i = 0; i < 4; ++i) g_counts[kind][i] += static_cast<std::uint32_t>(now[i] - counts[i]);
            }
        }
    }
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;
};

}
