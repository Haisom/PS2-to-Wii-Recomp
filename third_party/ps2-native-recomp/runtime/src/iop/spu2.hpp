#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace ps2::state {
class Stream;
}

namespace ps2::iop::spu2 {

void state(ps2::state::Stream &s);

void reset();
// The IOP queue that held the next sound tick was emptied (an IOP reset): the next register access schedules a new one.
void restart_ticks();
std::uint16_t *ram();
std::uint32_t read(std::uint32_t a, unsigned size);
void write(std::uint32_t a, std::uint32_t v, unsigned size);
void dma(int core, std::uint32_t madr, std::uint32_t words, bool to_spu, int channel);
void dma_stop(int core);
void dump_audio(const char *path);
void dump_voices();
// The sound lines of the F9 problem report: voices started, sound data loaded, the stream, volumes, loudness, and a
// one-line reading. Safe to call from any thread; it only reads counters the emulation thread keeps (not part of a save state).
std::string summary();
// A recording of the chip's input and a hash of its output, from now until trace_stop (spu2_trace.hpp; a run records the
// windows PS2_SPU2_TRACE_FRAMES names).
bool trace_start(const std::string &path);
void trace_stop();
// Runs the chip alone on a recording, up to max_ticks batches of it, the way it was recorded (in whole numbers or
// floats). It replaces the chip's state: reset the IOP afterwards. same() says the output, the registers read and the chip's
// state at the end (all of its memory among them) are the recorded run's.
struct ReplayResult {
    std::uint64_t first_frame = 0, ticks = 0, recorded_ticks = 0;
    std::uint32_t output = 0, recorded_output = 0, state = 0, recorded_state = 0, read_mismatches = 0;
    bool in_floats = false, complete = false;  // (complete: reached the recording's end)
    std::string error;
    bool same() const { return complete && error.empty() && !read_mismatches && ticks == recorded_ticks && output == recorded_output && state == recorded_state; }
};
ReplayResult replay(const std::uint8_t *data, std::size_t size, std::uint64_t max_ticks = ~0ull);
void set_sink(std::function<void(const std::int16_t *samples, std::size_t frames)> sink);

}
