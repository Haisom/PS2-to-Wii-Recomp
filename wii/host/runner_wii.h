// SPDX-License-Identifier: MIT
// The Wii runner's console pieces.
#ifndef PS2WII_RUNNER_WII_H
#define PS2WII_RUNNER_WII_H

#include <stddef.h>
#include <stdint.h>

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

// Where the guest's big memories are (guest_mem_wii.c): MEM2 from PS2WII_MEM2_BASE up, below the generated code's
// second segment (ld/rvl.ld's .hitext at PS2WII_HITEXT_AT) and MEM2's heap behind that. The runtime is built with
// PS2_GUEST_MEMORY_EXTERNAL and its arrays are symbols at these addresses. (Unsuffixed numbers: guest_mem_wii.c hands
// them to the assembler.)
// (MEM2's first 64 KB left alone: libogc keeps its first 8 KB, and its arena starts after them; below 0x90100000, where
// the guest's memories began first, nothing of the program's lies once it runs: 960 KB more for the heap)
#define PS2WII_MEM2_BASE 0x90010000
#if defined(PS2WII_RAM_PAGES)
// The EE's memory by pages (guest_mem_wii.c): the game sees it at PS2WII_EE_RAM_AT, an address no block translation
// covers, through the processor's page table; a page's 4 KB lie in MEM2 (PS2WII_EE_FRAMES of them, from
// PS2WII_EE_FRAMES_AT) or in a pool of MEM1 (PS2WII_RAM_POOL_PAGES, 4 MB), and the pages a frame uses are moved
// into the pool: a line of MEM1 costs the console a third of what a line of MEM2 does, and a fight's frame reads
// and writes 31 thousand lines of this memory, in a thousand of its 8192 pages. One page more than 32 MB: the
// runtime's 64 bytes past the end.
// (The address: the game's addresses of other kinds, added to it unchecked where a load goes by the stack pointer,
// 0x8... kernel, 0x7... scratchpad, 0x2... mirror, 0x1... devices, must not land in a mapped block: 0xB, 0xA, 0x5
// and 0x4 are not.)
#define PS2WII_RAM_POOL_PAGES 1024
#define PS2WII_EE_RAM_AT 0x30010000                     // 32 MB + 64 (ps2::g_ram), by pages
#define PS2WII_EE_FRAMES_AT PS2WII_MEM2_BASE
#define PS2WII_EE_FRAMES (8192 + 1 - PS2WII_RAM_POOL_PAGES)
#define PS2WII_IOP_RAM_AT (PS2WII_EE_FRAMES_AT + PS2WII_EE_FRAMES * 0x1000) // 2 MB + 16, kept 2 MB + 64 (ps2::iop::g_ram)
#else
#define PS2WII_EE_RAM_AT PS2WII_MEM2_BASE               // 32 MB + 64 (ps2::g_ram)
#define PS2WII_IOP_RAM_AT (PS2WII_EE_RAM_AT + 0x02000040) // 2 MB + 16, kept 2 MB + 64 (ps2::iop::g_ram)
#endif
#define PS2WII_SPR_AT (PS2WII_IOP_RAM_AT + 0x00200040)    // 16 KB (ps2::g_spr)
// (the SPU2's 2 MB, ps2_spu2_ram: here rather than a vector in malloc's heap, whose start is MEM1, where it held 2 MB
// of the little MEM1 there is, and MEM1's lines cost the console a third of what MEM2's do)
#define PS2WII_SPU2_RAM_AT (PS2WII_SPR_AT + 0x00004000)   // 2 MB (ps2_spu2_ram)
#define PS2WII_MEM2_END (PS2WII_SPU2_RAM_AT + 0x00200000)
// (the linker is told the same: ld/rvl.ld, __ps2wii_hitext_at)
#if defined(PS2WII_RAM_PAGES)
#define PS2WII_HITEXT_AT 0x92020000
#else
#define PS2WII_HITEXT_AT 0x92420000
#endif
// The crash report's mailbox (wl_platform_crash_mailbox): MEM2's arena's top 64 KB, out of the heap (ld/rvl.ld's
// __Arena2Hi), which the loader and a return to the Homebrew Channel leave alone; the next run logs what is there.
#define PS2WII_CRASH_BOX 0x933d0000
#define PS2WII_CRASH_BOX_BYTES 0x10000

// Zeroes the guest's memories (PS2WII_RAM_PAGES: after it mapped the EE's); the first thing main does.
void ps2wii_guest_mem_place(void);

#if defined(PS2WII_RAM_PAGES)
typedef struct {
    uint32_t looks;      // times the pages' referenced bits were read
    uint32_t swaps;      // pages moved into the pool (as many moved out)
    uint32_t touched;    // pages the last look found used since the one before
    uint32_t outside;    // of those, the ones in MEM2
} Ps2WiiRamPages;
// Once a vblank, on the emulation's thread: now and then it looks which pages were used and moves into MEM1's pool
// the ones used again and again, for pages that were not.
void ps2wii_ram_pages_step(void);
void ps2wii_ram_pages_stats(Ps2WiiRamPages *out);

// A load or store of the program's own that lands in the guest's span outside its mapped pages (guest_fault_wii.c):
// the host address 0x30010000 + g, g in [0x02000000, 0x80000000) or g >= 0xFFFF0000 (a translated access added
// unchecked to the memory's place: a device's register, the scratchpad, a mirror), done as the guest's access by the
// callbacks below and the program resumed after the instruction. Any other data access fault goes to the handler
// that was there before (the crash report).
// The trampoline's frame (the faulting thread's stack, 0x2c0 bytes below its r1; the assembly's offsets): every
// register as the instruction found it; ps2wii_guest_fault changes what the instruction would have changed and pc.
typedef struct {
    uint32_t back, spare[3];   // +0x000 (the back chain: the interrupted r1)
    uint32_t gpr[32];          // +0x010
    uint32_t pc, msr, cr, lr, ctr, xer, dar, dsisr;  // +0x090
    uint64_t fpscr;            // +0x0b0 (mffs's double: the FPSCR in its low word)
    uint64_t fpr[32];          // +0x0b8 the floating-point registers' bits (ps0, as stfd stores it)
    uint32_t ps[32][2];        // +0x1b8 ps0 and ps1 as singles (psq_st, GQR0 = 0); restored first, fpr over ps0
} Ps2WiiFaultFrame;

// The guest's accesses, in the guest's terms: g the guest address, the values the little-endian ones the guest reads
// and writes (lwbrx's view of the bytes: a plain lwz of the same word is the value byte-reversed).
typedef struct {
    uint8_t (*ld8)(uint32_t g);
    uint16_t (*ld16)(uint32_t g);
    uint32_t (*ld32)(uint32_t g);
    uint64_t (*ld64)(uint32_t g);
    void (*st8)(uint32_t g, uint8_t v);
    void (*st16)(uint32_t g, uint16_t v);
    void (*st32)(uint32_t g, uint32_t v);
    void (*st64)(uint32_t g, uint64_t v);
} Ps2WiiGuestAccess;

// The data access fault's handler installed (the one before it kept for the faults that are not the guest's).
void ps2wii_guest_fault_install(void);
// The accesses a guest fault makes (copied); none set: a guest fault is reported as an unknown one.
void ps2wii_guest_fault_callbacks(const Ps2WiiGuestAccess *access);
// (the trampoline's: in the faulting thread, its registers in `frame`)
void ps2wii_guest_fault(Ps2WiiFaultFrame *frame);
// Guest faults done since the start.
uint32_t ps2wii_guest_fault_count(void);
// The runtime's own far path as the callbacks (guest_fault_glue.cpp: ps2::far_ld8 ... ps2::far_st64).
void ps2wii_guest_fault_use_runtime(void);
// The runner's --fault-test: the handler on test callbacks, every emulated form taken against them and against plain
// memory, "fault test:" lines; the failures. `then`: 0 nothing more; 1 a read of host address 0x10 (the crash report
// must come); 2 an instruction the handler does not emulate (lwarx) on the guest's span (its failure line, then the
// crash report).
uint32_t ps2wii_guest_fault_selftest(uint32_t then);
#endif

// stdout and stderr as log lines (stdio_log_wii.c).
void wl_ps2_stdio_to_log(void);

#ifdef __cplusplus
}
#endif

#endif
