#pragma once

#include "ps2/cpu.hpp"
#include "ps2/state.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "ps2/memory.hpp"

namespace ps2::state {
class Stream;
}

namespace ps2::iop {

void state(ps2::state::Stream &s);

inline constexpr std::uint32_t kRamSize = 2u << 20;
inline constexpr std::uint32_t kClockDivider = 8;
inline constexpr std::uint32_t kHleOpcode = 0x3Fu;

extern std::uint8_t g_ram[];

struct Cpu {
    std::uint32_t r[32];
    std::uint32_t hi, lo;
    std::uint32_t pc, npc;
    std::uint32_t status, cause, epc;
};

inline void state_swap(Cpu &v) { ps2::state::swap_fields(v.r, v.hi, v.lo, v.pc, v.npc, v.status, v.cause, v.epc); }

struct NativeModuleLayout {
    const char *name;
    std::uint32_t base;
    std::uint32_t image_bytes;
    std::uint32_t allocation_bytes;
};

// Reserve fixed IRX slots before guest allocations so precompiled IOP code
// is used only when a named module has its compiled address and image size.
bool register_native_module_layouts(const NativeModuleLayout *layouts, std::size_t count);

// A strict-build entry is generated Wii-native code for exactly one IOP
// instruction. It must validate/assume its registered word, update pc/npc,
// account for one instruction of budget, and return so the IOP scheduler can
// preserve its per-instruction switch points.
using NativeInstruction = void (*)(Cpu &, std::int64_t &budget);
struct NativeInstructionEntry {
    std::uint32_t pc;
    std::uint32_t word;
    NativeInstruction execute;
};
// Entries are sorted by normalized RAM PC, then instruction word. Multiple
// words at one PC allow native code captured from reloaded/relocated IOP modules.
bool register_native_instructions(const NativeInstructionEntry *entries, std::size_t count);

extern Cpu g_cpu;

inline std::uint32_t phys(std::uint32_t a) { return a & 0x1FFFFFFFu; }

// (to read from: whoever writes the IOP's memory says so, ram_w)
inline const std::uint8_t *ram_ptr(std::uint32_t a) { return g_ram + (phys(a) & (kRamSize - 1)); }

// To write `bytes` bytes from a on. The interpreter keeps the words of the blocks it has run and compares them with
// the memory again only after a write where one of them lies (cpu.cpp): every write that is not an instruction's own
// goes through here, or says so afterwards with ram_written (the bytes from the offset `at` of g_ram).
void ram_written(std::uint32_t at, std::uint32_t bytes);
inline std::uint8_t *ram_w(std::uint32_t a, std::uint32_t bytes) {
    const std::uint32_t at = phys(a) & (kRamSize - 1);
    ram_written(at, bytes);
    return g_ram + at;
}

// IOP memory is little-endian on every host (ps2/cpu.hpp, load and store)
inline std::uint32_t ram32(std::uint32_t a) { return load<std::uint32_t>(ram_ptr(a)); }

inline void set_ram32(std::uint32_t a, std::uint32_t v) { store<std::uint32_t>(ram_w(a, 4), v); }

inline std::string ram_string(std::uint32_t a, std::size_t limit = 256) {
    std::string s;
    for (std::size_t i = 0; i < limit; ++i) {
        const char ch = static_cast<char>(*ram_ptr(a + static_cast<std::uint32_t>(i)));
        if (!ch) break;
        s += ch;
    }
    return s;
}

std::uint8_t read8(std::uint32_t a);
std::uint16_t read16(std::uint32_t a);
std::uint32_t read32(std::uint32_t a);
void write8(std::uint32_t a, std::uint8_t v);
// (bytes in a row, as write8 would one by one: a read from the disc)
void write_bytes(std::uint32_t a, const std::uint8_t *data, std::size_t bytes);
// `sectors` of the disc from `sector` into the IOP's memory at `a`: straight into it where it lies in RAM, else
// through a buffer and write_bytes. False: the disc could not be read.
bool read_disc_to(std::uint32_t a, std::uint32_t sector, std::uint32_t sectors);
void write16(std::uint32_t a, std::uint16_t v);
void write32(std::uint32_t a, std::uint32_t v);
// PS2_WATCH_IOP (hw.cpp): the library functions that write memory on the IOP's behalf say so here
// PS2_WATCH_IOP's range (0 and 0 when off); the interpreter's inline stores go the slow way while it is set
extern std::uint32_t g_watch_lo, g_watch_hi;
void watch_copy(const char *what, std::uint32_t dst, std::uint32_t src, std::uint32_t bytes, std::uint32_t caller);

using HleFunction = std::function<void(Cpu &)>;
std::uint32_t register_hle(const std::string &library, std::uint32_t index, HleFunction function);
void call_hle(Cpu &c, std::uint32_t id);

void reset();
// The IOP starts again with only its own (native) modules, as after SIF command 0x80000003 with no image: every module, thread,
// semaphore, timer, interrupt handler, file and RPC server of the game is gone and the SIF state is new. The clock goes on.
void soft_reset();
void run(std::uint64_t ee_cycles);
std::uint64_t cycles();
void raise_interrupt(unsigned line);
void vblank(bool start);
bool idle();
void dump();
// The F9 report's thread list, the same words as the end-of-run list. Only on the emulation thread.
std::string thread_summary();  // one plain line
std::string thread_report();   // one line per started thread

std::int32_t load_module(const std::string &path, const std::string &args, std::function<void(int, int)> done = {});
std::int32_t load_module_buffer(const std::vector<std::uint8_t> &data, const std::string &path, const std::string &args,
                                std::function<void(int, int)> done = {});
// modload's LoadModuleBuffer and StartModule: link a module without running it, then run its start routine later
std::int32_t link_module(const std::vector<std::uint8_t> &data, const std::string &path);
bool start_module(int id, const std::string &args, std::function<void(int, int)> done);
void set_trace(bool modules, bool hle);

}
