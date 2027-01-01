// SPDX-License-Identifier: MIT
// What gx_wii.c gives the other GX files of this directory (gx_target_wii.c). Not for applications.
#pragma once

#include <stdbool.h>
#include <stdint.h>

// The copy filter for EFB copies to textures: off (the display copy's deflicker filter blurs them),
// or the video mode's own for the copy to the XFB. Writes GX_SetCopyFilter.
void wl_gx_wii_copy_filter(bool display);
// GX commands were submitted behind the shadow's back (wl_gx_peek_rgba then syncs first).
void wl_gx_wii_note_commands(void);
// a texture copy out of the EFB made (WlGxStats.efb_copies)
void wl_gx_wii_note_efb_copy(void);
// GX's texture cache invalidated (GX_InvalidateTexAll) by any file (WlGxStats.tex_invalidates)
void wl_gx_wii_note_tex_invalidate(void);
// Texture maps loaded behind gx_direct_wii.c's back (bit n: GX_TEXMAPn): what they hold is unknown
// to it, so its next wl_gx_direct_texture on them loads.
void wl_gx_wii_texmaps_forget(uint32_t maps);
// Texture maps given a texture behind its back (forgotten, as above, and counted as loaded by
// WL_GX_CHECK's empty-map finding).
void wl_gx_wii_texmaps_loaded(uint32_t maps);
// wl_gx_invalidate_shadow forgetting only the texture maps of the mask `maps` (wl_gx_direct_begin's, with the
// maps as a cache: gx_shadow.h)
void wl_gx_wii_invalidate_shadow_maps(uint32_t maps);
// The same after wl/platform's own GX work, which forgot the maps it loaded (wl_gx_wii_texmaps_loaded): the
// others' textures kept with the maps as a cache (gx_shadow.h), all forgotten without it.
void wl_gx_wii_invalidate_shadow_own(void);
// TLUT slot `slot` loaded behind wl_gx_tlut_load's back (by the direct layer): its next load sends.
void wl_gx_wii_tlut_forget(uint32_t slot);
// The texture memory's cache and TLUT regions set up as WlGxBisect.regions_libogc says (after GX_Init and
// whenever the switch changes): texture maps and TLUT slots forgotten, GX's texture cache invalidated.
void wl_gx_wii_regions_apply(void);
// A frame begun: the bisection's count of primitives (WlGxBisect.max_draws) starts again.
void wl_gx_wii_bisect_frame(void);
// A draw-sync token sent into the FIFO now (0 before wl_gx_init): hwcount.h's marks.
uint32_t wl_gx_wii_mark_token(void);
// A draw-sync token sent now and waited for with wl_gx_sync's timeout, no wait work run and no idle call (the
// caller's lock kept): the switch gxdrawsync's wait after a primitive (gx_direct.h, wl_gx_direct_draw_sync). false
// on timeout or before wl_gx_init.
bool wl_gx_wii_draw_sync(void);
// Before a primitive (its state given, not its command): a fence's token put off (wl_gx_fence) sent if it is due
// now (gx_shadow.h, wl_gx_shadow_token_due).
void wl_gx_wii_token_due(void);

// The GPU hang report (gx_hang_wii.c): started by wl_gx_init; an event for its ring of the last
// GX events (kind a letter, gx_hang_wii.c's event_name; two numbers); and what gx_wii.c knows of
// the frame (safe in an interrupt: plain reads).
void wl_gx_wii_hang_init(void);
void wl_gx_wii_hang_event(char kind, uint32_t a, uint32_t b);
// The GP metric group hwcount last selected ("none" before any; hwcount_wii.c): what the CP's counters count.
const char *wl_gx_wii_gp_group(void);
#ifdef WL_GX_CHECK
#include "wl/platform/tev.h"
// the TEV program last applied (wl_tev_apply), NULL before the first: WL_GX_CHECK builds only
const WlTevProgram *wl_gx_wii_tev_last(void);
#endif
void wl_gx_wii_hang_state(uint32_t *token_sent, uint32_t *frames_ended, bool *in_frame);
// The calling thread made libogc's GX thread (the one it suspends at the FIFO's high-water mark)
// when it is not already.
void wl_gx_wii_own_thread(void);
// Whether a primitive's vertices are being written (gx_direct_wii.c: between its GX_Begin and GX_End).
bool wl_gx_wii_in_primitive(void);
// The primitive ended: a draw-sync token asked for inside it is sent now (gx_wii.c's send_token).
void wl_gx_wii_primitive_ended(void);
// A frame begins: the GX rules' feed (gx_direct_wii.c, armed with fifoverify: gx_rules.h) started or caught up.
void wl_gx_wii_rules_frame(void);
// A display list was called: its bytes watched until the next frame, armed with wl_gx_direct_rules alone.
void wl_gx_wii_rules_list(const void *list, uint32_t bytes);
// The GX recording (gx_record_wii.c, gx_record.h): its shadow begun right after GX_Init (armed before), the ring read
// at a frame's start (a request begun or ended there) and at a primitive's end
void wl_gx_wii_record_start(void *fifo, uint32_t bytes);
void wl_gx_wii_record_frame(void);
void wl_gx_wii_record_pump(void);
extern bool wl_gx_wii_record_on; // (the shadow runs: a primitive's end calls wl_gx_wii_record_pump)
// The switch gxstatefull (gx_statefull.h): at a frame's start, the shadow's register file sent to GX (the pipe flushed,
// the ring read first)
extern bool wl_gx_wii_statefull_on;
void wl_gx_wii_statefull_frame(void);
// The recorded frame's picture copied at its end (wl_gx_end_frame, after a shot's copies), into the recorder's own
// bands: never the shot's, which wl_gx_shot_done widens in place (card 38's menu.gxf: its bands shared with a set's
// shot, widened to 640 and read as the 480 copied)
void wl_gx_wii_record_copy(void);
// The finished picture into `count` bands of `band_rows` rows (GX's RGBA8 tiles) as a shot copies it, never widened:
// with the display copy narrow, the picture's columns alone. The copy's EFB column and width to *x, *w. Within
// wl_gx_end_frame only (before its display copy)
void wl_gx_wii_copy_picture(void *const *bands, uint32_t count, uint32_t band_rows, uint32_t *x, uint32_t *w);
