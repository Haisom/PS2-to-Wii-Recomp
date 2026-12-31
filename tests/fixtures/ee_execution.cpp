// Host harness for the actual output of Samir Nuri and contributors'
// ps2-native-recomp EE translator. No instruction execution is mocked.
#include "units.hpp"

#include <cassert>
#include <cstdint>

void register_generated_code();
static const ps2::UnitInfo *unit;

namespace ps2 {
std::uint8_t *g_ram = nullptr;  // the program neither loads nor stores
void register_units(const UnitInfo *units, std::uint32_t count) {
    assert(count == 1 && units && units->base == 0x100000 && units->size == 4096);
    assert(units->function && units->entries && unit_entry(units->entries, units->size >> 7, 0));
    unit = units;
}
void bad_entry(Cpu &, std::uint32_t) { assert(false); }
}

int main() {
    register_generated_code();
    assert(unit);
    // High bits expose accidental 32-bit arithmetic and branch comparisons.
    constexpr std::uint64_t value = 0x12345678ffffffffULL;
    for (unsigned path = 0; path < 2; ++path) {
        ps2::Cpu cpu{};
        cpu.pc = unit->base;
        cpu.budget = 100;
        cpu.r[4].d[0] = value;
        cpu.r[5].d[0] = std::uint64_t{path} << 32;
        cpu.r[31].w[0] = 0x200000;
        unit->function(cpu, ps2::unit_entry(unit->entries, unit->size >> 7, 0), 0);
        assert(cpu.r[2].d[0] == value + (path == 0 ? 8 : 14));
        assert(cpu.pc == 0x200000 && cpu.r[4].d[0] == value);
    }
}
