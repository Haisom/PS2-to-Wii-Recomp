#pragma once

// Functions of a game written for the host. The translation of a function is the game's code instruction by
// instruction, with the console's registers and its byte order at every step; a function the game spends its time in
// can be said shorter once what it does is known (a matrix product is sixteen sums, not twenty-nine instructions on
// registers of 128 bits). eerecomp --natives <file> names them: where the game calls one (JAL), the translation calls
// the host's function instead. The function's own translation stays in its unit: it is what a call through a register
// runs, what the host's function falls back on, and what a check compares it with.
//
// A line of the file: <address> <name> [r=<registers>] [w=<registers>] [k=<registers>] [kv=<vf registers, acc>]
// [kf=<f registers>] [km=<facc, q, flags, hilo, fcr>]
//   r   the integer registers the function reads (a0, sp ...): the caller writes these back to the Cpu before the call
//   w   the integer registers it writes, with the values the game's function leaves in them
//   k   the integer registers the game's function changes and the host's leaves alone: values nothing reads after
//       the call (a compiler's temporaries). The caller's copies of w and k are read again after the call.
//   kv, kf, km  the same for the vector unit's registers, the FPU's, and the rest (the FPU's accumulator, Q, the
//       vector unit's flags, HI and LO, the FPU's control register)
// Everything else is as the game's function leaves it: memory, the other registers of the FPU and the vector unit.
//
// A check build (PS2_EE_NATIVE_CHECK defined, the hosts that are not the Wii) can compare the two at run time, see
// ee_native.cpp.

#include "ps2/cpu.hpp"

#include <cstdint>

namespace ps2::ee {

// The function: c as the caller left it (the registers of r are in it), and it returns the number of instructions the
// game's function would have run, or a negative number when it did not take the call (it has changed nothing then).
using Native = std::int32_t (*)(Cpu &c);

struct NativeCall {
    std::uint32_t pc;    // the game's function
    std::uint32_t ret;   // where the call returns to
    std::uint32_t reads, writes, kills;  // integer registers, bit n for register n
    std::uint32_t vf_kills;              // bit n for vf n, bit 0 for ACC
    std::uint32_t f_kills;               // bit n for f n
    std::uint32_t misc_kills;            // kFacc ...
};
inline constexpr std::uint32_t kKillFacc = 1u, kKillQ = 2u, kKillVuFlags = 4u, kKillHiLo = 8u, kKillFcr = 16u;

// The game's function, run from its translation; the instructions it ran.
std::int32_t translated(Cpu &c, const NativeCall &call, std::uint32_t depth);
// For a host function that calls one of the game's: the translation of the function at pc runs with the Cpu as it is
// (the caller has put the arguments there, and the stack pointer where the game's function would have it) and comes
// back; the instructions it ran. What the function leaves in the registers is in the Cpu.
std::int32_t call_guest(Cpu &c, std::uint32_t pc);
// The check build's way through a call (PS2_EE_NATIVES=0, PS2_EE_NATIVE_CHECK, PS2_EE_NATIVE_POISON in the environment).
std::int32_t native_checked(Cpu &c, Native fn, const NativeCall &call, std::uint32_t depth);

[[gnu::always_inline]] inline std::int32_t native(Cpu &c, Native fn, const NativeCall &call, std::uint32_t depth) {
#if defined(PS2_EE_NATIVE_CHECK)
    return native_checked(c, fn, call, depth);
#else
    const std::int32_t n = fn(c);
    if (n < 0) [[unlikely]] return translated(c, call, depth);
    return n;
#endif
}

}
