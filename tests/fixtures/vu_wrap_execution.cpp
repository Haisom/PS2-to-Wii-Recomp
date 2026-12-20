// Execute the generated C++ directly. A fallback or a native hop is unexpected.
#include "ps2/vu_ops.hpp"

#include <cassert>
#include <cstdio>

void register_generated_vu();
namespace {
const ps2::vu::Program *table;
std::uint32_t current;
std::atomic<bool> stop{false};
}

namespace ps2::vu {
const std::atomic<bool> *g_stop = &stop;
bool stopped() { return stop.load(); }
std::uint32_t entry() { return current; }
void interpret(int unit, std::uint32_t pc) {
    std::fprintf(stderr, "Unexpected VU%d dispatch to %u at the memory boundary\n", unit, pc);
    assert(false);
}
void register_programs(const Program *programs, std::uint32_t count) {
    assert(count == 6);
    table = programs;
}
}

int main() {
    register_generated_vu();
    alignas(16) std::uint8_t memory[16384]{};
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned mask = i < 2 ? 4095 : 16383;
        assert(table[i].unit == (i < 2 ? 0 : 1));
        for (auto start : {mask - 7, 0x100u}) {
            if (i < 2 && start == 0x100u) continue;  // VU0 uses fixed addresses.
            current = start;
            ps2::Vu0Regs regs{};
            table[i].function(regs, memory);
            assert(regs.vi[1] == (i % 2 ? 3 : 1));
            assert(regs.tpc == ((start + (i % 2 ? 24 : 16)) & mask));
        }
    }
    current = 16376;
    ps2::Vu0Regs branch{};
    table[4].function(branch, memory);
    assert(branch.vi[1] == 2 && branch.tpc == 32);
    stop.store(true);
    ps2::Vu0Regs regs{};
    table[5].function(regs, memory);
    assert(regs.vi[1] == 256);  // honor the normal loop cancellation interval
}
