// The memory card through a storage of the host's (ps2/memcard.hpp) answers a game's commands as the card in memory does, and
// leaves the same image: the same reads, writes and erases, sent as the card driver sends them, in two processes (a card is
// opened once per run).
#include "iop/sio2.hpp"
#include "ps2/memcard.hpp"
#include "ps2/system.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;
namespace sio2 = ps2::iop::sio2;

class FileStorage final : public ps2::MemcardStorage {
public:
    explicit FileStorage(const std::string &path) : path_(path), image_(ps2::kMemcardBytes, 0xFF) {}
    void read(std::size_t offset, void *out, std::size_t size) override {
        if (offset + size > image_.size()) std::_Exit(3);
        std::copy_n(image_.begin() + static_cast<std::ptrdiff_t>(offset), size, static_cast<std::uint8_t *>(out));
    }
    void write(std::size_t offset, const void *in, std::size_t size) override {
        if (offset + size > image_.size()) std::_Exit(3);
        std::copy_n(static_cast<const std::uint8_t *>(in), size, image_.begin() + static_cast<std::ptrdiff_t>(offset));
    }
    bool flush() override {
        std::ofstream(path_, std::ios::binary).write(reinterpret_cast<const char *>(image_.data()), static_cast<std::streamsize>(image_.size()));
        return true;
    }

private:
    std::string path_;
    Bytes image_;
};

// One command to slot 1, and its answer.
Bytes command(const Bytes &in, std::uint32_t answer) {
    sio2::write(0x1F808268u, 0xCu);
    sio2::write(0x1F808200u, 2u | static_cast<std::uint32_t>(in.size()) << 8 | answer << 18);
    for (const std::uint8_t b : in) sio2::write(0x1F808260u, b);
    Bytes out;
    for (std::uint32_t i = 0; i < answer; ++i) out.push_back(static_cast<std::uint8_t>(sio2::read(0x1F808264u)));
    return out;
}

int game(const std::string &card, const std::string &answers, bool storage) {
    ps2::g_options.memcard_path = card;
    if (storage) ps2::set_memcard_opener([](const std::string &path) { return std::make_unique<FileStorage>(path); });
    sio2::reset();
    std::ofstream log(answers, std::ios::binary);
    std::mt19937 random(7);
    for (int i = 0; i < 3000; ++i) {
        const std::uint32_t kind = random() % 8;
        std::uint32_t page = random() % 64;
        if (random() % 4 == 0) page = 0x4000u - 1u - page % 4;
        const std::uint8_t what = kind == 0 ? 0x21 : kind < 4 ? 0x22 : 0x23;
        Bytes in = {0x81, what, static_cast<std::uint8_t>(page), static_cast<std::uint8_t>(page >> 8), 0, 0, 0, 0, 0};
        Bytes out = command(in, 9);
        log.write(reinterpret_cast<const char *>(out.data()), static_cast<std::streamsize>(out.size()));
        // (five parts of 128 bytes: the last ones go past the page, and at the card's end past the card)
        for (int part = 0; part < 5 && what != 0x21; ++part) {
            const std::uint8_t size = part == 4 && i % 2 ? 16 : 128;
            if (what == 0x22) {
                in = {0x81, 0x42, size};
                for (int k = 0; k < size; ++k) in.push_back(static_cast<std::uint8_t>(random()));
                in.insert(in.end(), 3, 0);
                out = command(in, static_cast<std::uint32_t>(in.size()));
            } else {
                in = {0x81, 0x43, size};
                in.resize(size + 6u);
                out = command(in, size + 6u);
            }
            log.write(reinterpret_cast<const char *>(out.data()), static_cast<std::streamsize>(out.size()));
        }
        if (what == 0x21) {
            out = command({0x81, 0x82, 0, 0}, 4);
            log.write(reinterpret_cast<const char *>(out.data()), static_cast<std::streamsize>(out.size()));
        }
    }
    ps2::flush_memcard();
    return log ? 0 : 1;
}

Bytes file(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}

}  // namespace

int main() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("ps2-card-storage-" + std::to_string(getpid()));
    fs::create_directories(dir);
    bool good = true;
    for (const bool storage : {false, true}) {
        const std::string name = storage ? "storage" : "memory";
        std::fflush(nullptr);
        const pid_t child = fork();
        if (child == 0) {
            const int status = game((dir / (name + ".ps2")).string(), (dir / name).string(), storage);
            std::fflush(nullptr);
            _exit(status);
        }
        int status = 1;
        good = child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0 && good;
    }
    const Bytes answers = file(dir / "memory"), card = file(dir / "memory.ps2");
    good = good && answers.size() > 1000000 && answers == file(dir / "storage");
    good = good && card.size() == ps2::kMemcardBytes && card == file(dir / "storage.ps2");
    fs::remove_all(dir);
    std::printf("a card in the host's storage: %s\n", good ? "the same answers and the same image" : "DIFFERENT");
    return good ? 0 : 1;
}
