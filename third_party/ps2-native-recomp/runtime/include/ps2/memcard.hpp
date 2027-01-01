#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace ps2 {

// A memory card's raw image as PCSX2 keeps it in a .ps2 file: 0x4000 pages of 512 data bytes and 16
// ECC bytes, erased in blocks of 16 pages (8.25 MB).
inline constexpr std::uint32_t kMemcardPageBytes = 528, kMemcardPages = 0x4000, kMemcardBlockPages = 16;
inline constexpr std::size_t kMemcardBytes = static_cast<std::size_t>(kMemcardPageBytes) * kMemcardPages;

// Where a card's bytes live, for a host that does not keep them in memory. Offsets and sizes stay inside the image.
class MemcardStorage {
public:
    virtual ~MemcardStorage() = default;
    virtual void read(std::size_t offset, void *out, std::size_t size) = 0;
    virtual void write(std::size_t offset, const void *in, std::size_t size) = 0;
    // Called once the game has gone quiet after writing, and at the end of the run: makes the writes durable. False when it
    // could not (it is asked again).
    virtual bool flush() = 0;
};

// Opens the card at `path` (g_options.memcard_path) for slot 1; nullptr leaves the slot empty.
using MemcardOpener = std::function<std::unique_ptr<MemcardStorage>(const std::string &path)>;

// Replaces how the card is kept (a host short of memory keeps it in its file with a small cache). Set it before boot. Without
// one the whole image is in memory, checked as it is read and written back whole, with backups (iop/sio2.cpp): none of that is
// done for a storage of the host's.
void set_memcard_opener(MemcardOpener opener);

// For the end of a run: a change the game made to the card in the last second is kept now (it is otherwise kept once the game
// has left the card alone for 50 frames).
void flush_memcard();

}
