// SPDX-License-Identifier: MIT
// The Wii's controllers as a DualShock 2 (host-tested; no console in it). The buttons are the
// runtime's mask (ps2::set_pad_buttons: bit 0 select, l3, r3, start, up, right, down, left, l2,
// r2, l1, r1, triangle, circle, cross, square = bit 15), the axes its order (right x, right y,
// left x, left y; 0x00 up or left, 0x80 at rest, 0xFF down or right).
//
// One PS2 port takes the GameCube pad and the Wii Remote of the same number, both at once:
//   Classic Controller (by position): b cross, a circle, y square, x triangle, L l1, R r1,
//     ZL l2, ZR r2, - select, + start, the D-pad, both sticks.
//   GameCube pad (by position): A cross, X circle, B square, Y triangle, L l1, R r1, Z r2,
//     START start, Z with START select, the D-pad, the main stick left, the C stick right;
//     a trigger pressed past half without its click is l2 / r2.
//   Wii Remote held sideways (no extension): 2 cross, 1 square, A circle, B triangle,
//     + start, - select, the D-pad turned a quarter (its UP is left).
//   Wii Remote with a Nunchuk: the D-pad as it is, A cross, B square, 1 circle, 2 triangle,
//     C l1, Z r1, + start, - select, the Nunchuk's stick left.
// HOME on a Remote or a Classic Controller is not mapped: the runner leaves on it.
#ifndef WL_PS2_PAD_MAP_H
#define WL_PS2_PAD_MAP_H

#include <stdbool.h>
#include <stdint.h>

#include "wl/platform/platform.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    WL_PS2_SELECT = 1u << 0,
    WL_PS2_L3 = 1u << 1,
    WL_PS2_R3 = 1u << 2,
    WL_PS2_START = 1u << 3,
    WL_PS2_UP = 1u << 4,
    WL_PS2_RIGHT = 1u << 5,
    WL_PS2_DOWN = 1u << 6,
    WL_PS2_LEFT = 1u << 7,
    WL_PS2_L2 = 1u << 8,
    WL_PS2_R2 = 1u << 9,
    WL_PS2_L1 = 1u << 10,
    WL_PS2_R1 = 1u << 11,
    WL_PS2_TRIANGLE = 1u << 12,
    WL_PS2_CIRCLE = 1u << 13,
    WL_PS2_CROSS = 1u << 14,
    WL_PS2_SQUARE = 1u << 15,
};

typedef struct {
    bool connected;   // a pad or a Remote of this number is there
    bool home;        // HOME on the Remote or its Classic Controller
    uint16_t buttons; // the runtime's mask, pressed = 1
    uint8_t axes[4];  // right x, right y, left x, left y
} WlPs2Pad;

// The DualShock 2 of port `port` (0 or 1) from one frame's raw input.
void wl_ps2_pad_map(const WlRawInput *in, uint32_t port, WlPs2Pad *out);

#ifdef __cplusplus
}
#endif

#endif
