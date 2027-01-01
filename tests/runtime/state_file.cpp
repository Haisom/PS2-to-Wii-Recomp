// A state file is the same bytes on every host (ps2/state.hpp): values, arrays, registers and containers are written as a
// little-endian host writes them and read back, and a booted machine is saved, loaded and saved again byte for byte. From
// WiiLibs' test of its own format. With a file name as its argument it only saves the machine there, for
// tests/check_runtime.sh to compare the files of two hosts.
#include "ps2/cpu.hpp"
#include "ps2/memory.hpp"
#include "ps2/state.hpp"
#include "ps2/system.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;
int g_failures = 0;

void check(bool ok, const char *what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    ++g_failures;
}

struct Memory final : ps2::state::Stream {
    explicit Memory(bool saving) : Stream(saving) { set_version(~0u); }
    Bytes data;
    std::size_t at = 0;
    void bytes(void *p, std::size_t n) override {
        auto *b = static_cast<std::uint8_t *>(p);
        if (saving()) data.insert(data.end(), b, b + n);
        else if (n <= data.size() - at) std::memcpy(b, data.data() + at, n), at += n;
        else throw std::runtime_error("short");
    }
};

enum class Kind : std::uint16_t { a = 0x0102, b = 0x0A0B };
struct Sample {  // (no padding: the file has a structure's own layout)
    std::uint64_t d;
    std::uint32_t w[2];
    float f;
    std::uint16_t h;
    Kind kind;
    double g;
    std::uint8_t b[8];
};
void state_swap(Sample &v) { ps2::state::swap_fields(v.d, v.w, v.f, v.h, v.kind, v.g, v.b); }

void stream() {
    Sample v{0x0102030405060708ull, {0xA1A2A3A4u, 0xB1B2B3B4u}, 1.0f, 0x1234, Kind::b, -2.0, {1, 2, 3, 4, 5, 6, 7, 8}};
    ps2::Reg128 r{};
    for (int i = 0; i < 4; ++i) r.w[i] = 0xC0C1C2C3u + static_cast<std::uint32_t>(i) * 0x10101010u;
    std::vector<std::uint16_t> halves{0x0102, 0x0304};
    std::size_t size = 0x01020304u;
    Memory out(true);
    out.pod(v), out.pod(r), out.vec(halves), out.size(size);
    const Bytes want = {0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01, 0xA4, 0xA3, 0xA2, 0xA1, 0xB4, 0xB3, 0xB2, 0xB1, 0x00, 0x00, 0x80, 0x3F, 0x34, 0x12,
                        0x0B, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0, 1, 2, 3, 4, 5, 6, 7, 8,                                // the structure
                        0xC3, 0xC2, 0xC1, 0xC0, 0xD3, 0xD2, 0xD1, 0xD0, 0xE3, 0xE2, 0xE1, 0xE0, 0xF3, 0xF2, 0xF1, 0xF0,                    // lane 0 first
                        0x02, 0x00, 0x00, 0x00, 0x02, 0x01, 0x04, 0x03, 0x04, 0x03, 0x02, 0x01, 0x00, 0x00, 0x00, 0x00};
    check(out.data == want, "values, registers and containers are little-endian");
    Memory in(false);
    in.data = out.data;
    Sample v2{};
    ps2::Reg128 r2{};
    std::vector<std::uint16_t> halves2;
    std::size_t size2 = 0;
    in.pod(v2), in.pod(r2), in.vec(halves2), in.size(size2);
    check(std::memcmp(&v, &v2, sizeof v) == 0 && std::memcmp(&r, &r2, sizeof r) == 0 && halves == halves2 && size == size2, "they read back");
}

Bytes file(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}

void boot() { ps2::boot(0x00100000u, {"cdrom0:\\TEST.ELF;1"}); }

void machine() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "ps2-state-file";
    fs::create_directories(dir);
    const std::string a = (dir / "a.state").string(), b = (dir / "b.state").string(), c = (dir / "c.state").string();
    boot();
    check(ps2::save_state(a), "a booted machine saves");
    const Bytes first = file(a);
    check(first.size() > 32u << 20 && std::memcmp(first.data(), "PS2STATE", 8) == 0, "the file holds main memory behind its name");
    check(ps2::load_state(a) && ps2::save_state(b), "it loads and saves again");
    const Bytes second = file(b);
    std::size_t differ = 0, at = 0;
    for (std::size_t i = 0; i < first.size() && i < second.size(); ++i)
        if (first[i] != second[i] && !differ++) at = i;
    if (differ) std::printf("%zu bytes differ, the first at 0x%zX\n", differ, at);
    check(second.size() == first.size() && !differ, "the same bytes again");
    // a patch that holds every frame is in place as soon as a state from a build without it is loaded, from a file or from memory
    ps2::g_options.patches = {ps2::Patch{1, 4, 0x00200000u, 0x12345678u}};
    check(ps2::load_state(a) && ps2::ld32(0x00200000u) == 0x12345678u, "a file's state gets this build's patches");
    check(ps2::load_state(first.data(), first.size()) && ps2::ld32(0x00200000u) == 0x12345678u, "so does one in memory");
    ps2::g_options.patches.clear();
    Bytes other = first;
    other[8] = 0xFF;
    std::ofstream(c, std::ios::binary).write(reinterpret_cast<const char *>(other.data()), static_cast<std::streamsize>(other.size()));
    check(!ps2::load_state(c), "a file of another version is refused");
    std::ofstream(c, std::ios::binary).write(reinterpret_cast<const char *>(first.data()), static_cast<std::streamsize>(first.size() / 2));
    check(!ps2::load_state(c), "half a file is refused");
    fs::remove_all(dir);
}

}  // namespace

int main(int argc, char **argv) {
    if (argc > 1) {
        boot();
        return ps2::save_state(argv[1]) ? 0 : 1;
    }
    stream();
    machine();
    std::printf("state files: %d failures\n", g_failures);
    return g_failures != 0;
}
