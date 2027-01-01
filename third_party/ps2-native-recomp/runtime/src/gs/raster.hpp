#pragma once

#include "gs.hpp"

namespace ps2::gs::raster {

void reset();
// Pixel history for the draw trace (gs.cpp): with PS2_TRACE_PIXEL=<x>,<y>, every primitive of a traced frame that reaches
// that pixel of whatever buffer it draws to prints what happened there (software renderer only: PS2_GS=cpu).
struct Probe {
    bool on = false;
    std::uint64_t frame = 0, number = 0;
};
extern Probe g_probe;
void draw(const State &s, const Vertex *v, int count);
// Sprites and triangles in the common states are drawn a row at a time, with the same bytes left in GS memory as a pixel at a time.
// Off: every pixel through the general code, here and in display() (PS2_GS_GENERAL=1 in the environment too).
void set_fast(bool on);
bool fast_enabled();

}
