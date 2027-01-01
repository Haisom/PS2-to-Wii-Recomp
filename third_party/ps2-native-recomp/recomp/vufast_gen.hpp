#pragma once

// The fast vector unit code generator (vufast_gen.cpp): one recorded VU1 program as a C++ function with the same
// interface as the exact generator's (void name(Vu0Regs &, std::uint8_t *mem)), for runtime/include/ps2/vu_fast.hpp.

#include <cstdint>
#include <string>
#include <vector>

namespace ps2::vurecomp {

// The function's text, its name in `name`; "" (and the reason in `why`) for a program the fast generator leaves to the
// interpreter. `code` is the unit's whole code memory (VU0 4 KiB, VU1 16 KiB).
std::string generate_fast(const std::vector<std::uint8_t> &code, std::uint32_t entry, std::uint64_t key, int unit, std::string &name, std::string &why);

// `vurecomp --fast`: generate_files writes fast programs.
extern bool g_fast;

}
