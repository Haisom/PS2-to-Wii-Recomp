#pragma once

#include <cstdint>
#include <cstring>
#include <string_view>

namespace ps2wii {

// Private diagnostic inputs. Time advances with guest VBlanks, regardless of
// how often the Wii polls its controllers or copies a picture.
class ButtonProbe {
    struct Pulse {
        std::uint32_t start, end, mask;
    };
    Pulse pulses[8]{};
    unsigned count{};
public:
    bool decode(const std::uint8_t *data, std::size_t size, std::string_view boot) {
        count = 0;
        if (size < 5 || std::memcmp(data, "P2B1", 4) || !data[4] || data[4] > 8 ||
            boot.empty() || boot.size() > 255 || size != 5u + 6u * data[4] + boot.size() ||
            std::memcmp(data + size - boot.size(), boot.data(), boot.size())) return false;
        for (unsigned i = 0; i < data[4]; ++i) {
            const auto *p = data + 5 + 6 * i;
            const auto start = (std::uint32_t(p[0]) << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
            if (!start || start >= 1000000 || !p[4] || p[4] > 60 || p[5] >= 16 ||
                (i && start <= pulses[i - 1].end)) return false;
            pulses[i] = {start, start + p[4], 1u << p[5]};
        }
        count = data[4];
        return true;
    }

    std::uint32_t buttons(std::uint32_t frame) const {
        for (unsigned i = 0; i < count; ++i) {
            if (frame < pulses[i].start) break;
            if (frame < pulses[i].end) return pulses[i].mask;
        }
        return 0;
    }
};

} // namespace ps2wii
