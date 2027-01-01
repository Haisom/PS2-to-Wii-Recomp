// SPDX-License-Identifier: MIT
#pragma once
#include "gs/gs.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ps2wii {
// The lights of a strip (gs.hpp, StripTransform) as GX holds them: a direction of unit length, and the colour times the row's
// length in bytes. A light brighter than a byte is as many lights from one direction as it takes; a channel has five.
// (The normals have to be of unit length: GX makes them so before it lights with them, whatever their matrix does.)
struct GxLights {
    static constexpr int kMost = 5;
    float direction[kMost][3]{};
    std::uint8_t colour[kMost][3]{};
    std::uint8_t ambient[3]{};
    int count = 0;
    bool fit = true;  // false: something is not as the strip has it (a colour below 0, or more light than GX has lights for)
};
inline GxLights gx_lights(const ps2::gs::StripTransform &t) {
    GxLights to;
    const auto byte = [&to](float v) {
        if (!(v > -0.5f && v < 255.5f)) to.fit = false;
        return static_cast<std::uint8_t>(v > 0.0f ? std::min(v + 0.5f, 255.0f) : 0.0f);
    };
    float left[3][3];
    for (int i = 0; i < 3; ++i) {
        const float *const row = t.light[i];
        const float length = std::sqrt(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
        for (int k = 0; k < 3; ++k) {
            to.direction[i][k] = length > 0.0f ? row[k] / length : k == 2 ? 1.0f : 0.0f;
            left[i][k] = t.colour[i][k] * length;
        }
    }
    to.count = 3;
    for (int i = 0; i < 3; ++i) {
        const float most = std::max({left[i][0], left[i][1], left[i][2]});
        for (int at = i, parts = 0; parts == 0 || (most > 255.5f + 255.0f * static_cast<float>(parts - 1) && to.count < GxLights::kMost); ++parts) {
            if (parts) {
                at = to.count++;
                for (int k = 0; k < 3; ++k) to.direction[at][k] = to.direction[i][k];
            }
            for (int k = 0; k < 3; ++k) {
                const float part = std::min(left[i][k], 255.0f);
                to.colour[at][k] = byte(part);
                left[i][k] -= part;
            }
        }
        for (int k = 0; k < 3; ++k)
            if (left[i][k] > 0.5f) to.fit = false;
    }
    for (int k = 0; k < 3; ++k) to.ambient[k] = byte(t.ambient[k]);
    return to;
}
}
