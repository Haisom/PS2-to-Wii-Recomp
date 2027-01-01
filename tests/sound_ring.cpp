#include "ps2wii/sound_ring.hpp"

#include <cassert>
#include <cstdint>
#include <thread>
#include <vector>

namespace {

std::vector<std::int16_t> ramp(std::uint32_t first, std::uint32_t frames) {
    std::vector<std::int16_t> out;
    for (std::uint32_t i = 0; i < frames; ++i) {
        out.push_back(static_cast<std::int16_t>(first + i));
        out.push_back(static_cast<std::int16_t>(~(first + i)));
    }
    return out;
}

}  // namespace

int main() {
    // Short of sound: what is there comes first, silence follows and is counted.
    ps2wii::SoundRing<8> ring;
    std::int16_t out[32];
    ring.put(ramp(1, 3).data(), 3);
    assert(ring.take(out, 5) == 3);
    for (int i = 0; i < 3; ++i) assert(out[i * 2] == 1 + i && out[i * 2 + 1] == static_cast<std::int16_t>(~(1 + i)));
    for (int i = 6; i < 10; ++i) assert(out[i] == 0);
    auto counts = ring.counts();
    assert(counts.missing == 2 && counts.dropped == 0);

    // Too much sound: the ring keeps the oldest frames, across its end, and counts what it dropped.
    ring.put(ramp(100, 11).data(), 11);
    assert(ring.take(out, 8) == 8);
    for (int i = 0; i < 8; ++i) assert(out[i * 2] == 100 + i);
    counts = ring.counts();
    assert(counts.missing == 0 && counts.dropped == 3);
    assert(ring.counts().dropped == 0);

    // Two threads: every frame taken is the next one put, channels together, whatever the timing.
    static ps2wii::SoundRing<64> shared;
    constexpr std::uint32_t kFrames = 200000;
    std::uint32_t put = 0;
    std::thread writer([&] {
        while (put < kFrames) {
            const auto samples = ramp(put, 32);
            shared.put(samples.data(), 32);
            put += 32 - shared.counts().dropped;
        }
    });
    std::uint32_t next = 0;
    std::int16_t block[34];
    while (next < kFrames) {
        const std::uint32_t got = shared.take(block, 17);
        for (std::uint32_t i = 0; i < got; ++i, ++next) {
            assert(block[i * 2] == static_cast<std::int16_t>(next));
            assert(block[i * 2 + 1] == static_cast<std::int16_t>(~next));
        }
        if (!got) std::this_thread::yield();
    }
    writer.join();
}
