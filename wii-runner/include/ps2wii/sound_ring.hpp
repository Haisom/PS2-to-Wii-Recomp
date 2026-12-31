#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace ps2wii {

// Stereo 16-bit frames on their way from the emulated sound chip to the Wii's audio output. One thread puts, one reader
// (an interrupt handler may be it) takes. Neither ever waits. When the game runs slower than the console the reader gets
// silence for the frames that are missing. When it runs ahead, the frames that do not fit are dropped. Both are counted.
template <std::uint32_t Frames>
class SoundRing {
    static_assert(Frames && !(Frames & (Frames - 1)), "the ring's size must be a power of two");

public:
    struct Counts {
        std::uint32_t missing, dropped;
    };

    void put(const std::int16_t *samples, std::size_t frames) {
        const std::uint32_t put = put_.load(std::memory_order_relaxed);
        const std::uint32_t room = Frames - (put - got_.load(std::memory_order_acquire));
        if (frames > room) {
            dropped_.fetch_add(static_cast<std::uint32_t>(frames) - room, std::memory_order_relaxed);
            frames = room;
        }
        const auto count = static_cast<std::uint32_t>(frames);
        const std::uint32_t at = put & (Frames - 1), head = count < Frames - at ? count : Frames - at;
        std::memcpy(&samples_[at * 2], samples, head * 4u);
        std::memcpy(&samples_[0], samples + head * 2, (count - head) * 4u);
        put_.store(put + count, std::memory_order_release);
    }

    // Fills all of `out`. Returns how many of its frames were sound.
    std::uint32_t take(std::int16_t *out, std::uint32_t frames) {
        const std::uint32_t got = got_.load(std::memory_order_relaxed);
        const std::uint32_t ready = put_.load(std::memory_order_acquire) - got;
        const std::uint32_t count = ready < frames ? ready : frames;
        const std::uint32_t at = got & (Frames - 1), head = count < Frames - at ? count : Frames - at;
        std::memcpy(out, &samples_[at * 2], head * 4u);
        std::memcpy(out + head * 2, &samples_[0], (count - head) * 4u);
        if (count < frames) {
            std::memset(out + count * 2, 0, (frames - count) * 4u);
            missing_.fetch_add(frames - count, std::memory_order_relaxed);
        }
        got_.store(got + count, std::memory_order_release);
        return count;
    }

    // The frames missing and dropped since the last call.
    Counts counts() {
        return {missing_.exchange(0, std::memory_order_relaxed), dropped_.exchange(0, std::memory_order_relaxed)};
    }

private:
    std::array<std::int16_t, Frames * 2u> samples_{};
    // Free-running positions. Their difference is right across the wrap at 2^32.
    std::atomic<std::uint32_t> put_{0}, got_{0}, missing_{0}, dropped_{0};
};

}  // namespace ps2wii
