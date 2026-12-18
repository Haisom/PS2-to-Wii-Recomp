#pragma once

#include <cstdint>

namespace ps2::guest_endian {

// PS2 DMA tags and VIF command streams are little-endian byte sequences.
// Decode them explicitly: a Wii PowerPC host is big-endian.
inline std::uint16_t load16(const void *address) {
    const auto *p = static_cast<const std::uint8_t *>(address);
    return static_cast<std::uint16_t>(p[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

inline std::uint32_t load32(const void *address) {
    const auto *p = static_cast<const std::uint8_t *>(address);
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

inline std::uint64_t load64(const void *address) {
    const auto *p = static_cast<const std::uint8_t *>(address);
    return static_cast<std::uint64_t>(load32(p)) |
           (static_cast<std::uint64_t>(load32(p + 4)) << 32);
}

}  // namespace ps2::guest_endian
