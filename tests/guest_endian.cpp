#include "ps2/guest_endian.hpp"

#include <cassert>
#include <cstdint>

int main() {
    // QWC 0x1234, tag ID 5, IRQ set, and an unaligned source pointer.
    const std::uint8_t dma[] = {
        0xFF, 0x34, 0x12, 0x00, 0xD0, 0xF0, 0xDE, 0xBC, 0x9A,
        0x44, 0x33, 0x22, 0x11, 0x78, 0x56, 0x34, 0x12
    };
    const auto tag = ps2::guest_endian::load64(dma + 1);
    assert((tag & 0xFFFFu) == 0x1234u);
    assert(((tag >> 28) & 7u) == 5u);
    assert(((tag >> 31) & 1u) == 1u);
    assert(static_cast<std::uint32_t>(tag >> 32) == 0x9ABCDEF0u);
    assert(ps2::guest_endian::load16(dma + 9) == 0x3344u);
    assert(ps2::guest_endian::load32(dma + 9) == 0x11223344u);
    assert(ps2::guest_endian::load32(dma + 13) == 0x12345678u);
    const std::uint8_t zeros[8] = {};
    assert(ps2::guest_endian::load64(zeros) == 0);
    const std::uint8_t ones[8] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
    assert(ps2::guest_endian::load64(ones) == UINT64_MAX);
}
