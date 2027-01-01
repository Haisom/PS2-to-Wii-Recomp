// SPDX-License-Identifier: MIT
// The platform layer's start for a runner: its memory heaps (the GX FIFO's among them), before the video and GX.
#pragma once

namespace ps2wii {

// On the host `sd_root` is the folder that stands for the SD card (may be null: none). False when the heaps could
// not be set up.
bool platform_start(const char *sd_root);

// Memory given back on demand. The Wii's heap is a few megabytes for everything that grows while a game runs, and
// most of what is in it is kept only to save work: pictures made of textures, copies of buffers, lists of vertices.
// Whoever keeps such things says how to let go of some (add_reclaimer); whoever cannot get memory asks (reclaim) and
// tries again while something came back. A reclaimer frees what it can do without, a little at a time, and returns
// the bytes it freed, 0 when it has nothing more or is in the middle of its own work. It must not allocate. The
// reclaimers are asked the last added first (the GX backend's, which also hands back what waits for GX, before a title's).
using Reclaimer = unsigned long (*)(unsigned long bytes);
void add_reclaimer(Reclaimer reclaimer);
unsigned long reclaim(unsigned long bytes);

// MEM1 that malloc can no longer reach, once: libogc's sbrk grows the heap in MEM1 until a request does not fit what is
// left there, then in MEM2 for good, and what was left of MEM1 (40 KB to most of a megabyte, by the request) is used by
// nothing. Once the heap grows in MEM2 this hands that memory over (64-byte aligned, `bytes` long) and marks it taken;
// nullptr before then, after the first time, or off the Wii. MEM1's lines cost the console a third of MEM2's: for data
// read often.
void *take_stranded_mem1(unsigned long &bytes);

}
