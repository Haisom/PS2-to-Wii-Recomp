#pragma once

// The IOP's hot blocks as C++ (ioprecomp): what the generated code and the interpreter (runtime/src/iop/cpu.cpp) share.
// A compiled block does what the interpreter's block code does with the same words, instruction for instruction: the
// same registers, the same memory, the same count of the budget. It is used only for a block whose place and words are
// the ones it was made of; any other block is interpreted.

#include "ps2/cpu.hpp"

#include <cstddef>
#include <cstdint>

namespace ps2::iop {

extern std::uint8_t g_ram[];
extern std::uint32_t g_watch_lo, g_watch_hi;

namespace compiled {

// r: the registers, then hi and lo. base: the address the block is entered at. next: where the program goes after the
// block when no branch of it says otherwise. Returns, low word: how many instructions ran (all of them, or the place of
// the one the interpreter has to run itself: a load or store that is not plain memory); high word: next, as the block's
// branch left it.
using Block = std::uint64_t (*)(std::uint32_t *r, std::uint32_t base, std::uint32_t next);

struct Info {
    std::uint32_t p;             // physical byte offset in RAM of the first instruction
    std::uint32_t n;             // instructions
    const std::uint32_t *words;  // the instructions the code was made of
    Block run;
};

// (the table has to stay where it is)
void add(const Info *blocks, std::size_t count);

inline constexpr std::uint32_t kRamMask = (2u << 20) - 1u;

// what the interpreter keeps about its blocks' words (cpu.cpp)
extern std::uint64_t g_epoch;
extern std::uint8_t g_code_lines[];  // one byte for every 64 bytes of RAM: not 0 where a block's words lie

// a store the block does itself: plain memory, and none of the block's own words (bp, bbytes: where they lie)
[[gnu::always_inline]] inline bool store_plain(std::uint32_t p, std::uint32_t size, std::uint32_t bp, std::uint32_t bbytes) {
    return p < 0x00800000u && !g_watch_hi && ((p & kRamMask) - bp + (size - 1u)) >= bbytes + (size - 1u);
}
// after it: a store into a line that holds a block's words has every block compared with RAM again
[[gnu::always_inline]] inline void stored(std::uint32_t p, std::uint32_t size) {
    if (g_code_lines[(p & kRamMask) >> 6] | g_code_lines[((p + size - 1u) & kRamMask) >> 6]) [[unlikely]] ++g_epoch;
}

}

}

// the table ioprecomp wrote for a game (a build without one has none)
void register_generated_iop();
