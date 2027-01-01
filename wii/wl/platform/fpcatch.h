// SPDX-License-Identifier: MIT
// The floating-point catcher: the first invalid floating-point operation of each site, named on the
// console (a NaN born where the host never makes one: card 33's light colours).
//
// On the Wii (wii/fpcatch_wii.c) a thread armed with wl_fpcatch_thread_arm runs with FPSCR[VE] set
// (and FPSCR[ZE] with WL_FPCATCH_ZE) and MSR[FE0,FE1] = 1,1, the precise floating-point exception mode
// (Broadway manual 4.3 table 4-5 p164: either bit set is precise on Broadway; 4.5.7 p174: no imprecise
// modes). An invalid operation then sets FPSCR[FEX] and takes a program exception with SRR1[11] set and
// SRR0 the address of the excepting instruction, whose target register it leaves unchanged (PowerPC
// Programming Environments 6.4.7 table 6-14 p6-35, 3.3.6.1.1 table 3-12 p3-38). The handler reads the
// FPSCR with mcrfs (which clears the exception bits it copies, so FEX falls back to 0), records the site
// (wl_fpcatch_record), clears VE and ZE and returns to the same instruction with MSR[SE] set: run again
// with the exceptions disabled it gives the default result as before (the default QNaN, an integer
// convert's 0x80000000), and the trace exception after it (Broadway manual 4.5.11 p175; PEM 6.4.11)
// clears the invalid-operation bits it left and sets VE (and ZE) again. Nothing logs in exception
// context: wl_fpcatch_log, from the runtime's status report, writes what was recorded since.
//
// Off (no wl_fpcatch_install), nothing is installed and nothing is armed: a thread start costs one load
// and a branch. On, an armed thread computes in precise mode, which completes floating-point
// instructions later than the ignore-exceptions mode (Broadway manual 2.3.4.3 implementation notes p104;
// 6.4.4 p231: exceptions off for the fastest floating point), and every invalid operation costs two
// exceptions and the record (a few microseconds). The host and libogc's paths are untouched: off the Wii
// wl_fpcatch_install returns WL_ERR_UNSUPPORTED and arms nothing.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

// What wl_fpcatch_install enables on armed threads
#define WL_FPCATCH_VE 1u // invalid operations (FPSCR[VE])
#define WL_FPCATCH_ZE 2u // divisions by zero too (FPSCR[ZE])

#define WL_FPCATCH_SITES 64u   // sites kept; an operation at a site beyond them is counted only
#define WL_FPCATCH_PER_SITE 4u // events kept (and logged) for each site
#define WL_FPCATCH_CHAIN 8u    // return addresses kept for each event (the link register first)

// The FPSCR's bits (PEM table 2-4 p2-8, "FPSCR Bit Settings"; bit 0 the most significant)
#define WL_FPSCR_FX 0x80000000u
#define WL_FPSCR_FEX 0x40000000u
#define WL_FPSCR_VX 0x20000000u
#define WL_FPSCR_OX 0x10000000u
#define WL_FPSCR_UX 0x08000000u
#define WL_FPSCR_ZX 0x04000000u
#define WL_FPSCR_XX 0x02000000u
#define WL_FPSCR_VXSNAN 0x01000000u
#define WL_FPSCR_VXISI 0x00800000u
#define WL_FPSCR_VXIDI 0x00400000u
#define WL_FPSCR_VXZDZ 0x00200000u
#define WL_FPSCR_VXIMZ 0x00100000u
#define WL_FPSCR_VXVC 0x00080000u
#define WL_FPSCR_VXSOFT 0x00000400u
#define WL_FPSCR_VXSQRT 0x00000200u
#define WL_FPSCR_VXCVI 0x00000100u
#define WL_FPSCR_VE 0x00000080u
#define WL_FPSCR_ZE 0x00000010u

// An operation's kinds (wl_fpcatch_kinds), each one of the FPSCR's exception bits
#define WL_FPCATCH_K_SNAN 0x001u  // VXSNAN: an operation on a signalling NaN
#define WL_FPCATCH_K_ISI 0x002u   // VXISI: inf - inf
#define WL_FPCATCH_K_IDI 0x004u   // VXIDI: inf / inf
#define WL_FPCATCH_K_ZDZ 0x008u   // VXZDZ: 0 / 0
#define WL_FPCATCH_K_IMZ 0x010u   // VXIMZ: 0 * inf
#define WL_FPCATCH_K_VC 0x020u    // VXVC: an ordered compare with a NaN (fcmpo)
#define WL_FPCATCH_K_SOFT 0x040u  // VXSOFT: software's request
#define WL_FPCATCH_K_SQRT 0x080u  // VXSQRT: the square root of a negative number (frsqrte)
#define WL_FPCATCH_K_CVI 0x100u   // VXCVI: a NaN, an infinity or a number too large converted to an integer
#define WL_FPCATCH_K_ZX 0x200u    // ZX with ZE set: a division by zero (x / 0, fres or frsqrte of 0)

// Event flags (WlFpcatchEvent.flags)
#define WL_FPCATCH_F_LATE 1u // SRR1[15]: SRR0 is the instruction after (an enable met an exception bit set)

typedef struct {
    uint32_t pc;    // the excepting instruction (SRR0)
    uint32_t fpscr; // the FPSCR as the exception found it (fields 4 and 7 read as 0)
    uint32_t flags; // WL_FPCATCH_F_*
    uint32_t thread;
    uint32_t chain_n;
    uint32_t chain[WL_FPCATCH_CHAIN]; // the link register, then the return addresses up the frame chain
} WlFpcatchEvent;

typedef struct {
    uint32_t events;        // operations caught
    uint32_t sites;         // sites kept
    uint32_t beyond;        // operations at sites beyond the table
    uint32_t threads_armed; // wl_fpcatch_thread_arm calls that armed a thread
    uint32_t enables;       // WL_FPCATCH_VE/ZE in force (0: off)
} WlFpcatchStats;

// The kinds an FPSCR image says an operation had (WL_FPCATCH_K_*): its invalid-operation bits, and
// ZX when ZE is set
uint32_t wl_fpcatch_kinds(uint32_t fpscr);
// The kinds' names, joined by '+' ("inf-inf", "0*inf+snan", "none"); the length written
size_t wl_fpcatch_kind_name(uint32_t kinds, char *out, size_t size);

// Installs the handlers and enables `enables` (WL_FPCATCH_VE, WL_FPCATCH_ZE) for every thread armed
// after it. Off the Wii: WL_ERR_UNSUPPORTED, nothing changed. 0: nothing.
WlResult wl_fpcatch_install(uint32_t enables);
uint32_t wl_fpcatch_enables(void);
// Arms the calling thread (FPSCR[VE], [ZE], MSR[FE0,FE1]) when the catcher is installed; else nothing
void wl_fpcatch_thread_arm(void);
// The calling thread disarmed (VE, ZE and MSR[FE0,FE1] clear) when the catcher is installed
void wl_fpcatch_thread_disarm(void);

// One operation (exception context on the Wii: no floating point, no lock, no call through a
// register). `chain`: `chain_n` return addresses, the link register first.
void wl_fpcatch_record(uint32_t pc, uint32_t fpscr, uint32_t flags, uint32_t thread, const uint32_t *chain,
                       uint32_t chain_n);
void wl_fpcatch_stats(WlFpcatchStats *out);
// Site `index` (0 .. stats.sites - 1): its instruction, its count and its kinds; false past the end
bool wl_fpcatch_site(uint32_t index, uint32_t *pc, uint32_t *count, uint32_t *kinds);
// The events recorded since the last call, one line each ("fpcatch: ..."), and a line of the counts by
// site when anything is new; nothing when nothing is. `final`: the counts line even when nothing is new.
void wl_fpcatch_log(const char *tag, bool final);
// One event's line (what wl_fpcatch_log writes after its tag): the length written
size_t wl_fpcatch_event_line(const WlFpcatchEvent *e, uint32_t nth, uint32_t site_count, char *out, size_t size);
// Forgets every record (the tests)
void wl_fpcatch_reset(void);

#if (defined(__PPC__) || defined(__powerpc__)) && !defined(__powerpc64__)
// The FPSCR read with mcrfs (no floating-point register touched) and its exception bits cleared but
// OX, UX, XX and (ZE clear) ZX, which go back: what an invalid operation set, so FEX is 0 after.
// Fields 4 and 7 read as 0. The FP unit must be on (MSR[FP]); r0, r3, r4 and CR are used (CR put back).
uint32_t wl_fpcatch_fpscr_take(void);
#endif

#ifdef __cplusplus
}
#endif
