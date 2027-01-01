#include "iop.hpp"
#include "kernel.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace ps2::iop {

// Each entry is compared with the word in memory before it runs, so a write needs no note here (the interpreter's blocks do).
void ram_written(std::uint32_t, std::uint32_t) {}


alignas(64) std::uint8_t g_ram[kRamSize + 16];
Cpu g_cpu;

namespace {
const NativeInstructionEntry *g_native_instructions = nullptr;
std::size_t g_native_instruction_count = 0;
bool g_native_registration_attempted = false;
bool g_native_table_invalid = false;

std::uint32_t instruction_key(std::uint32_t pc) { return phys(pc) & (kRamSize - 1u); }

void stop_untranslated(Cpu &c, std::int64_t &budget, const char *why) {
    char reason[160];
    const bool in_ram = phys(c.pc) < 0x00800000u && !(c.pc & 3u);
    if (in_ram)
        std::snprintf(reason, sizeof reason, "IOP AOT: %s at 0x%08X (word 0x%08X)", why, c.pc, ram32(c.pc));
    else
        std::snprintf(reason, sizeof reason, "IOP AOT: %s at 0x%08X", why, c.pc);
    // A failed module thread cannot complete its callers' outstanding RPCs.
    // Stop the entire run and keep the first failure available to the runner.
    if (!ps2::halted()) {
        ps2::halt(reason);
        if (in_ram && !g_native_table_invalid && ps2::g_options.on_iop_code)
            ps2::g_options.on_iop_code(c.pc, g_ram, kRamSize);
    }
    kernel::fault(reason);
    if (kernel::in_interrupt()) kernel::g_nested_done = true;
    budget = 0;
}
}

bool register_native_instructions(const NativeInstructionEntry *entries, std::size_t count) {
    if (g_native_registration_attempted || (!entries && count) || count > kRamSize / 4) {
        g_native_table_invalid = true;
        return false;
    }
    g_native_registration_attempted = true;
    std::uint32_t previous_pc = 0, previous_word = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (!entries[i].execute || (entries[i].pc & 3u) || phys(entries[i].pc) >= 0x00800000u) {
            g_native_table_invalid = true;
            return false;
        }
        const std::uint32_t key = instruction_key(entries[i].pc);
        if (i && (key < previous_pc || (key == previous_pc && entries[i].word <= previous_word))) {
            g_native_table_invalid = true;
            return false;
        }
        previous_pc = key;
        previous_word = entries[i].word;
    }
    g_native_instructions = entries;
    g_native_instruction_count = count;
    return true;
}

// Strict Wii builds deliberately have no IOP instruction interpreter. This
// dispatcher calls only generated Wii-native instruction functions. Until a
// PC is registered, execution is reported and the guest thread is stopped.
void execute(Cpu &c, std::int64_t &budget_out) {
    // Runtime-created HLE stubs are service calls, not guest MIPS code. Keep
    // this direct service bridge so the strict path can call native Wii-side
    // implementations without registering or interpreting the synthetic word.
    const std::uint32_t p = phys(c.pc);
    if (g_native_table_invalid) return stop_untranslated(c, budget_out, "invalid native table");
    if (c.pc & 3u) return stop_untranslated(c, budget_out, "unaligned instruction");
    if (p < 0x00800000u) {
        const std::uint32_t word = ram32(c.pc);
        if ((word >> 26) == kHleOpcode) {
            if (budget_out-- <= 0) return;
            c.pc = c.r[31];
            c.npc = c.pc + 4;
            c.r[0] = 0;
            call_hle(c, word & 0x03FFFFFFu);
            c.r[0] = 0;
            return;
        }
    }
    if (g_native_instructions && p < 0x00800000u) {
        const std::uint32_t key = instruction_key(c.pc);
        const std::uint32_t word = ram32(c.pc);
        const auto *end = g_native_instructions + g_native_instruction_count;
        const auto *entry = std::lower_bound(g_native_instructions, end, std::pair{key, word}, [](const auto &item, const auto &address_word) {
            const std::uint32_t item_pc = phys(item.pc) & (kRamSize - 1u);
            return item_pc != address_word.first ? item_pc < address_word.first : item.word < address_word.second;
        });
        if (entry != end && instruction_key(entry->pc) == key && entry->word == word) {
            entry->execute(c, budget_out);
            return;
        }
        const auto *at_pc = std::lower_bound(g_native_instructions, end, key,
                                             [](const auto &item, std::uint32_t address) { return (phys(item.pc) & (kRamSize - 1u)) < address; });
        if (at_pc != end && instruction_key(at_pc->pc) == key) {
            return stop_untranslated(c, budget_out, "uncompiled instruction variant");
        }
    }
    stop_untranslated(c, budget_out, p < 0x00800000u ? "missing native instruction" : "outside IOP RAM");
}

}

