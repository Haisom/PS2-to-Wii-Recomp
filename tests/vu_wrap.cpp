// Synthetic programs for Samir Nuri and contributors' ps2-native-recomp VU translator.
#include "vurecomp_gen.hpp"

#include <cassert>
#include <cstdint>
#include <vector>

int main(int argc, char **argv) {
    using namespace ps2::vurecomp;
    assert(argc == 2);
    constexpr std::uint32_t nop = 0x8000033c, upper = 0x2ff, end = 0x40000000;
    constexpr auto increment = (0x08u << 25) | (1u << 16) | (1u << 11) | 1u;
    std::vector<Input> inputs;
    for (int unit : {0, 1}) {
        const auto size = unit ? 16384u : 4096u;
        Input in{0, size - 8, std::vector<std::uint8_t>(size), unit};
        const auto pair = [&](unsigned pc, std::uint32_t low, std::uint32_t high) {
            for (unsigned i = 0; i < 4; ++i) {
                in.code[pc + i] = static_cast<std::uint8_t>(low >> (8 * i));
                in.code[pc + 4 + i] = static_cast<std::uint8_t>(high >> (8 * i));
            }
        };
        const auto save = [&] {
            in.key = input_key(in);
            in.order = inputs.size() + 1;
            inputs.push_back(in);
        };
        // An E bit at the last pair still executes its delay pair at zero.
        pair(size - 8, nop, upper | end);
        pair(0, increment, upper);
        save();
        // Ordinary fallthrough across zero, followed by an E bit.
        pair(size - 8, increment, upper);
        pair(0, increment, upper | end);
        pair(8, increment, upper);
        save();
        if (unit == 1) {
            // A taken branch at the boundary still executes the pair at zero.
            pair(size - 8, (0x20u << 25) | 2u, upper);
            pair(0, increment, upper);
            pair(8, increment, upper);
            pair(16, increment, upper | end);
            pair(24, nop, upper);
            save();
            // The only backward edge in sorted address order is the wrap.
            // Branch from address zero to the final pair and repeat.
            pair(size - 8, increment, upper);
            pair(0, (0x20u << 25) | 0x7feu, upper);
            pair(8, nop, upper);
            save();
        }
    }
    const auto result = generate_files(inputs, argv[1], 0, 16, false, true);
    assert(!result.skipped && result.programs == inputs.size());
    for (unsigned i = 0; i < inputs.size(); ++i) assert(result.keys[i] == inputs[i].key);
}
