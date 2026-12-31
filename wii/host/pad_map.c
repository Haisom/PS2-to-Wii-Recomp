// SPDX-License-Identifier: MIT
#include "host/pad_map.h"

#include <string.h>

// A stick's -127..127 (y up) as the DualShock's byte (0x00 up or left).
static uint8_t axis_x(int8_t v) {
    return (uint8_t)(128 + (int)v);
}

static uint8_t axis_y(int8_t v) {
    return (uint8_t)(128 - (int)v - (v == -128 ? 1 : 0));
}

// Keeps the stick that is further from rest of the two given.
static void take_stick(uint8_t *x, uint8_t *y, uint8_t nx, uint8_t ny) {
    int now = (*x - 128) * (*x - 128) + (*y - 128) * (*y - 128);
    int next = (nx - 128) * (nx - 128) + (ny - 128) * (ny - 128);
    if (next > now) {
        *x = nx;
        *y = ny;
    }
}

static uint16_t map_bits(uint32_t word, const uint32_t (*table)[2], uint32_t n) {
    uint16_t out = 0;
    for (uint32_t i = 0; i < n; i++) {
        if ((word & table[i][0]) != 0u) {
            out = (uint16_t)(out | table[i][1]);
        }
    }
    return out;
}

static const uint32_t kClassic[][2] = {
    {WL_CC_B, WL_PS2_CROSS},   {WL_CC_A, WL_PS2_CIRCLE},  {WL_CC_Y, WL_PS2_SQUARE},  {WL_CC_X, WL_PS2_TRIANGLE},
    {WL_CC_L, WL_PS2_L1},      {WL_CC_R, WL_PS2_R1},      {WL_CC_ZL, WL_PS2_L2},     {WL_CC_ZR, WL_PS2_R2},
    {WL_CC_MINUS, WL_PS2_SELECT}, {WL_CC_PLUS, WL_PS2_START}, {WL_CC_UP, WL_PS2_UP}, {WL_CC_DOWN, WL_PS2_DOWN},
    {WL_CC_LEFT, WL_PS2_LEFT}, {WL_CC_RIGHT, WL_PS2_RIGHT},
};

static const uint32_t kSideways[][2] = {
    {WL_WM_2, WL_PS2_CROSS},     {WL_WM_1, WL_PS2_SQUARE},   {WL_WM_A, WL_PS2_CIRCLE},  {WL_WM_B, WL_PS2_TRIANGLE},
    {WL_WM_PLUS, WL_PS2_START},  {WL_WM_MINUS, WL_PS2_SELECT}, {WL_WM_UP, WL_PS2_LEFT}, {WL_WM_DOWN, WL_PS2_RIGHT},
    {WL_WM_RIGHT, WL_PS2_UP},    {WL_WM_LEFT, WL_PS2_DOWN},
};

static const uint32_t kNunchuk[][2] = {
    {WL_WM_A, WL_PS2_CROSS},    {WL_WM_B, WL_PS2_SQUARE},   {WL_WM_1, WL_PS2_CIRCLE}, {WL_WM_2, WL_PS2_TRIANGLE},
    {WL_NC_C, WL_PS2_L1},       {WL_NC_Z, WL_PS2_R1},       {WL_WM_PLUS, WL_PS2_START}, {WL_WM_MINUS, WL_PS2_SELECT},
    {WL_WM_UP, WL_PS2_UP},      {WL_WM_DOWN, WL_PS2_DOWN},  {WL_WM_LEFT, WL_PS2_LEFT}, {WL_WM_RIGHT, WL_PS2_RIGHT},
};

static const uint32_t kGameCube[][2] = {
    {WL_PAD_A, WL_PS2_CROSS}, {WL_PAD_X, WL_PS2_CIRCLE}, {WL_PAD_B, WL_PS2_SQUARE}, {WL_PAD_Y, WL_PS2_TRIANGLE},
    {WL_PAD_L, WL_PS2_L1},    {WL_PAD_R, WL_PS2_R1},     {WL_PAD_UP, WL_PS2_UP},    {WL_PAD_DOWN, WL_PS2_DOWN},
    {WL_PAD_LEFT, WL_PS2_LEFT}, {WL_PAD_RIGHT, WL_PS2_RIGHT},
};

#define COUNT(t) ((uint32_t)(sizeof(t) / sizeof((t)[0])))

void wl_ps2_pad_map(const WlRawInput *in, uint32_t port, WlPs2Pad *out) {
    memset(out, 0, sizeof *out);
    for (int i = 0; i < 4; i++) {
        out->axes[i] = 0x80;
    }
    if (in == NULL || port >= WL_INPUT_MAX_PADS || port >= WL_INPUT_MAX_REMOTES) {
        return;
    }
    const WlRawPad *pad = &in->pads[port];
    if (pad->connected) {
        out->connected = true;
        uint16_t b = map_bits(pad->buttons, kGameCube, COUNT(kGameCube));
        bool start = (pad->buttons & WL_PAD_START) != 0u, z = (pad->buttons & WL_PAD_Z) != 0u;
        if (z && start) {
            b |= WL_PS2_SELECT;
        } else if (start) {
            b |= WL_PS2_START;
        } else if (z) {
            b |= WL_PS2_R2;
        }
        if (pad->trigger[0] >= 128u && (pad->buttons & WL_PAD_L) == 0u) {
            b |= WL_PS2_L2;
        }
        if (pad->trigger[1] >= 128u && (pad->buttons & WL_PAD_R) == 0u) {
            b |= WL_PS2_R2;
        }
        out->buttons |= b;
        take_stick(&out->axes[2], &out->axes[3], axis_x(pad->stick[0][0]), axis_y(pad->stick[0][1]));
        take_stick(&out->axes[0], &out->axes[1], axis_x(pad->stick[1][0]), axis_y(pad->stick[1][1]));
    }
    const WlRawRemote *rm = &in->remotes[port];
    if (rm->connected) {
        out->connected = true;
        uint32_t ext = rm->buttons & 0xFFFF0000u;
        if (rm->extension == WL_EXT_CLASSIC) {
            out->home = (rm->buttons & WL_WM_HOME) != 0u || (ext & WL_CC_HOME) != 0u;
            out->buttons |= map_bits(ext, kClassic, COUNT(kClassic));
            take_stick(&out->axes[2], &out->axes[3], axis_x(rm->stick[0][0]), axis_y(rm->stick[0][1]));
            take_stick(&out->axes[0], &out->axes[1], axis_x(rm->stick[1][0]), axis_y(rm->stick[1][1]));
        } else if (rm->extension == WL_EXT_NUNCHUK) {
            out->home = (rm->buttons & WL_WM_HOME) != 0u;
            out->buttons |= map_bits(rm->buttons, kNunchuk, COUNT(kNunchuk));
            take_stick(&out->axes[2], &out->axes[3], axis_x(rm->stick[0][0]), axis_y(rm->stick[0][1]));
        } else {
            out->home = (rm->buttons & WL_WM_HOME) != 0u;
            out->buttons |= map_bits(rm->buttons & 0xFFFFu, kSideways, COUNT(kSideways));
        }
    }
}
