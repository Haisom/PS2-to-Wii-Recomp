// DMA fixture adapted from Haisom's PR #3 (5feaff7). Exercise the actual
// ps2-native-recomp VIF decoder from Samir Nuri and contributors. Only the
// service boundaries are replaced. No Wii SDK, disc or firmware is needed.
#include "ps2/memory.hpp"
#include "ps2/system.hpp"
#include "dmac.hpp"
#include "gs/gif.hpp"
#include "gs/gs.hpp"
#include "gs/queue.hpp"
#include "hw.hpp"
#include "vif.hpp"
#include "vu_micro.hpp"

#include <array>
#include <bit>
#include <cassert>
#include <cstdint>
#include <cstring>

static_assert(std::endian::native == std::endian::big && sizeof(void *) == 4);
#if !defined(PS2WII_WII) || defined(NDEBUG)
#error This fixture requires the Wii memory helpers and enabled assertions
#endif

namespace {
using byte = std::uint8_t;
using word = std::uint32_t;
std::array<byte, 16> forwarded{};
unsigned uploads, packets;
}

namespace ps2 {
alignas(64) byte g_vu0_mem[4096], g_vu1_mem[16384];
alignas(64) byte g_vu0_code[4096], g_vu1_code[16384];
std::uint64_t frame_count() { return 0; }
bool g_frame_not_drawn = false;
namespace hw { void intc_raise(unsigned) { assert(false); } }
namespace dmac { word read(word) { assert(false); return 0; } }
namespace vu {
void run(int, word) { assert(false); }
word tpc(int) { assert(false); return 0; }
void set_tops(word, word) { assert(false); }
void code_changed(int unit, word first, word last) { assert(unit == 1 && first <= last); ++uploads; }
}
namespace gs {
int download_left() { assert(false); return 0; }
std::vector<byte> trip_fetch(const TripTicket &) { assert(false); return {}; }
namespace queue {
Role &role() { static Role r = Role::Emulation; return r; }
bool vu_active() { return false; }
Ring &vu() { static Ring ring; return ring; }
void Ring::post(Type, word, word, const void *, word) { assert(false); }
}
}
namespace gif {
void set_path3_masked(bool) { assert(false); }
void scan_signals(int, const byte *, word) { assert(false); }
void transfer_ticket(int, const gs::TripTicket &, word) { assert(false); }
void transfer(int path, const byte *data, word count) {
    assert(path == 2 && count == 1);
    std::memcpy(forwarded.data(), data, forwarded.size());
    ++packets;
}
}
}

int main() {
    using namespace ps2;
    // Unaligned DMA tag followed by the two tag-transfer words. The first
    // VIF word is a signed V4-8 UNPACK. The second supplies its four lanes.
    alignas(8) const byte dma[] = {
        0xff, 0x34,0x12,0,0xd0, 0xf0,0xde,0xbc,0x9a,
        0,0,1,0x6e, 0x80,0x7f,0xff,0x01
    };
    auto tag = load<std::uint64_t>(dma + 1);
    assert((tag & 0xffffu) == 0x1234 && ((tag >> 28) & 7) == 5);
    assert(((tag >> 31) & 1) && (tag >> 32) == 0x9abcdef0);
    byte saved[10]{};
    store(saved + 1, tag);
    assert(!saved[0] && !saved[9] && std::memcmp(saved + 1, dma + 1, 8) == 0);

    word tte[2];
    std::memcpy(tte, dma + 9, sizeof tte);
    vif::transfer_words(1, tte, 2);
    const byte lanes[] = {0x80,255,255,255, 0x7f,0,0,0, 255,255,255,255, 1,0,0,0};
    assert(std::memcmp(g_vu1_mem, lanes, sizeof lanes) == 0);

    // A V4-16 UNPACK split across two DMA transfers must wait for its last
    // word. MPG then sends two untouched words to the VU instruction memory.
    alignas(4) const byte stream[] = {
        0,0,0,0, 0,0,0,0, 1,0x40,1,0x6d, 0x34,0x12,0xcd,0xab,
        0xff,0xff,0x01,0x80, 2,0,1,0x4a, 0x11,0x22,0x33,0x44, 0x55,0x66,0x77,0x88
    };
    vif::transfer(1, stream, 1);
    assert(vif::read(1, 0x60) == 1 && (vif::read(1, 0) & 3) == 1);
    vif::transfer(1, stream + 16, 1);
    const byte halves[] = {0x34,0x12,0,0, 0xcd,0xab,0,0, 255,255,0,0, 1,0x80,0,0};
    assert(std::memcmp(g_vu1_mem + 16, halves, sizeof halves) == 0);
    assert(uploads == 1 && std::memcmp(g_vu1_code + 16, stream + 24, 8) == 0);

    // DIRECT consumes a scalar header and forwards raw bytes across the split.
    alignas(4) const byte direct[] = {
        0,0,0,0, 0,0,0,0, 0,0,0,0, 1,0,0,0x50,
        0,1,2,3, 4,5,6,7, 8,9,10,11, 12,13,14,15
    };
    vif::transfer(1, direct, 1);
    assert(packets == 0 && (vif::read(1, 0) & 3) == 1);
    vif::transfer(1, direct + 16, 1);
    assert(packets == 1 && std::memcmp(forwarded.data(), direct + 16, 16) == 0);
    assert((vif::read(1, 0) & 3) == 0);
}
