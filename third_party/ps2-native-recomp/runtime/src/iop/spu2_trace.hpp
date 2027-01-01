#pragma once

// spu2.cpp's record of what goes into the sound chip and comes out of it, for checking and timing the mixer without a
// game. From WiiLibs.
//
// PS2_AUDIO_HASH=<file>: FNV-1a of every output sample (its 16 bits, low byte first, so the same on either byte order), a
// line each second of sound: two builds or two hosts compared by comparing two short files.
//
// PS2_SPU2_TRACE=<prefix> with PS2_SPU2_TRACE_FRAMES=<a>-<b>[,<c>-<d>...]: for each window of frames, <prefix>.<a>.bin
// holds the chip's state at the first tick of frame a and then every call into the chip until frame b (register reads
// and writes, DMA, ticks, with the IOP memory each one reads). spu2::replay runs the chip alone on it.

#include "iop.hpp"
#include "ps2/os.hpp"
#include "ps2/state.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

namespace ps2::iop::spu2::trace {

inline constexpr char kMagic[9] = "SPU2TRC2";

struct Fnv {
    std::uint32_t h = 2166136261u;
    void byte(std::uint32_t v) { h = (h ^ (v & 0xFFu)) * 16777619u; }
    void samples(const std::int16_t *s, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i) {
            byte(static_cast<std::uint16_t>(s[i]));
            byte(static_cast<std::uint16_t>(s[i]) >> 8);
        }
    }
};

// little-endian on every host
struct Bytes {
    std::vector<std::uint8_t> b;
    void u8(std::uint32_t v) { b.push_back(static_cast<std::uint8_t>(v)); }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) u8(v >> (i * 8));
    }
    void u64(std::uint64_t v) {
        u32(static_cast<std::uint32_t>(v));
        u32(static_cast<std::uint32_t>(v >> 32));
    }
};

struct Reader {
    const std::uint8_t *p, *end;
    void need(std::size_t n) const {
        if (static_cast<std::size_t>(end - p) < n) throw std::runtime_error("the trace is cut short");
    }
    std::uint32_t u8() {
        need(1);
        return *p++;
    }
    std::uint32_t u32() {
        need(4);
        const std::uint32_t v = p[0] | p[1] << 8 | p[2] << 16 | static_cast<std::uint32_t>(p[3]) << 24;
        p += 4;
        return v;
    }
    std::uint64_t u64() {
        const std::uint64_t lo = u32();
        return lo | static_cast<std::uint64_t>(u32()) << 32;
    }
};

// The chip's state (spu2::state's form) into a file, out of one, or only into a hash.
struct FileOut final : ps2::state::Stream {
    explicit FileOut(std::FILE *f) : Stream(true), file(f) {}
    void bytes(void *data, std::size_t size) override { std::fwrite(data, 1, size, file); }
    std::FILE *file;
};
struct HashOut final : ps2::state::Stream {
    HashOut() : Stream(true) {}
    void bytes(void *data, std::size_t size) override {
        for (std::size_t i = 0; i < size; ++i) hash.byte(static_cast<const std::uint8_t *>(data)[i]);
    }
    Fnv hash;
};
struct ReaderIn final : ps2::state::Stream {
    explicit ReaderIn(Reader &r) : Stream(false), from(r) { set_version(~0u); }
    void bytes(void *data, std::size_t size) override {
        from.need(size);
        std::memcpy(data, from.p, size);
        from.p += size;
    }
    Reader &from;
};

struct Window {
    std::uint64_t from, to;
};

struct Recorder {
    std::FILE *file = nullptr;  // the window being recorded
    bool replaying = false;
    Fnv output;  // of the window, or of the replay
    std::uint64_t ticks = 0, to = 0, frame = ~0ull;
    int depth = 0;
    Bytes call, before;  // a call's record, and the memory it read, which goes ahead of it
    std::string prefix;
    std::vector<Window> windows;
    std::size_t next = 0;
    std::FILE *hash_file = nullptr;  // PS2_AUDIO_HASH
    Fnv all;
    std::uint64_t frames = 0;

    bool watching() const { return file || replaying || hash_file; }

    void from_environment() {
        if (const std::string path = os::env("PS2_AUDIO_HASH"); !path.empty()) hash_file = os::open(path, "w");
        prefix = os::env("PS2_SPU2_TRACE");
        const std::string list = os::env("PS2_SPU2_TRACE_FRAMES");
        if (prefix.empty()) return;
        for (const char *at = list.c_str(); *at;) {
            char *end = nullptr;
            const unsigned long long a = std::strtoull(at, &end, 10);
            if (end == at || *end != '-') break;
            const unsigned long long b = std::strtoull(end + 1, &end, 10);
            if (b > a) windows.push_back(Window{a, b});
            if (*end != ',') break;
            at = end + 1;
        }
    }

    void write(Bytes &o) {
        std::fwrite(o.b.data(), 1, o.b.size(), file);
        o.b.clear();
    }

    // the IOP memory a call is about to read
    void reads(std::uint32_t madr, std::uint32_t bytes) {
        if (!file) return;
        before.u8('M');
        before.u32(madr);
        before.u32(bytes);
        for (std::uint32_t i = 0; i < bytes; ++i) before.u8(*ram_ptr(madr + i));
    }

    // one batch of the chip's output
    void take(const std::int16_t *out, unsigned count) {
        if (file || replaying) {
            output.samples(out, count * 2);
            ++ticks;
        }
        if (hash_file) {
            all.samples(out, count * 2);
            frames += count;
            if (frames % 48000 < count) {
                std::fprintf(hash_file, "second %llu out %08x\n", static_cast<unsigned long long>(frames / 48000), all.h);
                std::fflush(hash_file);
            }
        }
    }
};

// A call into the chip from outside. What the chip does to itself within one is not recorded: a replay does it again.
class Call {
public:
    Call(Recorder &r, char kind) : r_(r), counted_(r.file != nullptr) {
        if (!counted_) return;
        on = r_.depth++ == 0;
        if (on) r_.call.u8(static_cast<std::uint8_t>(kind));
    }
    ~Call() {
        if (!counted_ || --r_.depth != 0 || !r_.file) return;
        r_.write(r_.before);
        r_.write(r_.call);
    }
    Call(const Call &) = delete;
    Call &operator=(const Call &) = delete;
    bool on = false;

private:
    Recorder &r_;
    bool counted_;
};

}
