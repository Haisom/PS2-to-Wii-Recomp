#pragma once

#include "analysis.hpp"
#include "elf.hpp"
#include "snr2.hpp"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace recomp {

// An instruction the game's patch file (PCSX2 .pnach) switches at run time: the translation holds both versions, and the one
// that runs depends on a 16-bit game variable (see scripts/pnach.py, "toggle"). `word` is the version used while the
// variable at `cond_addr` equals `value`; the other version is the instruction in the ELF.
struct Toggle {
    std::uint32_t word{};
    std::uint32_t cond_addr{};
    std::uint16_t value{};
};

// A function of the game that the host has its own code for (runtime/include/ps2/ee_native.hpp, eerecomp --natives).
struct NativeFunction {
    std::string name;
    std::string image;  // the start of the name of the image it is a function of ("image <name>" in the file); empty: any
    std::uint32_t reads{}, writes{}, kills{};          // integer registers
    std::uint32_t vf_kills{}, f_kills{}, misc_kills{};  // as ps2::ee::NativeCall has them
};

struct CodegenOptions {
    std::string output;
    std::uint32_t unit_bits = 14;
    std::set<std::uint32_t> probes;
    std::map<std::uint32_t, Toggle> toggles;
    // Not 0: the translation becomes a loadable library of the runner (runtime/src/ee_live.cpp) and table.cpp exports its
    // ps2_ee_live_stamp() and ps2_ee_live_init() instead of register_generated_code().
    std::uint64_t live_stamp = 0;
    bool quiet = false;  // no line on stdout
    // The title's word that no microprogram of VU0 looks at the flags a COP2 instruction of the main processor set: then
    // the only readers are the translation's own CFC2 of the status and MAC registers, and a flag-setting instruction
    // works out its flags only when it is the last one before such a CFC2 (eerecomp --vu0-flags-readers).
    bool vu0_flags_readers = false;
    // --count-calls (for looking at a game, not for a build to play): every call of a known function counts itself
    // (generated.hpp, count_call), and the run lists the functions called most as it ends.
    bool count_calls = false;
    // --hot-entries <file> (the PS2_CALL_COUNTS of a run of a --count-calls build): the functions called most, with
    // their counts. A unit's function is entered through a switch on the entry, a jump through a table; the few
    // entries of a unit that take most of its calls are compared for before it. (An emulator's translator looks a
    // jump through a table up every time: 10 ns for each of a frame's 22,000 calls in Tekken 5 under Dolphin.)
    std::map<std::uint32_t, std::uint64_t> hot_entries;
    // --held-units <file> (names of units, one a line: the Wii build's list of the units it builds for speed): only
    // these keep the registers in locals from block to block (codegen.cpp, the register cache); the others write them
    // back at every label, which is smaller code. Empty: every unit does.
    std::set<std::string> held_units;
    // --cover <file> (the PS2_COVER_OUT of runs of a build with -DPS2_COVER, "<image> <address>" a line, joined with
    // sort -u): the stretches of straight code a run of the game began, by their first instruction. Every stretch
    // says where it begins (PS2_AT(address), nothing in a build to play); with a cover, the ones it does not name
    // say PS2_COLD_AT instead, which the Wii's build turns into a call the compiler knows as never taken: their
    // code leaves the unit's function for a section of its own (-freorder-blocks-and-partition), which the linker
    // puts in MEM2. A matter of speed and of MEM1's room only: a stretch the cover missed runs all the same.
    bool cover_known = false;
    std::map<std::string, std::set<std::uint32_t>> cover;  // by the image's prefix ("" the program's)
    // --far <file> (the same runs' lines, every run's, also those that are no part of the cover: a line that ends
    // in " F" is a stretch during which a load or store went beyond main memory and the scratchpad): a load or
    // store of a stretch that ran and never did so is written with its near name (ld32n: ps2/unit_memory.hpp), which
    // a host that maps the guest's memory so that such an address is its own (PS2_RAM_UNCHECKED) serves without a
    // test; a stretch that no run began keeps the test.
    bool far_known = false;
    std::map<std::string, std::set<std::uint32_t>> ran, far;
    // --natives <file>: a JAL to one of these calls the host's function (ps2::native::<name>) instead of the
    // translation of the game's.
    std::map<std::uint32_t, NativeFunction> natives;
};

struct Translation {
    const Image *image{};
    Program *program{};
    const Links *links{};
    std::string prefix;
    bool relocatable{};
    std::string name;
    std::uint32_t size{};
    std::vector<std::pair<std::uint32_t, std::uint32_t>> checks;
    // A translation of a code window the game itself rewrites. It is emitted
    // into the module table like a relocatable module's, but its addresses are
    // absolute: every image of that window is precompiled for the one base it
    // occupies.
    bool fixed_module{};
    std::uint32_t fixed_base{};
    // Live libraries only: checks of the entries that only a guess made (Program::weak). They do not decide whether the module is in
    // place; the runner looks at the ones of an entry when that entry is called, and a changed one only takes that entry out. Groups of
    // {entry offset, n, n * {offset, word}} (runtime/src/dispatch.cpp, ps2_ee_live_soft).
    std::vector<std::uint32_t> soft;
};

void generate(const std::vector<Translation> &translations, const CodegenOptions &options);

}
