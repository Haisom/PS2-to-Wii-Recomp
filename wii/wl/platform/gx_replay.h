// SPDX-License-Identifier: MIT
// A GX recording (gx_record.h) played again on a GX: the commands the console's player (wl_gxplay.dol,
// xbox/tests/gpu/gxplay_console.c) sends to the real GX, made here, free of libogc, so the host checks them byte for
// byte (xbox/tools/gxfifo_play --console-stream plays them through wl/gxsoft against the recording itself).
//
// A recording's commands name main memory as the recorded program had it (vertex arrays, textures, TLUTs, EFB copies'
// destinations, display lists). The player has its memory elsewhere, so it plays a recording in two passes over its
// records: the plan (every range the frame reads or writes: its 'M' records, each draw's textures and indexed
// arrays from the array's base, the copies' destinations, the TLUT loads, the picture's bands; merged into extents
// and laid end to end in one pool), then the play: the register file at the frame's start sent as commands (the EFB
// first cleared as the frame before left it: the copy-clear colour and the far depth), the TLUTs loaded, the
// memory records written into the pool as they come (GX drained first, so no draw before reads the new bytes), and
// the frame's commands with every address moved into the pool: CP's array bases (0xA0-0xAF), BP's texture images
// (0x94-0x97, 0xB4-0xB7), the copy destination (0x4B), the TLUT load's source (0x64) and the preload's (0x60); a
// display list's bytes sent in its place, moved the same way. An address no extent holds (a register set but never
// read) goes to a zeroed corner of the pool.
//
// Draws are numbered as the host player numbers them (gxfifo_player.h: the primitives of at least one vertex, from
// 0): a play may stop after draw N (the EFB as the first N left it), leave chosen draws out, drain GX after every
// draw (sync: the drain's time is the draw's cost on the GPU, and a hang is named by the draw after the last drain
// that came back), or invalidate the vertex and texture caches after every memory record (whether a fault is a
// stale cache).
//
// A command of more than its first bytes (a primitive and its vertices, an XF load and its words) is held back whole
// until its last byte, whatever records it is cut between. The recorder writes a primitive's memory (the vertices its
// indices name) when the primitive ends, so an 'M' record can arrive inside it; sent as they came, the command's first
// bytes reach GX's FIFO before the memory they read is written, and the drain before that write (a draw-sync token:
// two BP commands and a flush) lands inside the primitive as its vertex bytes, the rest read as commands: card 39's
// player hung GX so at its second draw in every play. Held, the record's memory is written (after a drain at a
// command's end) before any byte of the command is sent. The option nohold sends the bytes as they come (card 39's).
#ifndef WL_PLATFORM_GX_REPLAY_H
#define WL_PLATFORM_GX_REPLAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wl/base/base.h"
#include "wl/platform/gx_record.h"

enum {
    WL_GX_REPLAY_RANGES = 32,               // draw ranges a play's leave= / only= takes
    WL_GX_REPLAY_BANDS = 64,                // the picture's bands kept ('B')
    WL_GX_REPLAY_VOID = 0x10000,            // the pool's corner for addresses no extent holds
    WL_GX_REPLAY_DRAIN_BYTES = 0x40000,     // commands sent between two drains at most (a hang found before the
                                            // FIFO's ring fills and the writer waits on it for ever)
    WL_GX_REPLAY_POOL_MAX = 48u << 20,      // a plan larger than this is refused
    WL_GX_REPLAY_HOLD_MAX = 4u << 20,       // a command held whole at most (larger: sent in pieces, counted)
    WL_GX_REPLAY_EFB_WIDTH = 640,           // the EFB whole: cleared before a play, read back after it
    WL_GX_REPLAY_EFB_HEIGHT = 528
};

typedef struct WlGxDrawRange {
    uint32_t first, last; // draws first..last, both in
} WlGxDrawRange;

typedef struct WlGxReplayOptions {
    uint32_t stop_after; // 0: every draw; else the first N, the commands after the N-th not sent
    WlGxDrawRange leave[WL_GX_REPLAY_RANGES];
    uint32_t leaves;
    bool only;       // the ranges are the draws sent (all others left out)
    bool sync;       // GX drained after every draw sent
    bool invalidate; // the vertex cache and the texture cache invalidated after every memory record
    bool no_hold;    // a command cut between records sent in pieces as they come (not held whole)
} WlGxReplayOptions;

// "12,40-45" into the options' ranges (added to those there); false: not a list of draws, or more than
// WL_GX_REPLAY_RANGES ranges
bool wl_gx_replay_parse_draws(WlGxReplayOptions *o, const char *text);
// draw `index` left out by the options
bool wl_gx_replay_left_out(const WlGxReplayOptions *o, uint32_t index);
// A play list's word into the options: "stop=N", "leave=LIST", "only=LIST", "sync", "inval", "nohold" (false: none
// of them)
bool wl_gx_replay_parse_option(WlGxReplayOptions *o, const char *word);
// The options as text ("stop=N leave=a-b,c sync inval nohold", "only=..." for only; "" for a whole play)
void wl_gx_replay_options_text(const WlGxReplayOptions *o, char *out, size_t cap);

typedef struct WlGxReplaySink {
    void *user;
    // bytes for GX's FIFO, in order (whole commands, or a primitive's or an XF load's bytes in pieces)
    void (*fifo)(void *user, const uint8_t *b, uint32_t n);
    // everything sent done by GX (false: it never was: the play ends there, the hang noted)
    bool (*drain)(void *user);
    // the player wrote `bytes` at `cpu` in the pool (the console: flushed from the data cache to memory)
    void (*memory)(void *user, void *cpu, uint32_t bytes);
    // draw `index` (its opcode and vertices) sent, or left out, after its bytes (and its drain, with sync)
    void (*draw)(void *user, uint32_t index, uint8_t opcode, uint32_t vertices, bool sent);
} WlGxReplaySink;

typedef struct WlGxReplayExtent {
    uint32_t start, end; // recorded addresses (32-byte aligned)
    uint32_t pool;       // its offset in the pool
} WlGxReplayExtent;

typedef struct WlGxReplayStats {
    uint32_t ranges, extents, too_large;       // the plan: ranges seen, extents made, ranges refused
    uint32_t pool_bytes, tlut_bytes;           // the pool (extents, TLUT and clear scratch, the corner)
    uint32_t frame_draws;                      // the plan: the frame's draws
    uint32_t draws, sent, left_out;            // draws numbered, sent, left out
    uint32_t memory_records, tluts, drains, relocated, unmapped;
    uint32_t lists, lists_unplanned, lists_nested; // display lists sent in place; not planned (their bytes are
                                                   // not read by the plan); inside another (not sent)
    uint32_t held_records; // memory records that came inside a command held whole (written before its bytes)
    uint32_t held_max;     // the largest command held whole (bytes)
    uint32_t unheld;       // commands too large to hold (WL_GX_REPLAY_HOLD_MAX), sent in pieces
    uint64_t memory_bytes, fifo_bytes;
    bool stopped;  // stop_after reached
    bool lost;     // a command GX does not know, or a primitive of a size not known: the rest not sent
    bool hung;     // a drain never came back
    // with hung: the hang is in draws hung_from..hung_to or the commands after them (hung_from: the first draw a
    // drain did not confirm done; hung_to: the last sent before the drain that never came back; with sync both are
    // the draw itself)
    uint32_t hung_from, hung_to;
} WlGxReplayStats;

typedef struct WlGxReplay {
    WlGxReplayOptions opt;
    WlGxReplaySink sink;
    WlGxRegs regs, snap; // the register file as the commands go; as the frame began ('S')
    WlGxParser parser;
    WlGxReplayStats stats;
    bool playing, state_done, restored;
    // the recording's set-up ('I', 'B')
    uint32_t fb_width, efb_height, band_rows, band_count, band[WL_GX_REPLAY_BANDS];
    // the plan
    WlGxReplayExtent *ext;
    uint32_t ext_n, ext_cap;
    uint32_t tlut_at, tlut_used, clear_at, void_at; // pool offsets of the scratch parts
    // the pool
    uint8_t *pool;
    uint32_t pool_phys;
    // the walker: a command's first bytes, then the bytes of a primitive's vertices or an XF load's words
    uint8_t head[16];
    uint32_t head_n, pass_left, since_drain;
    bool pass_emit, pass_prim, prim_sent, pending;
    // a command cut between records, held whole until its last byte (sent by command_end)
    uint8_t *hold;
    uint32_t hold_n, hold_cap;
    bool holding;
    uint8_t prim_op;
    uint32_t prim_count;
} WlGxReplay;

// The plan begins (the options as given; the record entry points below gather it)
void wl_gx_replay_init(WlGxReplay *rp, const WlGxReplayOptions *opt, const WlGxReplaySink *sink);
void wl_gx_replay_free(WlGxReplay *rp);

// The records, in the file's order, in each pass (the plan: the same calls). 'I', 'S', 'T', 'B' and 'E' whole; 'C'
// in pieces as they come; an 'M' through memory_begin/end. 'P', 'Q' and unknown tags are not the play's.
void wl_gx_replay_record(WlGxReplay *rp, char tag, const uint8_t *payload, uint32_t n);
void wl_gx_replay_commands(WlGxReplay *rp, const uint8_t *b, uint32_t n);
// An 'M' record's `bytes` for `address`: where the player puts them (GX drained first when commands were sent since
// the last drain); NULL in the plan (the range noted), once the play ended, or for a range not planned
uint8_t *wl_gx_replay_memory_begin(WlGxReplay *rp, uint32_t address, uint32_t bytes);
// The bytes put at `cpu` (memory_begin's): flushed (sink.memory), the caches invalidated with `invalidate`
void wl_gx_replay_memory_end(WlGxReplay *rp, uint8_t *cpu, uint32_t bytes);

// The plan made: the extents laid out; the pool's size. WL_ERR_NOMEM over WL_GX_REPLAY_POOL_MAX or out of memory.
WlResult wl_gx_replay_plan_end(WlGxReplay *rp, uint32_t *pool_bytes);
// The play begins over the pool (pool_bytes of it at `cpu`, 32-byte aligned, at GX address `phys`, zeroed by the
// caller and in memory): the register file set back. The records again, from the first.
void wl_gx_replay_play_begin(WlGxReplay *rp, uint8_t *cpu, uint32_t phys);
// The play ended: GX drained. False: lost or hung (stats)
bool wl_gx_replay_play_end(WlGxReplay *rp);

// A recorded address in the player's memory (GX's address; the corner for one no extent holds), and where the
// player's processor reaches `bytes` of it (NULL: not in an extent whole)
uint32_t wl_gx_replay_address(const WlGxReplay *rp, uint32_t recorded);
uint8_t *wl_gx_replay_cpu(const WlGxReplay *rp, uint32_t recorded, uint32_t bytes);

// ---- the console player's file (wl_gxplay.dol's sd:/gxplay/out/<name>.gxo) -------------------------------------
//
// "WLGXPLAY", u32 version (1), then records as a recording's (a tag byte, a u32 length, that many bytes; numbers
// little-endian):
//   'I' text: "key value" lines (the play's name, its recording, the options, the stats above, the times)
//   'B' the recording's 'B' (its band count, rows a band and the recorded addresses); then a 'Q' a band: the band's
//       memory as the console's play left it (as a recording's 'Q': the picture's copies played again)
//   'F' u32 width, u32 rows, then the EFB's colour as an RGBA8 copy of it wrote it (GX's tiles), after the play
//   'Z' u32 width, u32 rows, then the EFB's depth as a Z24X8 copy wrote it (the tiles of RGBA8: Z's high byte in R)
//   'D' with sync: a draw a 20 bytes: u32 index, u32 opcode, u32 vertices, u32 microseconds from the drain before
//       it to its own (its commands written and drawn), u32 microseconds its own drain waited (GX's part after the
//       last byte was written)
//   'E' the end (the file whole)
#define WL_GX_PLAY_VERSION 1u

#endif
