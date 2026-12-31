// SPDX-License-Identifier: MIT
// The guest fault handler's accesses (guest_fault_wii.c) as the runtime's own far path: ps2::far_ld8 ... far_st64
// (runtime/include/ps2/memory.hpp), what translated code calls for an address that is not main memory's. They take
// the guest's address and speak the guest's little-endian values, as Ps2WiiGuestAccess does.
#include "ps2/memory.hpp"

extern "C" {
#include "host/runner_wii.h"
}

#if defined(PS2WII_RAM_PAGES)

extern "C" void ps2wii_guest_fault_use_runtime(void) {
    static const Ps2WiiGuestAccess access = {
        ps2::far_ld8, ps2::far_ld16, ps2::far_ld32, ps2::far_ld64,
        ps2::far_st8, ps2::far_st16, ps2::far_st32, ps2::far_st64,
    };
    ps2wii_guest_fault_callbacks(&access);
}

#endif
