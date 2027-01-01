#pragma once
// PS2_SPANS (a build option of the Wii's runner, off by default): the console's own time spent in a few named
// stretches of the runtime, counted from its time base and reported with the runner's line every so many vblanks.
// A stretch inside another is counted in both. Without the option a Span is nothing.
#include <cstdint>

namespace ps2::spans {

enum Id {
    kDmaVif1,    // the DMA's chain to VIF1 where it is started (a game that feeds it from the scratchpad's ring: nearly nothing)
    kVif1,       // what is handed to VIF1, whole: its commands, the part hook, VU1's programs and what they draw
    kDmaGif,     // the DMA to the GIF (PATH3): textures, pictures
    kDmaOther,
    kPartHook,   // a game's own way through a model's part (vif.hpp, Hook), once the program before it has run
    kVu1,        // VU1's programs started by the VIF
    kVu1Low,     // of those, the ones started below address 0x200 (a game's set-up programs)
    kKick,       // a packet VU1 kicks, through the GIF into the GS (inside kVu1 or kPartHook)
    kIop,        // the IOP brought up to the EE's time
    kIopExec,    // inside kIop: its processor's instructions
    kIopJobs,    // inside kIop: what comes due (the sound chip's ticks, DMA ends, timers)
    kGxPrepare,  // the GX backend: a setup that differs from the last made ready (its target, texture and state)
    kGxBind,     // inside it: the texture found and bound
    kGxApply,    // inside it: the state applied
    kSyscall,    // the EE's system calls (whatever they start is inside)
    kHw,         // the EE's loads and stores of hardware registers (a DMA they start is inside)
    kVblank,     // a vertical blank's work, the frame handed to the display in it
    kPresent,    // a frame handed to the display
    kSound,      // inside kIopJobs: the sound chip's mixing
    kIpu,        // the IPU: a film's pictures decoded
    kCount
};

#if defined(PS2_SPANS)
inline std::uint64_t g_ticks[kCount] = {};
inline std::uint32_t g_calls[kCount] = {};
[[gnu::always_inline]] inline std::uint32_t ticks() {
    std::uint32_t t;
    __asm__ volatile("mftb %0" : "=r"(t));  // (volatile: two readings are two values)
    return t;
}
struct Span {
    Id id;
    std::uint32_t from;
    explicit Span(Id i) : id(i), from(ticks()) {}
    ~Span() {
        g_ticks[id] += static_cast<std::uint32_t>(ticks() - from);
        ++g_calls[id];
    }
};
// A stretch counted by a number of its own (a program's address, a kind of work): the first kKeys numbers seen
// between two reports each get a row.
inline constexpr int kKeys = 64;
struct KeyRow {
    std::uint32_t key, calls;
    std::uint64_t ticks;
};
inline KeyRow g_keyed[kKeys] = {};
inline void add(std::uint32_t key, std::uint32_t took) {
    for (KeyRow &row : g_keyed)
        if (!row.calls || row.key == key) {
            row.key = key;
            ++row.calls;
            row.ticks += took;
            break;
        }
}
struct KeySpan {
    std::uint32_t key, from;
    explicit KeySpan(std::uint32_t k) : key(k), from(ticks()) {}
    ~KeySpan() { add(key, ticks() - from); }
};
// The steps of one stretch, each counted by its number: lap(n) ends the step that began at the lap before.
struct Laps {
    std::uint32_t at = ticks();
    void operator()(std::uint32_t key) {
        const std::uint32_t now = ticks();
        add(key, now - at);
        at = now;
    }
};
#else
struct Span {
    explicit Span(Id) {}
};
struct KeySpan {
    explicit KeySpan(std::uint32_t) {}
};
struct Laps {
    void operator()(std::uint32_t) {}
};
#endif

}
