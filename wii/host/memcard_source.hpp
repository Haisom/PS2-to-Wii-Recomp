// SPDX-License-Identifier: MIT
// The PS2 runtime's memory card kept in its file (memcard_file.h) instead of the heap:
// ps2::set_memcard_opener with a MemcardStorage over wl_ps2_memcard_open(path), so
// `--memcard <path>` costs a cache of `cache_bytes`, not the card's 8.25 MB image and the copies a
// save makes of it. Writes go into the file where they belong, as they go into a card: there are no
// backups, and a run that ends in the middle of a save leaves what a console would.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "ps2/memcard.hpp"

// The storage for the card at `path`, or nullptr when it cannot be opened or is a file that is not a
// whole card (logged; such a file is left as it is).
std::unique_ptr<ps2::MemcardStorage> wl_ps2_memcard_storage(const std::string &path, std::uint32_t cache_bytes);
// Installs the opener (cache_bytes 0: WL_PS2_MEMCARD_CACHE_DEFAULT).
void wl_ps2_memcard_use(std::uint32_t cache_bytes);
