// SPDX-License-Identifier: MIT
// The step census: every instruction one thread runs, counted exactly (the console only).
//
// The sampling profiler (profile.h) says where the time goes; on the console the time is the caches', so
// what a frame needs to know is how much code and how much memory it touches. The census single-steps
// the armed thread (MSR[SE], the trace exception after every instruction) and marks, by 4 KB page of
// MEM1's and MEM2's cached views:
//   - code: which instructions of each 32-byte line ran (a bit each), how many ran in each 256 bytes;
//   - memory: which 32-byte lines the loads read and which the stores wrote;
//   - and for each 256 bytes of code, how many lines of memory it was the first to touch since the reset, in
//     MEM1 and in MEM2: the misses a frame's memory costs, by the code that takes them (a line `dcbz` clears
//     first is not counted: it is not fetched).
// A traced instruction costs a few hundred cycles, a frame of a game a few seconds: time-driven choices
// of the program (frame skipping, waits) must be off, and what the census reports is counts, not time.
// tools/step_census.py names the functions.
//
// The blobs are arrays of the records below as the console holds them (big-endian), the used ones only.
#ifndef WL_PLATFORM_STEPCENSUS_H
#define WL_PLATFORM_STEPCENSUS_H

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t page;       // address >> 12
    uint32_t steps;      // instructions run in the page
    uint8_t mask[128];   // a line's instructions that ran, bit n the n-th
    uint32_t count[16];  // instructions run in each 256 bytes
    uint16_t first1[16]; // lines of MEM1 its loads and stores were the first to touch, by 256 bytes of code
    uint16_t first2[16]; // and of MEM2
} WlStepCodePage;

typedef struct {
    uint32_t page;      // address >> 12
    uint32_t accesses;  // loads and stores in the page
    uint8_t read[16];   // lines a load touched, bit n of byte m the line 8 m + n
    uint8_t wrote[16];  // lines a store touched
} WlStepDataPage;

typedef struct {
    uint32_t steps_hi, steps_lo;  // instructions traced
    uint32_t loads, stores;
    uint32_t code_pages, data_pages;  // records in use
    uint32_t code_lost, data_lost;    // marks that found the records all taken
    uint32_t other_code, other_data;  // outside MEM1's and MEM2's cached views (the hardware's registers, the FIFO)
    uint32_t window_accesses;         // loads and stores in the window (wl_stepcensus_window)
    uint32_t window_tlb_misses;       // of those, the ones a data TLB of 64 sets of two would have missed
    uint32_t suspended;               // times the trace stood aside (a thread switch, an exception return)
    uint32_t suspended_pc;            // where, the last time
} WlStepCensusTotals;

// Takes the records' memory (`code_pages` and `data_pages` of them, and 192 KB of index) and installs the
// trace exception's handler. WL_ERR_NOMEM, WL_ERR_UNSUPPORTED off the console.
WlResult wl_stepcensus_init(uint32_t code_pages, uint32_t data_pages);
// A range of memory whose loads and stores are also run through a model of the processor's data TLB (64 sets of
// two pages, the least recently used replaced): what mapping that range by pages instead of a BAT would miss.
void wl_stepcensus_window(uint32_t start, uint32_t bytes);
// The calling thread traced from the next instruction on / no longer.
void wl_stepcensus_arm(void);
void wl_stepcensus_disarm(void);
// Whether the calling thread is still traced (a suspension it did not come back from says no).
bool wl_stepcensus_armed(void);
// What was marked since the last reset (call them disarmed).
const WlStepCodePage *wl_stepcensus_code(uint32_t *count);
const WlStepDataPage *wl_stepcensus_data(uint32_t *count);
void wl_stepcensus_totals(WlStepCensusTotals *out);
void wl_stepcensus_reset(void);

#ifdef __cplusplus
}
#endif

#endif
