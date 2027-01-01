// The sound chip without a game: a made-up program of voices (every envelope phase, volume sweeps, noise, loops and ends),
// reverb, streamed music and interrupt addresses, drawn from a fixed seed. What comes out is held against hashes, the
// same on either byte order, and its recording (spu2_trace.hpp) must replay to the same output, registers and memory,
// for the whole-number mixer and the one in floats.
//
//   spu2_replay <trace.bin> [<times>]    replays a recording made from a game (PS2_SPU2_TRACE) and times it
#include "iop/iop.hpp"
#include "iop/kernel.hpp"
#include "iop/spu2.hpp"
#include "ps2/os.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {
namespace iop = ps2::iop;
namespace spu2 = ps2::iop::spu2;

// (one draw to an expression: the order of two is the compiler's choice, and the hashes are for every compiler)
std::uint32_t g_seed = 1;
std::uint32_t rnd(std::uint32_t below) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return (g_seed >> 8) % below;
}

constexpr std::uint32_t kBase = 0x1F900000u;
constexpr std::uint32_t kTick = 32 * 768;  // one batch, in the IOP's cycles

void reg(int core, std::uint32_t off, std::uint32_t v) { spu2::write(kBase + static_cast<std::uint32_t>(core) * 0x400u + off, v & 0xFFFFu, 2); }
void address(int core, std::uint32_t off, std::uint32_t v) {
    reg(core, off, v >> 16);
    reg(core, off + 2, v);
}
void master(int core, std::uint32_t off, std::uint32_t v) { spu2::write(kBase + 0x760u + static_cast<std::uint32_t>(core) * 0x28u + off, v, 2); }

// Blocks of random samples, some ending and some looping.
void upload(int core, std::uint32_t to, std::uint32_t blocks) {
    constexpr std::uint32_t from = 0x40000u;
    for (std::uint32_t b = 0; b < blocks; ++b) {
        std::uint8_t *at = iop::ram_w(from + b * 16, 16);
        const std::uint32_t filter = rnd(5), shift = rnd(13);
        at[0] = static_cast<std::uint8_t>(filter << 4 | shift);
        at[1] = static_cast<std::uint8_t>(b + 1 == blocks ? (rnd(4) ? 3 : 1) : rnd(6) ? 0 : 4);
        for (int i = 2; i < 16; ++i) at[i] = static_cast<std::uint8_t>(rnd(256));
    }
    address(core, 0x1A8, to);
    spu2::dma(core, from, blocks * 4, true, -1);
}

void setup() {
    for (int c = 0; c < 2; ++c) {
        address(c, 0x19C, 0x900u + static_cast<std::uint32_t>(c) * 0x1700u);
        reg(c, 0x19A, 0xC000u | 0x80u | 0x40u | rnd(64) << 8);  // on, effects, interrupts, the noise's clock
        for (std::uint32_t i = 0; i < 2; ++i) {
            master(c, i * 2, 0x3000 + rnd(0x0FFF));
            master(c, 4 + i * 2, 0x2000 + rnd(0x1000));
            master(c, 8 + i * 2, 0x5000);
            master(c, 12 + i * 2, 0x4000 + rnd(0x3000));
        }
        // a reverb of 0x4000 words, its 22 places within it and its 10 volumes
        address(c, 0x2E0, 0xEC000u - static_cast<std::uint32_t>(c) * 0x10000u);
        reg(c, 0x33C, c ? 0xD : 0xE);
        for (std::uint32_t i = 0; i < 22; ++i) address(c, 0x2E4 + i * 4, i < 2 ? 16 + rnd(200) : 300 + rnd(0x3C00));
        for (std::uint32_t i = 0; i < 10; ++i) master(c, 0x14 + i * 2, rnd(0x10000));
        for (std::uint32_t off = 0x188; off <= 0x194; off += 4) {
            reg(c, off, rnd(0x10000));
            reg(c, off + 2, rnd(0x100));
        }
        reg(c, 0x198, 0x0FFF);
        upload(c, 0x10000u + static_cast<std::uint32_t>(c) * 0x10000u, 400);
    }
}

void voice(int core, std::uint32_t v) {
    const std::uint32_t at = v * 16;
    reg(core, at + 0, rnd(5) ? rnd(0x8000) : 0x8000u | rnd(0x8000));
    reg(core, at + 2, rnd(5) ? rnd(0x8000) : 0x8000u | rnd(0x8000));
    reg(core, at + 4, rnd(8) ? 0x200 + rnd(0x2000) : rnd(0x10000));
    reg(core, at + 6, rnd(0x10000));
    reg(core, at + 8, rnd(3) ? rnd(0x10000) : 0x1FC0u | rnd(32));  // (one in three holds its level)
    address(core, 0x1C0 + v * 12, 0x10000u + static_cast<std::uint32_t>(core) * 0x10000u + rnd(390) * 8);
    reg(core, v < 16 ? 0x1A0 : 0x1A2, 1u << (v % 16));
}

// `batches` batches with something written between them: notes, key offs, music, a moved interrupt address.
void play(unsigned batches) {
    for (unsigned n = 0; n < batches; ++n) {
        const int c = static_cast<int>(rnd(2));
        if (!rnd(3)) voice(c, rnd(24));
        if (!rnd(4)) {
            const std::uint32_t off = rnd(3) ? 0x1A4 : 0x1A6;
            reg(c, off, 1u << rnd(16));
        }
        if (!rnd(40)) reg(c, 0x184, 1u << rnd(16));  // noise
        if (!rnd(50)) {
            const std::uint32_t to = 0x18000u + static_cast<std::uint32_t>(c) * 0x10000u + rnd(64) * 8;
            upload(c, to, 1 + rnd(16));
        }
        if (!rnd(60)) {  // the interrupt again, somewhere else: in the rings, the music or the samples
            const std::uint32_t places[] = {rnd(0x2800), 0x2000 + rnd(0x800), 0x10000 + rnd(0x2000)};
            reg(c, 0x19A, 0xC080u);
            address(c, 0x19C, places[rnd(3)]);
            reg(c, 0x19A, 0xC0C0u | rnd(64) << 8);
        }
        if (n % 16 == 0) {  // music: 512 frames in two blocks, for one core at a time and sometimes with a gap
            const int m = (n / 256) % 2;
            reg(m, 0x1B0, 1u << m);
            if (rnd(12)) {
                const std::uint32_t from = 0x80000u + rnd(16) * 0x800u;
                for (std::uint32_t i = 0; i < 0x800; i += 2) ps2::store<std::uint16_t>(iop::ram_w(from + i, 2), static_cast<std::uint16_t>(rnd(0x10000)));
                spu2::dma(m, from, 0x200, true, -1);
            }
        }
        spu2::read(kBase + static_cast<std::uint32_t>(c) * 0x400u + 0x340u, 4);              // ENDX
        spu2::read(kBase + static_cast<std::uint32_t>(c) * 0x400u + rnd(24) * 16 + 10u, 2);  // a voice's level
        iop::run(static_cast<std::uint64_t>(kTick) * 8);
    }
}

std::vector<std::uint8_t> file(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
}

int g_failures = 0;
void check(bool ok, const char *what) {
    if (ok) return;
    ++g_failures;
    std::printf("FAIL: %s\n", what);
}

spu2::ReplayResult record(bool floats, std::uint32_t seed) {
    ps2::os::set_env("PS2_SPU2_FLOAT", floats ? "1" : "0");
    ps2::os::set_env("PS2_SPU2_MIX", "1");
    g_seed = seed;
    iop::reset();
    setup();
    play(200);
    const std::string path = floats ? "spu2-floats.bin" : "spu2-whole.bin";
    check(spu2::trace_start(path), "a recording starts in the middle of the sound");
    play(1500);
    spu2::trace_stop();
    const std::vector<std::uint8_t> data = file(path);
    spu2::ReplayResult r = spu2::replay(data.data(), data.size());
    std::printf("%s: %llu batches, output %08x state %08x, replayed %08x %08x, %u registers read otherwise %s\n", path.c_str(), static_cast<unsigned long long>(r.ticks),
                r.recorded_output, r.recorded_state, r.output, r.state, r.read_mismatches, r.error.c_str());
    check(r.same(), "the recording replays to the same sound, registers and memory");
    check(r.in_floats == floats && r.ticks >= 1400, "it holds the mixer and the batches asked for");
    const spu2::ReplayResult part = spu2::replay(data.data(), data.size(), 100);
    check(part.ticks == 100 && !part.complete && part.error.empty(), "a part of it can be replayed");
    const spu2::ReplayResult cut = spu2::replay(data.data(), data.size() - 20);
    check(!cut.complete && !cut.error.empty(), "one cut short is refused");
    std::remove(path.c_str());
    return r;
}

int replay_files(int argc, char **argv) {
    const int times = argc > 2 ? std::max(1, std::atoi(argv[2])) : 1;
    iop::reset();
    const std::vector<std::uint8_t> data = file(argv[1]);
    double best = 1e9;
    spu2::ReplayResult r;
    for (int i = 0; i < times; ++i) {
        const auto t0 = std::chrono::steady_clock::now();
        r = spu2::replay(data.data(), data.size());
        best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    }
    std::printf("%s: from frame %llu, %llu batches in %s, output %08x state %08x: %s%s, %.3f ms at best\n", argv[1], static_cast<unsigned long long>(r.first_frame),
                static_cast<unsigned long long>(r.ticks), r.in_floats ? "floats" : "whole numbers", r.output, r.state, r.same() ? "the recorded run's" : "NOT the recorded run's ",
                r.error.c_str(), best * 1000.0);
    return r.same() ? 0 : 1;
}
}

int main(int argc, char **argv) {
    if (argc > 1) return replay_files(argc, argv);
    const spu2::ReplayResult whole = record(false, 1);
    check(whole.recorded_output == 0x293291eau && whole.recorded_state == 0x7e8a946bu, "the sound is the one written down here");
    record(true, 1);
    std::printf("spu2_replay: %d failures\n", g_failures);
    return g_failures ? 1 : 0;
}
