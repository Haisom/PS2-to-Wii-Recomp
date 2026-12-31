#pragma once

#include <cstdint>

namespace ps2wii::sound {

struct Counts {
    std::uint32_t missing, dropped;  // frames since the last call
};

// Sends the emulated sound chip's output to the Wii's audio output. Call it before the game starts.
bool start();
Counts counts();

}  // namespace ps2wii::sound
