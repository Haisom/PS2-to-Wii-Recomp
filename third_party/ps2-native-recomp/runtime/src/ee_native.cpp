// Functions of a game written for the host (ps2/ee_native.hpp): the way back to the translation, and the check.
//
// The check (a build with PS2_EE_NATIVE_CHECK; in the environment):
//   PS2_EE_NATIVES=0        every call runs the game's function from its translation (to tell a fault of a host
//                           function from another)
//   PS2_EE_NATIVE_CHECK=n   compares: the machine is kept, the host's function runs, what it left is kept, the machine
//                           is put back and the translation runs from the same state. Memory, the registers and the
//                           count of instructions have to agree, but for the registers the call's line says are
//                           killed. The translation runs with the integer registers the line does not name as read
//                           filled with a pattern, twice with two patterns: a register it reads without the line
//                           saying so shows as a difference, one it writes without the line saying so is reported.
//                           The first 64 calls of every function are compared and then every n-th. The run goes on
//                           with what the translation left; the differences are counted and listed as the run ends.
//   PS2_EE_NATIVE_ONLY=pc   (hex) with the check: only the function at pc is compared, the others just run; a small n
//                           then compares one function closely at little cost.
//   PS2_EE_NATIVE_POISON=1  after a host function the registers its line says are killed are filled with a pattern:
//                           a run that is the same as without it has not read them.

#include "ps2/ee_native.hpp"

#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>

namespace ps2::ee {

std::int32_t translated(Cpu &c, const NativeCall &call, std::uint32_t depth) {
    constexpr std::int32_t kLong = 0x3FFFFFFF;
    const std::int32_t budget = c.budget;
    const std::uint64_t at = now();
    const std::uint32_t pc = c.pc;
    c.r[31].sd[0] = static_cast<std::int32_t>(call.ret);
    set_budget(c, kLong);
    c.pc = call.pc;
    for (int k = 0; k < 256 && c.pc != call.ret; ++k) {
        c.pc &= ~kUnwind;
        dispatch(c, 0, depth + 1u);
    }
    if (c.pc != call.ret) {
        std::fprintf(stderr, "[native] the function at %08X did not come back to %08X (pc %08X)\n", call.pc, call.ret, c.pc);
        halt("a function run from its translation did not return");
    }
    const std::int32_t spent = static_cast<std::int32_t>(now() - at);
    clock_back(c, at, budget);
    c.pc = pc;
    return spent;
}

std::int32_t call_guest(Cpu &c, std::uint32_t pc) {
    constexpr std::int32_t kLong = 0x3FFFFFFF;
    // (the clock as it was when this returns, and the cycles the game's function took for the caller to count; the
    // clock reads right inside it: a budget it set, an IOP sync's, once put the clock back by kLong cycles, and the
    // machine then idled three and a half seconds' worth of steps to come back, every picture of a movie)
    const std::int32_t budget = c.budget;
    const std::uint64_t at = now();
    const std::uint32_t was = c.pc;
    // (the dispatcher comes back at once from this address: the game's function returns to it)
    c.r[31].sd[0] = static_cast<std::int32_t>(kHandlerReturn);
    set_budget(c, kLong);
    c.pc = pc;
    for (int k = 0; k < 256 && c.pc != kHandlerReturn; ++k) {
        c.pc &= ~kUnwind;
        dispatch(c, 0, 2u);
    }
    if (c.pc != kHandlerReturn) {
        std::fprintf(stderr, "[native] the function at %08X, called from host code, did not come back (pc %08X)\n", pc, c.pc);
        halt("a function called from host code did not return");
    }
    const std::int32_t spent = static_cast<std::int32_t>(now() - at);
    clock_back(c, at, budget);
    c.pc = was;
    return spent;
}

#if defined(PS2_EE_NATIVE_CHECK)
namespace {

struct Tally {
    std::uint64_t calls{}, checked{}, declined{};
    std::uint64_t memory{}, registers{}, fpu{}, vu{}, count{}, reads{}, writes{};
    int lines{};
};
struct Report {
    std::map<std::uint32_t, Tally> by;
    ~Report() {
        for (const auto &[pc, t] : by) {
            const std::uint64_t bad = t.memory + t.registers + t.fpu + t.vu + t.count + t.reads + t.writes;
            std::fprintf(stderr, "[native] %08X: %llu calls, %llu compared, %llu not taken: %s", pc, static_cast<unsigned long long>(t.calls),
                         static_cast<unsigned long long>(t.checked), static_cast<unsigned long long>(t.declined), bad ? "DIFFERENT" : "the same\n");
            if (bad)
                std::fprintf(stderr, " (memory %llu, registers %llu, fpu %llu, vu %llu, count %llu, reads %llu, writes %llu)\n",
                             static_cast<unsigned long long>(t.memory), static_cast<unsigned long long>(t.registers), static_cast<unsigned long long>(t.fpu),
                             static_cast<unsigned long long>(t.vu), static_cast<unsigned long long>(t.count), static_cast<unsigned long long>(t.reads),
                             static_cast<unsigned long long>(t.writes));
        }
    }
};
Report g_report;

int env_number(const char *name) {
    const char *e = std::getenv(name);
    return e ? std::atoi(e) : -1;
}

struct Machine {
    Cpu c;
    std::unique_ptr<std::uint8_t[]> ram{new std::uint8_t[kRamSize]};
    std::uint8_t spr[kScratchpadSize];
    void take(const Cpu &from) {
        c = from;
        std::memcpy(ram.get(), g_ram, kRamSize);
        std::memcpy(spr, g_spr, kScratchpadSize);
    }
    void put(Cpu &to) const {
        to = c;
        std::memcpy(g_ram, ram.get(), kRamSize);
        std::memcpy(g_spr, spr, kScratchpadSize);
    }
};

// (the low halves: the caller's locals hold those; a register's upper half is always the Cpu's)
void poison(Cpu &c, std::uint32_t keep, std::uint32_t pattern) {
    for (std::uint32_t r = 1; r < 32; ++r)
        if (!(keep >> r & 1u)) c.r[r].d[0] = (static_cast<std::uint64_t>(pattern) << 32) | (pattern ^ (r * 0x01010101u));
}

bool same(const Reg128 &a, const Reg128 &b) { return a.d[0] == b.d[0] && a.d[1] == b.d[1]; }

// What the host's function left (in `native`, `ram`, `spr`) against the machine as it is now, after the translation.
// `sp`: the stack's top when the function was called, if the line names it as read (0: it does not): the frame of the
// game's function below it holds what nothing reads again.
void compare(Tally &t, const NativeCall &call, const Cpu &native, const std::uint8_t *ram, const std::uint8_t *spr, const Cpu &c,
             std::int32_t n_native, std::int32_t n_translated, std::uint32_t sp, const char *what) {
    const auto say = [&](const char *format, auto... args) {
        if (t.lines >= 12) return;
        ++t.lines;
        std::fprintf(stderr, "[native] %08X (%s): ", call.pc, what);
        std::fprintf(stderr, format, args...);
        std::fprintf(stderr, "\n");
    };
    bool bad = false;
    for (std::uint32_t r = 1; r < 32; ++r)
        if ((call.writes >> r & 1u) && !same(native.r[r], c.r[r])) {
            bad = true;
            say("r%u is %08X_%08X, the game's function leaves %08X_%08X", r, native.r[r].w[1], native.r[r].w[0], c.r[r].w[1], c.r[r].w[0]);
        }
    if (!(call.misc_kills & kKillHiLo) && (!same(native.hi, c.hi) || !same(native.lo, c.lo))) {
        bad = true;
        say("HI or LO differs");
    }
    if (bad) ++t.registers;
    bad = false;
    for (std::uint32_t r = 0; r < 32; ++r)
        if (!(call.f_kills >> r & 1u) && static_cast<std::uint32_t>(native.f[r]) != static_cast<std::uint32_t>(c.f[r])) {
            bad = true;
            say("f%u is %08X, the game's function leaves %08X", r, static_cast<std::uint32_t>(native.f[r]), static_cast<std::uint32_t>(c.f[r]));
        }
    if (!(call.misc_kills & kKillFacc) && static_cast<std::uint32_t>(native.facc) != static_cast<std::uint32_t>(c.facc)) {
        bad = true;
        say("the FPU's accumulator is %08X, the game's function leaves %08X", static_cast<std::uint32_t>(native.facc), static_cast<std::uint32_t>(c.facc));
    }
    if (!(call.misc_kills & kKillFcr) && native.fcr31 != c.fcr31) {
        bad = true;
        say("FCR31 is %08X, the game's function leaves %08X", native.fcr31, c.fcr31);
    }
    if (bad) ++t.fpu;
    bad = false;
    for (std::uint32_t r = 1; r < 32; ++r)
        if (!(call.vf_kills >> r & 1u) && !same(native.vu0.vf[r], c.vu0.vf[r])) {
            bad = true;
            say("vf%u is %08X %08X %08X %08X, the game's function leaves %08X %08X %08X %08X", r, native.vu0.vf[r].w[0], native.vu0.vf[r].w[1],
                native.vu0.vf[r].w[2], native.vu0.vf[r].w[3], c.vu0.vf[r].w[0], c.vu0.vf[r].w[1], c.vu0.vf[r].w[2], c.vu0.vf[r].w[3]);
        }
    if (!(call.vf_kills & 1u) && !same(native.vu0.acc, c.vu0.acc)) {
        bad = true;
        say("ACC differs");
    }
    if (std::memcmp(native.vu0.vi, c.vu0.vi, sizeof c.vu0.vi) != 0) {
        bad = true;
        say("an integer register of the vector unit differs");
    }
    if (!(call.misc_kills & kKillQ) && native.vu0.q != c.vu0.q) {
        bad = true;
        say("Q is %08X, the game's function leaves %08X", native.vu0.q, c.vu0.q);
    }
    if (!(call.misc_kills & kKillVuFlags) && (native.vu0.mac != c.vu0.mac || native.vu0.status != c.vu0.status || native.vu0.clip != c.vu0.clip)) {
        bad = true;
        say("the vector unit's flags differ (MAC %X/%X, status %X/%X, clip %X/%X)", native.vu0.mac, c.vu0.mac, native.vu0.status, c.vu0.status,
            native.vu0.clip, c.vu0.clip);
    }
    if (native.vu0.p != c.vu0.p || native.vu0.i != c.vu0.i || native.vu0.r != c.vu0.r) {
        bad = true;
        say("P, I or R of the vector unit differs");
    }
    if (bad) ++t.vu;
    if (n_native != n_translated) {
        ++t.count;
        say("%d instructions, the game's function runs %d", n_native, n_translated);
    }
    bad = false;
    if (std::memcmp(ram, g_ram, kRamSize) != 0) {
        const std::uint32_t lo = sp ? (sp & (kRamSize - 1u)) - 0x1000u : 0u, hi = sp ? (sp & (kRamSize - 1u)) : 0u;
        int shown = 0;
        for (std::uint32_t a = 0; a < kRamSize; a += 4) {
            if (std::memcmp(ram + a, g_ram + a, 4) == 0) continue;
            if (a >= lo && a < hi) continue;
            bad = true;
            if (shown++ < 4) say("memory at %08X is %08X, the game's function leaves %08X", a, load<std::uint32_t>(ram + a), load<std::uint32_t>(g_ram + a));
        }
    }
    if (std::memcmp(spr, g_spr, kScratchpadSize) != 0) {
        bad = true;
        for (std::uint32_t a = 0; a < kScratchpadSize; a += 4)
            if (std::memcmp(spr + a, g_spr + a, 4) != 0) {
                say("the scratchpad at %04X is %08X, the game's function leaves %08X", a, load<std::uint32_t>(spr + a), load<std::uint32_t>(g_spr + a));
                break;
            }
    }
    if (bad) ++t.memory;
}

}

std::int32_t native_checked(Cpu &c, Native fn, const NativeCall &call, std::uint32_t depth) {
    static const bool off = env_number("PS2_EE_NATIVES") == 0;
    static const int every = env_number("PS2_EE_NATIVE_CHECK");
    static const bool poisoned = env_number("PS2_EE_NATIVE_POISON") == 1;
    static const std::uint32_t only = [] {
        const char *e = std::getenv("PS2_EE_NATIVE_ONLY");
        return e ? static_cast<std::uint32_t>(std::strtoul(e, nullptr, 16)) : 0u;
    }();
    static bool inside = false;
    if (off) return translated(c, call, depth);
    if (every <= 0 || inside || (only && call.pc != only)) {
        const std::int32_t n = fn(c);
        if (n < 0) return translated(c, call, depth);
        if (poisoned) {
            poison(c, ~call.kills, 0x6B6B0000u);
            for (std::uint32_t r = 1; r < 32; ++r)
                if (call.vf_kills >> r & 1u) c.vu0.vf[r].d[0] = c.vu0.vf[r].d[1] = 0x7F7F7F7F6B6B6B6Bull;
            if (call.vf_kills & 1u) c.vu0.acc.d[0] = c.vu0.acc.d[1] = 0x7F7F7F7F6B6B6B6Bull;
            for (std::uint32_t r = 0; r < 32; ++r)
                if (call.f_kills >> r & 1u) c.f[r] = 0x7F6B6B6Bu;
        }
        return n;
    }
    Tally &t = g_report.by[call.pc];
    const std::uint64_t k = t.calls++;
    if (k >= 64 && k % static_cast<std::uint64_t>(every) != 0) {
        const std::int32_t n = fn(c);
        if (n < 0) {
            ++t.declined;
            return translated(c, call, depth);
        }
        return n;
    }
    static Machine before, after;
    inside = true;
    before.take(c);
    const std::int32_t n_native = fn(c);
    if (n_native < 0) {
        ++t.declined;
        inside = false;
        return translated(c, call, depth);
    }
    ++t.checked;
    after.take(c);
    const std::uint32_t sp = (call.reads >> 29 & 1u) ? before.c.r[29].w[0] : 0u;
    const std::uint32_t kept = call.reads;
    std::int32_t n = 0;
    bool first_differs = false;
    for (int pass = 0; pass < 2; ++pass) {
        before.put(c);
        const std::uint32_t pattern = pass ? 0x00C0FFEEu : 0x13570000u;
        poison(c, kept, pattern);
        Cpu was = c;
        was.r[31].sd[0] = static_cast<std::int32_t>(call.ret);
        n = translated(c, call, depth);
        // (a register the line does not say is written: the translation has to leave it as it found it)
        for (std::uint32_t r = 1; r < 32; ++r)
            if (!((call.writes | call.kills) >> r & 1u) && !same(c.r[r], was.r[r])) {
                if (!pass) {
                    ++t.writes;
                    if (t.lines++ < 12) std::fprintf(stderr, "[native] %08X: the game's function writes r%u, which the line does not name\n", call.pc, r);
                }
            }
        const std::uint64_t bad = t.memory + t.registers + t.fpu + t.vu + t.count;
        compare(t, call, after.c, after.ram.get(), after.spr, c, n_native, n, sp, pass ? "second pattern" : "first pattern");
        const bool differs = t.memory + t.registers + t.fpu + t.vu + t.count != bad;
        // (the same with one pattern and not with the other: the translation read a register the line does not name)
        if (pass && differs != first_differs) ++t.reads;
        first_differs = differs;
    }
    // The run goes on with what the translation left; the registers the caller has not written back are the Cpu's own again.
    for (std::uint32_t r = 1; r < 32; ++r)
        if (!((call.writes | call.kills) >> r & 1u)) c.r[r] = before.c.r[r];
    inside = false;
    return n;
}
#endif

}
