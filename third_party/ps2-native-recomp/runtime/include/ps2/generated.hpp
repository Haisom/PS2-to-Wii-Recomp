#pragma once

#include "cpu.hpp"
#include "fpu.hpp"
#include "memory.hpp"
#include "mmi.hpp"
#include "vu.hpp"

#include <cstdint>

namespace ps2 {

using UnitFn = void (*)(Cpu &, std::uint32_t entry, std::uint32_t depth);

inline constexpr std::uint32_t kMaxDepth = 192;
inline constexpr std::uint32_t kCheckBlock = 32;
inline constexpr std::uint32_t kCheckSeed = 0x811C9DC5u;

struct UnitInfo {
    std::uint32_t base;
    std::uint32_t size;
    UnitFn function;
    // Where the unit may be entered: a bit for each instruction of its window (the first instruction a word's top
    // bit), then for each word how many entries lie in the words before it. An entry's number is its place among
    // the window's entries, from 1 (unit_entry). (A number an instruction, 8 KB a unit, was 1.9 MB of Tekken 5.)
    const std::uint32_t *entries;
};

// The number of the entry at instruction `index` of a unit's window (`words`: the window's instructions / 32), or 0.
inline std::uint32_t unit_entry(const std::uint32_t *entries, std::uint32_t words, std::uint32_t index) {
    const std::uint32_t word = entries[index >> 5], at = index & 31u;
    if (((word << at) & 0x80000000u) == 0) return 0;
    std::uint32_t v = word >> (31u - at);  // (the entries of this word up to this one: counted)
    v = v - ((v >> 1) & 0x55555555u);
    v = (v & 0x33333333u) + ((v >> 2) & 0x33333333u);
    v = (((v + (v >> 4)) & 0x0F0F0F0Fu) * 0x01010101u) >> 24;
    return entries[words + (index >> 5)] + v;
}

struct ModuleInfo {
    const char *name;
    // Zero for relocatable modules, which are found in memory by their header.
    // A fixed base is a code window the game itself rewrites: the module is a
    // precompiled image of one content that can occupy it, and the checks say
    // whether it is the one in place now.
    std::uint32_t fixed_base;
    std::uint32_t size;
    // The checks: the count of stretches of checked words, {offset, words} for each stretch, then for every
    // kCheckBlock checked words in a row (the last block: what is left) the number that check_step() makes of them
    // from kCheckSeed (dispatch.cpp). check_count: the words checked. (A word and its offset for each one, as it
    // was, is twice the size of the code itself: megabytes that the Wii does not have.)
    const std::uint32_t *checks;
    std::uint32_t check_count;
    const UnitInfo *units;
    std::uint32_t count;
};

void register_units(const UnitInfo *units, std::uint32_t count);
void register_modules(const ModuleInfo *modules, std::uint32_t count);
// More modules while the game runs (runtime/src/ee_live.cpp): the table stays valid for as long as the game runs.
void add_modules(const ModuleInfo *modules, std::uint32_t count);
// True when some module of a code window is in place (its checked words are what the memory holds now) where pc is.
bool window_module_in_place(std::uint32_t pc);

// What code translated with PS2_EE_MIX=1 counts (recomp/codegen.cpp, mix_note); printed as the runner ends.
extern std::uint64_t g_mix[8];
void dispatch(Cpu &c, std::uint32_t entry, std::uint32_t depth);
void call(Cpu &c, std::uint32_t target, std::uint32_t depth);
// (eerecomp --count-calls: a call of the function at `target`; the functions called most are listed when the run ends)
void count_call(std::uint32_t target);
void bad_entry(Cpu &c, std::uint32_t unit_base);
bool preempt(Cpu &c);

void syscall(Cpu &c, std::uint32_t pc);
void breakpoint(Cpu &c, std::uint32_t pc);
void trap(Cpu &c, std::uint32_t pc);
void stop(Cpu &c, std::uint32_t pc, const char *what);
void probe(Cpu &c, std::uint32_t pc);

std::uint32_t mfc0(Cpu &c, std::uint32_t reg, std::uint32_t sel);
void mtc0(Cpu &c, std::uint32_t reg, std::uint32_t value);
void set_interrupts(Cpu &c, bool enabled);
std::uint32_t eret(Cpu &c);
bool cpcond0(Cpu &c);

std::uint32_t cfc1(Cpu &c, std::uint32_t reg);
void ctc1(Cpu &c, std::uint32_t reg, std::uint32_t value);

std::uint32_t cfc2(Cpu &c, std::uint32_t reg);
void ctc2(Cpu &c, std::uint32_t reg, std::uint32_t value);
void vcallms(Cpu &c, std::uint32_t address);
// (PS2_VU0_RUNS=2, ps2/vu.hpp: a run's registers as its paired singles left them against the calls')
void vu0_run_check(const Vu0Regs &run, const Vu0Regs &calls, std::uint32_t pc);
bool vu0_busy(Cpu &c);
void vu0_wait(Cpu &c);
std::uint8_t *vu0_data();

inline void set32(Reg128 &r, std::uint32_t v) { r.sd[0] = static_cast<std::int32_t>(v); }
inline void set64(Reg128 &r, std::uint64_t v) { r.d[0] = v; }

PS2_FP_INLINE void fpu_compare(Cpu &c, bool condition) {
    c.fcr31 = condition ? (c.fcr31 | kFpuCondition) : (c.fcr31 & ~kFpuCondition);
}

inline std::uint32_t vu0_addr(std::uint32_t vi) { return (vi & 0xFFu) * 16u; }

inline void lqc2_vu(Cpu &c, unsigned dest, unsigned ft, std::uint32_t vi) {
    Reg128 data;
    vu_load128(data, vu0_data() + vu0_addr(vi));
    vu::apply(c.vu0, dest, ft, [&](int i) { return data.w[i]; });
}

inline void sqc2_vu(Cpu &c, unsigned dest, unsigned fs, std::uint32_t vi) {
    std::uint8_t *p = vu0_data() + vu0_addr(vi);
    for (int i = 0; i < 4; ++i)
        if (vu::lane(dest, i)) vu_st32(p + i * 4, c.vu0.vf[fs].w[i]);
}

}
