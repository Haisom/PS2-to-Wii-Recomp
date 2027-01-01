// SPDX-License-Identifier: MIT
// The runtime's memory card in its file behind a cache (memcard_source.hpp).
#include "host/memcard_source.hpp"

#include <cstdio>

#include "host/memcard_file.h"
extern "C" {
#include "wl/platform/platform.h"
}

namespace {

class FileCard final : public ps2::MemcardStorage {
public:
    explicit FileCard(WlPs2Memcard *card) : card_(card) {}
    ~FileCard() override { wl_ps2_memcard_close(card_); }
    FileCard(const FileCard &) = delete;
    FileCard &operator=(const FileCard &) = delete;
    // (a failed read is 0xFF and logged by memcard_file.c; the SIO2 command has no error to give)
    void read(std::size_t offset, void *out, std::size_t size) override {
        wl_ps2_memcard_read(card_, static_cast<std::uint32_t>(offset), out, static_cast<std::uint32_t>(size));
    }
    void write(std::size_t offset, const void *in, std::size_t size) override {
        wl_ps2_memcard_write(card_, static_cast<std::uint32_t>(offset), in, static_cast<std::uint32_t>(size));
    }
    bool flush() override { return wl_ps2_memcard_flush(card_) == WL_OK; }

private:
    WlPs2Memcard *card_;
};

}

static_assert(ps2::kMemcardBytes == WL_PS2_MEMCARD_BYTES, "the card's size");
static_assert(ps2::kMemcardPageBytes * ps2::kMemcardBlockPages == WL_PS2_MEMCARD_BLOCK, "an erase block");

std::unique_ptr<ps2::MemcardStorage> wl_ps2_memcard_storage(const std::string &path, std::uint32_t cache_bytes) {
    WlPlatformFile *file = nullptr;
    if (wl_platform_fs_exists(path.c_str()) && wl_platform_fs_open(path.c_str(), WL_FILE_READ, &file) == WL_OK) {
        const std::uint64_t size = wl_platform_fs_size(file);
        wl_platform_fs_close(file);
        if (size != 0 && size != WL_PS2_MEMCARD_BYTES) {
            std::fprintf(stderr, "[mc] %s has %llu bytes, a card file has %u (8 MB with its spare bytes): left as it is, slot 1 empty\n", path.c_str(),
                         static_cast<unsigned long long>(size), static_cast<unsigned>(WL_PS2_MEMCARD_BYTES));
            return nullptr;
        }
    }
    WlPs2Memcard *card = nullptr;
    const WlResult r = wl_ps2_memcard_open(&card, path.c_str(), cache_bytes);
    if (r != WL_OK) {
        std::fprintf(stderr, "[mc] %s: cannot open (WlResult %d): slot 1 empty\n", path.c_str(), static_cast<int>(r));
        return nullptr;
    }
    std::fprintf(stderr, "[mc] card in slot 1: %s (in its file, a %u KB cache)\n", path.c_str(),
                 static_cast<unsigned>((cache_bytes != 0 ? cache_bytes : WL_PS2_MEMCARD_CACHE_DEFAULT) >> 10));
    return std::make_unique<FileCard>(card);
}

void wl_ps2_memcard_use(std::uint32_t cache_bytes) {
    ps2::set_memcard_opener([cache_bytes](const std::string &path) { return wl_ps2_memcard_storage(path, cache_bytes); });
}
