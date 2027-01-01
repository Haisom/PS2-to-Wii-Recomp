// SPDX-License-Identifier: MIT
// The Graphics Synthesizer replaced by GX: the backend the GS front end (runtime/src/gs/gs.cpp, built with
// PS2_GPU) hands its primitives, image transfers and display to (runtime/src/gs/gpu/gpu.hpp). Nothing here keeps
// the GS's 4 MiB of memory: what the game uploads is kept per destination as it came (slots), a texture is a
// slot made into a GX image once, a palette a slot made into a TLUT, and a frame buffer is the EFB or a copy
// of it. On the Wii this draws through libogc's GX, on the host through wl/gxsoft (for comparing with the
// software GS).
//
// What it does not do yet is counted and named once in the log (`[gx] ...`).
#include "ps2/spans.hpp"
#include "gs/strip_lights.hpp"
#include "ps2/phase.hpp"
#include "gs/gpu/gpu.hpp"

#include "ps2/memory.hpp"
#include "ps2/system.hpp"
#include "ps2/root.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_map>
#include <vector>

#include "host/platform_start.hpp"

extern "C" {
#include "wl/codec/gx_tex.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/gx_direct_list.h"
#include "wl/platform/gx_shadow.h"
#include "wl/platform/gx_target_internal.h"
#include "wl/platform/mem_census.h"
#include "wl/platform/platform.h"
#include "wl/platform/tev.h"
#if !defined(__wii__)
#include "wl/gxsoft/gxsoft.h"
#endif
}

namespace ps2::gs::gpu {

void lists_ask();  // (below: the lists' rooms and the frame overlap, at the first frame or list)

Mode g_current_mode = Mode::off;

namespace {

constexpr std::uint32_t kEfbW = 640, kEfbH = 480;
constexpr std::uint32_t kMaxVerts = 768;

// ---- what is missing, said once ---------------------------------------------------------------------------------------

// (by the text's address, each a literal of this file: a draw that lacks something asks every time, a state change with
// a highlight texture function or an alpha test's other way among them, and a string made and looked up in a map for
// each was an allocation and a walk through the heap a call)
void once(const char *what, std::uint32_t a = 0, std::uint32_t b = 0) {
    static const char *seen[48];
    static std::uint32_t count = 0;
    for (std::uint32_t i = 0; i < count; ++i)
        if (seen[i] == what) return;
    if (count < 48) seen[count++] = what;
    std::fprintf(stderr, "[gx] not done yet: %s (0x%X, 0x%X)\n", what, a, b);
}

// Memory GX reads by its address (an image, a palette, a copy of the EFB, a display list) must stay as it is until GX
// has read it. A frame's end does not wait for GX (wl_gx_set_frame_overlap: GX may be a frame behind, and the wait
// was half a millisecond of every frame in Dolphin), so what is freed is let go two frames' ends later (free32), and
// what is written again in place (a palette) is not one of the last two frames' (settled).
bool g_overlap = false;
std::vector<void *> g_retired[2];  // freed in the frame being built, and in the one before
// (the kept lists' room of a title's own, gs::set_kept_room: a block it gave goes back to it)
KeptAlloc g_kept_alloc = nullptr;
KeptRelease g_kept_release = nullptr;
void release_block(void *p) {
    if (!(g_kept_release && g_kept_release(p))) std::free(p);
}
void free32(void *p) {
    if (!p) return;
    if (g_overlap) g_retired[0].push_back(p);
    else release_block(p);
}
void retire_frame() {
    for (void *p : g_retired[1]) release_block(p);
    g_retired[1].clear();
    g_retired[0].swap(g_retired[1]);
}
// (everything GX was given is drawn: nothing is read any more of what was freed)
void settle() {
    if (!g_overlap) return;
    (void)wl_gx_sync();
    for (auto &list : g_retired) {
        for (void *p : list) release_block(p);
        list.clear();
    }
}
bool evict_image();
bool shed_raw(const struct Slot *keep);
const struct Slot *g_building = nullptr;  // (the slot whose image is being made: its pixels kept, alloc32_try)
unsigned long drop_stale_copy(std::uint64_t age = 30);
unsigned long drop_empty_copy();
unsigned long drop_unbound_image(std::uint64_t age = 30);
void say_holdings();
// (give_back, below: nothing of this file's is freed for another's allocation while one of these is alive)
unsigned long give_back(unsigned long);
extern int g_busy;
struct Busy {
    Busy() { ++g_busy; }
    ~Busy() { --g_busy; }
};
// (nullptr when every way of making room has been tried. On the console a fight's heap runs short every frame: each step
// lets go of a batch before it waits for GX once, not one thing a wait, and a size that failed after every step is not
// tried that way again for a second, so that a copy that cannot fit, asked for every frame, does not empty the caches
// and wait for GX every frame: the console's fight spent 13% of its time so)
void *alloc32_try(std::size_t bytes) {
    const std::size_t rounded = (bytes + 31u) & ~static_cast<std::size_t>(31);
    void *p = std::aligned_alloc(32, rounded);
    if (p) return p;
    static std::size_t failed = ~std::size_t{0};
    static std::uint64_t failed_at = 0;
    const std::uint64_t now = ps2::frame_count();
    if (rounded >= failed && now - failed_at < 60) return nullptr;
    const auto batch = [](auto &&step) {
        int n = 0;
        while (n < 16 && step()) ++n;
        return n;
    };
    // (what is let go here waits two frames' ends for GX, free32: settle() gives it back now, after a wait for GX)
    while (!p && batch([] { return evict_image(); })) settle(), p = std::aligned_alloc(32, rounded);
    if (!p && g_overlap) {
        settle();
        p = std::aligned_alloc(32, rounded);
    }
    // (then the uploads' pixels no draw has asked for yet, the oldest first; never those of the slot whose image this
    // allocation is for, g_building: its pixels let go under slot_image's feet were read as a null pointer, the
    // console's crash in a fight short of heap)
    while (!p && shed_raw(g_building)) p = std::aligned_alloc(32, rounded);
    // (and the copies of buffers long out of use or empty, and the images no draw has used lately)
    while (!p && batch([] { return drop_stale_copy() || drop_empty_copy() || drop_unbound_image(); })) settle(), p = std::aligned_alloc(32, rounded);
    // (then whoever else keeps memory to save work: host/platform_start.hpp. Not for a block of 256 KB or more: what
    // they keep is small blocks all over the heap, which seldom make one that large when let go, and a 640x448 copy
    // that could not fit had Tekken 5's kept parts all let go, made again over the next frames, once a second)
    while (!p && rounded < (256u << 10) && ps2wii::reclaim(static_cast<unsigned long>(bytes))) p = std::aligned_alloc(32, rounded);
    if (!p) {
        failed = std::min(rounded, now - failed_at < 60 ? failed : ~std::size_t{0});
        failed_at = now;
    } else if (rounded >= failed) {
        failed = ~std::size_t{0};
    }
    return p;
}
void *alloc32(std::size_t bytes) {
    void *const p = alloc32_try(bytes);
    if (!p) {
        std::fprintf(stderr, "[gx] no memory for %zu bytes\n", bytes);
        // (what the heap holds as it fails: the census's lines, and what of it is this file's)
        wl_mem_census_log("gx", true);
        say_holdings();
        std::abort();
    }
    return p;
}

std::uint32_t psm_bits(std::uint32_t psm) {
    switch (psm) {
    case PSMCT24: return 24;
    case PSMCT16: case PSMCT16S: return 16;
    case PSMT8: case PSMT8H: return 8;
    case PSMT4: case PSMT4HL: case PSMT4HH: return 4;
    default: return 32;
    }
}

// PS2_GX_STATS=1: what a frame sends to GX, on the log every 60 presents (a draw call and a change of state each cost the
// host of an emulator far more than they cost the console).
struct Stats {
    std::uint32_t strips = 0, vertices = 0, batches = 0, applies = 0, binds = 0, colour_copies = 0, depth_copies = 0, depth_restores = 0, copy_draws = 0, images = 0, presents = 0, palettes = 0, end_us = 0, transformed = 0, transforms = 0, kept = 0, room_most = 0;
} g_stats;
// (asked when first needed: the Wii's runner sets its --env switches after the static objects are made)
bool stats_on() {
    static const bool on = std::getenv("PS2_GX_STATS") != nullptr;
    return on;
}
std::uint32_t g_host_uploads[2];  // (host_upload: pictures found there already; gone the usual way)
std::uint32_t g_bound_counts[2];  // (bind_texture: binds taken as kept; made the long way)
std::uint32_t g_texture_only[2];  // (prepare: setups whose texture alone was another; setups made ready whole)
void print_stats(std::uint32_t frames) {
    const Stats &t = g_stats;
    if (!frames) return;
    std::fprintf(stderr, "[gx] a frame: %u pictures from host code found where they were, %u taken as uploads; %u binds as kept, %u made; %u setups with the texture alone another, %u made ready whole\n", g_host_uploads[0] / frames,
                 g_host_uploads[1] / frames, g_bound_counts[0] / frames, g_bound_counts[1] / frames, g_texture_only[0] / frames, g_texture_only[1] / frames);
    g_texture_only[0] = g_texture_only[1] = 0;
    g_host_uploads[0] = g_host_uploads[1] = 0;
    g_bound_counts[0] = g_bound_counts[1] = 0;
    {
        // (how often the processor waited for GX to catch up: each wait is time it does nothing else in)
        static std::uint32_t waits_before = 0;
        WlGxStats st;
        wl_gx_stats(&st);
        std::fprintf(stderr, "[gx] a frame: %u.%u waits for GX, %u palettes made, %u us of the console's time in the frame's end\n", (st.gpu_waits - waits_before) / frames,
                     (st.gpu_waits - waits_before) * 10 / frames % 10, t.palettes / frames, t.end_us / frames);
        waits_before = st.gpu_waits;
    }
    std::fprintf(stderr, "[gx] a frame: %u strips and %u batches (%u vertices), %u state changes, %u texture binds, %u images built, copies: %u colour %u depth, %u depth restores, %u copies drawn\n",
                 t.strips / frames, t.batches / frames, t.vertices / frames, t.applies / frames, t.binds / frames, t.images / frames, t.colour_copies / frames, t.depth_copies / frames,
                 t.depth_restores / frames, t.copy_draws / frames);
    std::fprintf(stderr, "[gx] a frame: %u strips through the transform unit, %u of them with something of it set anew, %u drawn from lists that were kept; %u KB of the lists' room used at most\n",
                 t.transformed / frames, t.transforms / frames, t.kept / frames, t.room_most >> 10);
}
// (a headless run presents nothing: its numbers come as it ends, over the frames since the first draw)
struct StatsAtExit {
    std::uint64_t first_frame = 0;
    ~StatsAtExit() {
        if (stats_on() && !g_stats.presents && first_frame) print_stats(static_cast<std::uint32_t>(ps2::frame_count() - first_frame));
    }
} g_stats_at_exit;

// ---- slots: what the game uploaded, per destination ----------------------------------------------------------------------

// What was written last where: an upload and a frame buffer drawn at the same address take turns as the texture there.
std::uint32_t g_clock = 1;

struct Slot {
    std::uint32_t dbw = 0, psm = 0, w = 0, h = 0;
    std::uint32_t stamp = 0;          // g_clock at its last upload
    std::uint32_t version = 0;        // counts the changes of `data`
    std::uint64_t key = 0;            // of a whole upload at (0, 0): its size and a sample of its bytes
    std::size_t bytes = 0;            // of that upload
    bool raw_gone = false;            // `data` was let go after the image was made
    std::vector<std::uint8_t> data;   // the pixels as they came: rows of w pixels, bits packed as the transfer packs them
    // the GX image made of it (indexed, or RGBA8), and which version it shows; `cached`: the image is that entry of
    // g_images (a whole upload's, found by its content), else the slot's own
    struct Image *cached = nullptr;
    void *image = nullptr;
    std::size_t image_bytes = 0;
    std::uint32_t image_version = ~0u, image_w = 0, image_h = 0;
    std::uint8_t image_format = 0;
    std::uint64_t image_texa = 0;     // what its alphas were made from (a 16- or 24-bit picture: texa_of)
    // (a picture host code wrote as GX tiles, gs.hpp host_picture: its columns where they lie in the game's memory,
    // `data` unused)
    std::uint32_t host_w = 0;  // the columns' width (0: not such a slot)
    bool host_yuv = false;     // its columns are gs::kHostYuv planes (host_yuv_image), not RGB5A3 tiles
    std::vector<const std::uint8_t *> host_columns;
    // (each column's picture as host code last said it, HostPicture::generation, and as the image was made from: a
    // movie's picture sent again every frame while the stream gives a new one every other is not made again)
    std::vector<std::uint32_t> host_generations, image_generations;
    // (host_upload: where the whole picture the slot holds lay in the game's memory when it came by a game's host
    // code, a few of its words, and how often the same has come since; nullptr: not such a picture)
    const std::uint8_t *source = nullptr;
    std::uint32_t source_glance = 0, source_same = 0;
};

std::map<std::uint32_t, Slot> g_slots;  // by DBP
// (the same by a table: a slot is never taken out of the map, only emptied, so its place stands. A bind looks two up,
// the picture's and its palette's, and each look through the map was a walk over half a dozen of its nodes, all over
// the heap.)
Slot *g_slot_at[0x4000];
inline Slot *slot_at(std::uint32_t dbp) { return g_slot_at[dbp & 0x3FFFu]; }

struct Upload {
    bool active = false;
    std::uint32_t dbp = 0, dbw = 0, psm = 0, x = 0, y = 0, w = 0, h = 0;
    std::size_t need = 0;
    std::vector<std::uint8_t> held;
} g_upload;

// What tells one upload's pixels from another's: the size, the format and a hash of every third word (a stride that
// is odd against the rows, so each column of words is read every third row). The images are found by it (g_images), so
// two pictures must not share it: a sample of sixty words did, for the sparse ones (two pages of a font).
std::uint64_t sample_key(const std::uint8_t *data, std::size_t bytes, std::uint32_t w, std::uint32_t h, std::uint32_t psm) {
    std::uint32_t k = 0x811C9DC5u;
    // (two words a multiplication, the second turned and added to the first's exclusive or: a megabyte and a half goes
    // through here every frame of Tekken 5, a hundred and fifty small pictures and palettes of it whole, and a
    // multiplication is five of the console's cycles where a load is one)
    const auto mix2 = [&](std::uint32_t a, std::uint32_t b) __attribute__((always_inline)) { k = ((k ^ a) + ((b << 15) | (b >> 17))) * 0x9E3779B1u; };
    const auto mix = [&](std::uint32_t v) __attribute__((always_inline)) { k = (k ^ v) * 0x9E3779B1u; };
    const std::size_t words = bytes / 4;
    const std::size_t step = bytes <= 4096 ? 1 : 3;
    std::uint32_t v;
    // (four words a turn; then the few that are left)
    typedef std::uint32_t __attribute__((__may_alias__, __aligned__(1))) Word;
    const Word *p = reinterpret_cast<const Word *>(data);
    std::size_t left = (words + step - 1) / step;
    // (the words 256 bytes on touched ahead, a line every turn or two: the console fetches nothing ahead of its own,
    // and the game's memory is in MEM2, ~150 cycles a line; a touch past the end is no fault)
    for (; left >= 4; left -= 4, p += 4 * step) {
        __builtin_prefetch(reinterpret_cast<const std::uint8_t *>(p) + 256);
        mix2(p[0], p[step]);
        mix2(p[2 * step], p[3 * step]);
    }
    for (; left; --left, p += step) mix(*p);
    if (words) {
        std::memcpy(&v, data + (words - 1) * 4, 4);
        mix(v);
    }
    for (std::size_t i = words * 4; i < bytes; ++i) mix(data[i]);
    k ^= k >> 16;
    k *= 0x85EBCA6Bu;
    k ^= k >> 13;
    return (static_cast<std::uint64_t>(w) << 52) ^ (static_cast<std::uint64_t>(h) << 40) ^ (static_cast<std::uint64_t>(psm) << 32) ^ k ^ (1ull << 63);
}

// Eight words of an upload, spread over it: what tells, most of the time, that pixels which come from the same place
// in the game's memory as last time are the same pixels (store_upload). (Thirty-two were 2.8% of the console's fight
// frame: each a miss in the game's memory, MEM2, ~150 cycles, a hundred and fifty uploads a frame. Another picture
// put where one was differs in nearly every word; one that changes in a few places shows at the whole read, every
// sixty-fourth time.)
std::uint32_t glance_key(const std::uint8_t *data, std::size_t bytes) {
    typedef std::uint32_t __attribute__((__may_alias__, __aligned__(1))) Word;
    const Word *const p = reinterpret_cast<const Word *>(data);
    constexpr std::size_t kLooks = 8;
    const std::size_t step = bytes / (4 * kLooks);
    std::uint32_t k = 0;
    // (the word looked at in each eighth moves on by five from part to part; counted, not divided for)
    const Word *at_word[kLooks];
    for (std::size_t i = 0, at = 0, off = 0; i < kLooks; ++i, at += step) {
        at_word[i] = p + at + off;
        __builtin_prefetch(at_word[i]);
        off += 5;
        while (off >= step) off -= step;
    }
    for (std::size_t i = 0; i < kLooks; ++i) k = ((k << 3) | (k >> 29)) ^ *at_word[i];
    return k;
}

// The uploads seen lately, by where their pixels lay in the game's memory: the key they had, a few of their words,
// and how often the same came from there since (store_upload).
struct Source {
    const std::uint8_t *at = nullptr;
    std::size_t bytes = 0;
    std::uint64_t key = 0;
    std::uint32_t glance = 0, same = 0, used = 0;
};
constexpr std::uint32_t kSources = 1024;
Source g_sources[kSources];
// The place of the pixels at `data` among them: the one that holds them, else the one of four in a row that was
// looked at longest ago. (One place each: of Tekken 5's hundred and seventy pictures a frame some twenty shared
// theirs with another and were read whole every frame, 150 KB of it.)
Source &source_of(const std::uint8_t *data) {
    static std::uint32_t clock = 0;
    const std::uint32_t first = static_cast<std::uint32_t>((reinterpret_cast<std::uintptr_t>(data) >> 4) * 2654435761u) >> 22;
    Source *oldest = &g_sources[first];
    for (std::uint32_t k = 0; k < 4; ++k) {
        Source &s = g_sources[(first + k) & (kSources - 1)];
        if (s.at == data) {
            s.used = ++clock;
            return s;
        }
        // (the clock's turn-over makes an old place look new once in four thousand million uploads)
        if (s.used < oldest->used) oldest = &s;
    }
    oldest->used = ++clock;
    return *oldest;
}

// The blocks (of 256 bytes) a picture of w by h pixels takes from its base.
std::uint32_t blocks_of(std::uint32_t w, std::uint32_t h, std::uint32_t psm) {
    const std::uint32_t bits = psm == PSMCT24 || psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH ? 32u : psm_bits(psm);
    return std::max<std::uint32_t>(1, (w * h * bits / 8 + 255) / 256);
}

// The images of whole uploads, by content. A game that keeps more textures than the GS has memory for uploads them over
// each other frame after frame (Tekken 5: two hundred a frame, 1.5 MB): the picture built for one is kept after its slot
// is written over, and the next upload of the same pixels finds it instead of building it again. An image some slot
// shows stays; the others go, the longest unused first, when the images pass kImageBudget or memory runs out.
struct Image {
    std::uint32_t w = 0, h = 0;
    std::uint8_t format = 0;
    std::uint64_t texa = 0;  // (texa_of: what a 16- or 24-bit picture's alphas were made from)
    void *pixels = nullptr;
    std::size_t bytes = 0;
    std::uint32_t refs = 0, used = 0;
    std::uint64_t bound_frame = 0;  // of its last bind (drop_unbound_image)
};
std::unordered_multimap<std::uint64_t, Image> g_images;
std::size_t g_image_bytes = 0;
// (PS2_GX_IMAGE_KB sets it, to find what a scene needs)
std::size_t image_budget() {
    static const std::size_t bytes = std::getenv("PS2_GX_IMAGE_KB") ? static_cast<std::size_t>(std::atoi(std::getenv("PS2_GX_IMAGE_KB"))) << 10 : 4u << 20;
    return bytes;
}

bool evict_image() {
    auto victim = g_images.end();
    for (auto it = g_images.begin(); it != g_images.end(); ++it)
        if (it->second.refs == 0 && (victim == g_images.end() || it->second.used < victim->second.used)) victim = it;
    if (victim == g_images.end()) return false;
    g_image_bytes -= victim->second.bytes;
    free32(victim->second.pixels);
    g_images.erase(victim);
    return true;
}

bool image_known(std::uint64_t key) { return g_images.find(key) != g_images.end(); }

void release_image(Slot &s) {
    if (s.cached) --s.cached->refs;
    else free32(s.image);
    s.cached = nullptr;
    s.image = nullptr;
    s.image_bytes = 0;
    s.image_version = ~0u;
    s.image_generations.clear();
}

void free_slot(Slot &s) { release_image(s); }

// The uploads' pixels that wait for a draw to make an image of them are no more than this: the ones uploaded longest
// ago are let go first, and their slots are then as if nothing had been uploaded there. A game clears the GS's memory
// with uploads that are never drawn (Tekken 5 as it starts: sixteen blocks of 512 by 128, 4 MB of zeros), and the
// Wii's heap has a few megabytes for everything here. PS2_GX_RAW_KB sets it; 1.5 MB on the Wii, no limit elsewhere.
std::size_t raw_budget() {
    static const std::size_t bytes = std::getenv("PS2_GX_RAW_KB") ? static_cast<std::size_t>(std::atoi(std::getenv("PS2_GX_RAW_KB"))) << 10 :
#if defined(__wii__)
                                                                    1536u << 10;
#else
                                                                    ~static_cast<std::size_t>(0);
#endif
    return bytes;
}
// The pixels uploaded longest ago let go, of a slot that is not `keep` (small ones, the palettes, stay); false: none.
// `held` (when not null): what they all were before.
bool shed_raw(const Slot *keep, std::size_t *held, std::size_t least) {
    std::size_t sum = 0;
    Slot *oldest = nullptr;
    for (auto &[dbp, slot] : g_slots) {
        if (&slot == keep || slot.data.capacity() < 4096) continue;
        sum += slot.data.capacity();
        if (!oldest || slot.stamp < oldest->stamp) oldest = &slot;
    }
    if (held) *held = sum;
    if (!oldest || sum <= least) return false;
    std::vector<std::uint8_t>().swap(oldest->data);
    // (with an image it is a picture whose pixels are not needed any more; without, nothing is there)
    if (oldest->image) oldest->raw_gone = true;
    else oldest->key = 0, oldest->bytes = 0;
    return true;
}
bool shed_raw(const Slot *keep) { return shed_raw(keep, nullptr, 0); }
// Room for `bytes` more of them in the slot `keep`: within the budget, and in the heap (where that is short, the images
// no slot shows go first, then the oldest pixels).
void raw_room(const Slot *keep, std::size_t bytes) {
    if (bytes < 65536) return;
    if (raw_budget() != ~static_cast<std::size_t>(0)) {
        const std::size_t least = raw_budget() > bytes ? raw_budget() - bytes : 0;
        while (shed_raw(keep, nullptr, least)) {}
    }
    void *trial = std::malloc(bytes);
    while (!trial && (evict_image() || shed_raw(keep) || drop_stale_copy() || drop_empty_copy() || drop_unbound_image())) settle(), trial = std::malloc(bytes);
    if (!trial) {
        // (the allocation that follows will fail: what the heap and this file hold, for the log)
        std::fprintf(stderr, "[gx] no memory for %zu bytes of an upload's pixels\n", bytes);
        wl_mem_census_log("gx", true);
        say_holdings();
    }
    std::free(trial);
}

// Pictures host code writes as GX tiles (gs.hpp host_picture): where they lie, and the frame they were last said in.
struct HostPicture {
    std::uint32_t base = 0, stride = 0, columns = 0, column_w = 0, height = 0;
    std::uint64_t frame = 0;
    bool yuv = false;             // written as kHostYuv
    std::uint32_t generation = 0;  // (a new number each time host code says it wrote the picture: g_host_generation)
};
std::uint32_t g_host_generation = 0;
HostPicture g_host_pictures[4];

// The upload is a column of a host picture said lately: where its tiles lie (nullptr: it is not)
const std::uint8_t *host_column(const std::uint8_t *data, std::size_t bytes, bool &yuv, std::uint32_t &generation) {
    const Upload &u = g_upload;
    if (u.psm != PSMCT32 || u.y != 0) return nullptr;
    const std::uint64_t now = ps2::frame_count();
    for (const HostPicture &p : g_host_pictures) {
        if (!p.columns || p.frame + 120 < now || u.w != p.column_w || u.h != p.height || u.x % p.column_w != 0 || bytes != std::size_t{p.column_w} * p.height * 4u) continue;
        const std::uint8_t *const base = PS2_RAM + p.base;
        if (data < base || data >= base + std::size_t{p.stride} * p.columns || (data - base) % p.stride != 0) continue;
        yuv = p.yuv;
        generation = p.generation;
        return data;
    }
    return nullptr;
}

// `direct`: the pixels lie where the game keeps them (not gathered from pieces).
void store_upload(const std::uint8_t *data, std::size_t bytes, bool direct) {
    const Busy busy;
    const Upload &u = g_upload;
    ps2::spans::Laps lap;
    struct AtEnd { ps2::spans::Laps &lap; ~AtEnd() { lap(0x9003u); } } at_end{lap};
    // what this upload writes over is gone from GS memory: the slots that began inside it (and one it begins inside) go,
    // so the pictures kept are the ones the 4 MiB could hold
    {
        const std::uint32_t first = u.dbp, end = u.dbp + blocks_of(u.x + u.w, u.y + u.h, u.psm);
        auto it = g_slots.lower_bound(first);
        if (it != g_slots.begin()) {
            auto before = std::prev(it);
            if (before->first + blocks_of(before->second.w, before->second.h, before->second.psm) > first) it = before;
        }
        while (it != g_slots.end() && it->first < end) {
            if (it->first == u.dbp) { ++it; continue; }
            // (emptied, not taken out: a game that writes its pictures over each other every frame would have the
            // map give and take a node for each, a hundred and fifty a frame of Tekken 5)
            free_slot(it->second);
            it->second = Slot{};
            ++it;
        }
    }
    Slot *&place = g_slot_at[u.dbp & 0x3FFFu];
    if (!place) place = &g_slots[u.dbp];
    Slot &slot = *place;
    slot.stamp = ++g_clock;
    slot.source = nullptr;
    lap(0x9001u);
    bool yuv = false;
    std::uint32_t generation = 0;
    if (const std::uint8_t *const column = host_column(data, bytes, yuv, generation)) {
        // a column of a host picture: where its tiles lie, nothing copied (the slot as wide as its buffer, as below)
        if (!slot.host_w || slot.host_w != u.w || slot.host_yuv != yuv) {
            free_slot(slot);
            slot = Slot{};
            slot.stamp = g_clock;
            slot.host_w = u.w;
            slot.host_yuv = yuv;
            slot.psm = u.psm;
            slot.dbw = u.dbw;
        }
        const std::uint32_t nw = std::max({slot.w, u.x + u.w, std::min(u.dbw * 64u, 1024u)});
        slot.w = nw;
        slot.h = std::max(slot.h, u.h);
        slot.host_columns.resize(nw / u.w, nullptr);
        slot.host_generations.resize(nw / u.w, 0u);
        slot.host_columns[u.x / u.w] = column;
        slot.host_generations[u.x / u.w] = generation;
        slot.key = 0;
        ++slot.version;
        return;
    }
    if (slot.host_w) {
        // (the game's own pixels over a host picture's place)
        free_slot(slot);
        slot = Slot{};
        slot.stamp = g_clock;
    }
    const std::uint32_t bits = psm_bits(u.psm);
    // A picture that is one colour all over is kept as eight by eight pixels of it: a game clears the GS's memory with
    // such uploads (Tekken 5 as it starts and between its scenes: sixteen blocks of 512 by 128 zeros, 4 MB that nothing
    // draws), and a texture read from one finds its colour wherever it looks.
    std::uint32_t w = u.w, h = u.h;
    alignas(4) static std::uint8_t tile[8 * 8 * 4];
    if (u.x == 0 && u.y == 0 && bits >= 16 && bytes >= 16384 && w >= 8 && h >= 8 && std::memcmp(data, data + bits / 8, bytes - bits / 8) == 0) {
        for (std::uint32_t i = 0; i < 64; ++i) std::memcpy(tile + i * (bits / 8), data, bits / 8);
        data = tile;
        bytes = 64 * (bits / 8);
        w = h = 8;
        direct = false;
    }
    if (u.x == 0 && u.y == 0) {
        // A game sends its textures again every frame (a megabyte and a half a frame of Tekken 5), from where they lie
        // in its memory. Pixels from the same place, of the same size, with the same few words as last time are taken
        // for the same picture without reading them all; every sixty-fourth time they are read (a picture changed where
        // it lies, in none of the thirty-two words glanced at, shows that much later at most: a second. Every
        // sixteenth time was 0.15 ms a frame of the Wii's time, two hundred uploads a frame).
        std::uint64_t key;
        // (from 256 bytes on, a palette of 256 colours among them: one that changes where it lies in none of the
        // words glanced at shows up to sixty-four uploads late)
        if (direct && bytes >= 256) {
            Source &seen = source_of(data);
            const std::uint32_t glance = glance_key(data, bytes);
            // (the key holds the size and the format: the same pixels as another picture's are another key)
            const std::uint64_t shape = (static_cast<std::uint64_t>(w) << 52) ^ (static_cast<std::uint64_t>(h) << 40) ^ (static_cast<std::uint64_t>(u.psm) << 32);
            if (seen.at == data && seen.bytes == bytes && seen.glance == glance && ((seen.key ^ shape) >> 32) == 0x80000000u && (++seen.same & 63u) != 0) {
                key = seen.key;
            } else {
                key = sample_key(data, bytes, w, h, u.psm);
                if (seen.at != data) seen.same = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(data) >> 12);  // (not every picture read whole in the same frame)
                seen.at = data;
                seen.bytes = bytes;
                seen.key = key;
                seen.glance = glance;
            }
        } else {
            key = sample_key(data, bytes, w, h, u.psm);
        }
        lap(0x9002u);
        if (slot.key == key && slot.w == w && slot.h == h && slot.psm == u.psm && slot.bytes == bytes) return;  // the same picture again
        // (a picture of another size than the one before: the slot's own image, made for that one, goes back to the
        // heap now, not when a draw asks for the new one's; a megabyte of it outlived its picture so)
        if (slot.image && !slot.cached && slot.bytes != bytes && slot.image_bytes >= 65536) release_image(slot);
        slot.key = key;
        slot.bytes = bytes;
        slot.dbw = u.dbw;
        slot.psm = u.psm;
        slot.w = w;
        slot.h = h;
        if (bytes > 1024 && image_known(key)) {
            // (its image is there already: the pixels are not needed)
            std::vector<std::uint8_t>().swap(slot.data);
            slot.raw_gone = true;
        } else {
            slot.raw_gone = false;
            raw_room(&slot, bytes);
            try {
                slot.data.assign(data, data + bytes);
            } catch (const std::bad_alloc &) {
                // (a heap with no block that large left even after raw_room: the upload dropped, its texture not drawn
                // until the next, not the run)
                once("no memory for an upload's pixels: dropped", static_cast<std::uint32_t>(bytes >> 10), u.dbp);
                std::vector<std::uint8_t>().swap(slot.data);
                slot.key = 0;
                slot.bytes = 0;
            }
        }
        ++slot.version;
        return;
    }
    // a part of a picture: into the slot's rows (which grow to hold it)
    if (slot.raw_gone) {
        once("a partial upload over a picture whose pixels were let go", u.dbp, u.psm);
        free_slot(slot);
        slot = Slot{};
        slot.stamp = g_clock;
    }
    if (slot.psm != u.psm || bits < 8) {
        if (!slot.data.empty() && slot.psm != u.psm) once("a partial upload in another format than the slot's", u.dbp, u.psm);
        if (bits < 8) { once("a partial upload of 4-bit pixels", u.dbp, u.psm); return; }
        free_slot(slot);
        slot = Slot{};
        slot.psm = u.psm;
        slot.dbw = u.dbw;
    }
    const std::uint32_t bpp = bits / 8;
    std::uint32_t nw = std::max(slot.w, u.x + u.w);
    const std::uint32_t nh = std::max(slot.h, u.y + u.h);
    // (a slot that has to grow wider grows to the buffer's width at once: a movie's frame comes as forty columns of 16
    // by 448, and growing by a column at a time copied the columns before it again each time, 23 MB a frame)
    if (nw > slot.w) nw = std::max(nw, std::min(u.dbw * 64u, 1024u));
    if (nw != slot.w || nh != slot.h) {
        raw_room(&slot, static_cast<std::size_t>(nw) * nh * bpp);
        std::vector<std::uint8_t> grown(static_cast<std::size_t>(nw) * nh * bpp);
        for (std::uint32_t y = 0; y < slot.h; ++y) std::memcpy(grown.data() + static_cast<std::size_t>(y) * nw * bpp, slot.data.data() + static_cast<std::size_t>(y) * slot.w * bpp, slot.w * bpp);
        slot.data.swap(grown);
        slot.w = nw;
        slot.h = nh;
    }
    for (std::uint32_t y = 0; y < u.h; ++y)
        std::memcpy(slot.data.data() + (static_cast<std::size_t>(u.y + y) * slot.w + u.x) * bpp, data + static_cast<std::size_t>(y) * u.w * bpp, u.w * bpp);
    slot.key = 0;
    ++slot.version;
}

// ---- textures ---------------------------------------------------------------------------------------------------------------

// What of TEXA a picture of this format takes its alphas from (0: nothing, it has its own): TA0, AEM and, for 16
// bits, TA1.
inline std::uint64_t texa_of(std::uint32_t psm, std::uint64_t texa) {
    if (psm == PSMCT24) return texa & 0x80FFull;
    if (psm == PSMCT16 || psm == PSMCT16S) return texa & 0xFF000080FFull;
    return 0;
}

// A texel as 32 bits. A picture without an alpha of its own gets TEXA's (texa_of): 24 bits TA0, 16 bits TA1 where
// the texel's top bit is set and TA0 where it is not; and with AEM a texel that is black (and, in 16 bits, has no top
// bit) is 0, which is how a game cuts a sprite out of black.
inline std::uint32_t texel32(const Slot &s, std::uint32_t x, std::uint32_t y, std::uint64_t texa) {
    const std::size_t i = static_cast<std::size_t>(y) * s.w + x;
    const std::uint32_t ta0 = static_cast<std::uint32_t>(texa) & 0xFFu;
    const bool aem = (texa >> 15) & 1u;
    switch (s.psm) {
    case PSMCT24: {
        const std::uint32_t rgb = s.data[i * 3] | (s.data[i * 3 + 1] << 8) | (s.data[i * 3 + 2] << 16);
        return rgb | ((aem && !rgb ? 0u : ta0) << 24);
    }
    case PSMCT16: case PSMCT16S: {
        const std::uint32_t c = load<std::uint16_t>(s.data.data() + i * 2);
        const std::uint32_t rgb = ((c & 0x1Fu) << 3) | ((c & 0x3E0u) << 6) | ((c & 0x7C00u) << 9);
        const std::uint32_t ta1 = static_cast<std::uint32_t>(texa >> 32) & 0xFFu;
        return rgb | (((c & 0x8000u) ? ta1 : (aem && !rgb ? 0u : ta0)) << 24);
    }
    default: return load<std::uint32_t>(s.data.data() + i * 4);
    }
}

// PS2 alpha (0x80 is 1.0) as GX's
inline std::uint8_t alpha2(std::uint32_t a) { return static_cast<std::uint8_t>(a >= 0x80u ? 255u : a * 2u); }

// The slot as a GX image of tw by th texels (the texture's size; what the slot does not cover is 0).
// A picture with colours of its own (16, 24 or 32 bits a pixel) as a GX image of 16 bits a texel, RGB5A3 (five bits a
// colour, or four and three of alpha where the texel is not opaque), not of 32: half the memory. The Wii's way (its
// heap is ten megabytes, and a movie's frame or a menu's background is over one in 32 bits); PS2_GX_LEAN=0 or 1 says
// otherwise, and the other hosts keep 32 bits, where pictures are compared.
bool lean_images() {
    static const bool lean = std::getenv("PS2_GX_LEAN") ? std::getenv("PS2_GX_LEAN")[0] != '0' :
#if defined(__wii__)
                                                          true;
#else
                                                          false;
#endif
    return lean;
}
std::uint16_t rgb5a3(std::uint32_t c);

bool host_image(Slot &s, std::uint32_t tw, std::uint32_t th);

bool slot_image(Slot &s, std::uint32_t tw, std::uint32_t th, bool indexed, std::uint64_t texa) {
    if (s.host_w) return host_image(s, tw, th);
    const std::uint8_t format = indexed ? (psm_bits(s.psm) == 4 ? WL_GX_TEX_C4 : WL_GX_TEX_C8) : lean_images() ? WL_GX_TEX_RGB5A3 : WL_GX_TEX_RGBA8;
    tw = std::min<std::uint32_t>(tw, 1024);
    th = std::min<std::uint32_t>(th, 1024);
    // (an indexed picture's alphas are its palette's: palette_for)
    texa = indexed ? 0 : texa_of(s.psm, texa);
    if (s.image && s.image_version == s.version && s.image_w == tw && s.image_h == th && s.image_format == format && s.image_texa == texa) {
        if (s.cached) s.cached->used = g_clock, s.cached->bound_frame = ps2::frame_count();
        return true;
    }
    // (found by its content, a small picture too: a font's glyphs and the like are sent again every frame, and were
    // made into an image again every frame; a small slot's pixels stay all the same, a palette's are read again)
    const bool by_content = s.key != 0;
    if (by_content) {
        const auto range = g_images.equal_range(s.key);
        for (auto it = range.first; it != range.second; ++it) {
            Image &im = it->second;
            if (im.w != tw || im.h != th || im.format != format || im.texa != texa) continue;  // (the same pixels with other alphas are another image)
            release_image(s);
            s.cached = &im;
            ++im.refs;
            im.used = g_clock;
            im.bound_frame = ps2::frame_count();
            s.image = im.pixels;
            s.image_bytes = im.bytes;
            s.image_version = s.version;
            s.image_w = tw;
            s.image_h = th;
            s.image_format = format;
            s.image_texa = texa;
            if (s.data.size() > 1024) std::vector<std::uint8_t>().swap(s.data), s.raw_gone = true;
            return true;
        }
    }
    if (s.data.empty()) {
        // (the pixels were let go once the image was made: another size of it has to wait for the next upload)
        once("a texture read at two sizes or with two sets of alphas", tw, th);
        return s.image != nullptr && s.image_format == format;
    }
    const std::size_t bytes = wl_gx_tex_bytes(static_cast<WlGxTexFormat>(format), tw, th);
    // (its pixels are not let go while the allocations below make room: alloc32_try)
    struct Building {
        explicit Building(const Slot &s) { g_building = &s; }
        ~Building() { g_building = nullptr; }
    } building(s);
    if (by_content) {
        release_image(s);
        while (g_image_bytes + bytes > image_budget() && evict_image()) {}
        Image im;
        im.w = tw;
        im.h = th;
        im.format = format;
        im.texa = texa;
        im.pixels = alloc32_try(bytes);
        if (!im.pixels) {
            once("no memory for a texture's image: not drawn", tw, th);
            return false;
        }
        im.bytes = bytes;
        im.refs = 1;
        im.used = g_clock;
        im.bound_frame = ps2::frame_count();
        g_image_bytes += bytes;
        s.cached = &g_images.emplace(s.key, im)->second;
        s.image = im.pixels;
        s.image_bytes = bytes;
    } else if (s.cached || bytes > s.image_bytes) {
        release_image(s);
        s.image = alloc32_try(bytes);
        s.image_bytes = s.image ? bytes : 0;
        if (!s.image) {
            once("no memory for a texture's image: not drawn", tw, th);
            return false;
        }
    }
    auto *out = static_cast<std::uint8_t *>(s.image);
    const std::uint32_t w = std::min(s.w, tw), h = std::min(s.h, th);
    if (format == WL_GX_TEX_C8) {
        // tiles of 8 by 4, a byte a texel
        std::memset(out, 0, bytes);
        for (std::uint32_t y = 0; y < h; ++y) {
            const std::uint8_t *row = s.data.data() + static_cast<std::size_t>(y) * s.w;
            std::uint8_t *tiles = out + static_cast<std::size_t>(y / 4) * ((tw + 7) / 8) * 32 + (y & 3) * 8;
            for (std::uint32_t x = 0; x + 8 <= w; x += 8) std::memcpy(tiles + (x / 8) * 32, row + x, 8);
            for (std::uint32_t x = w & ~7u; x < w; ++x) tiles[(x / 8) * 32 + (x & 7)] = row[x];
        }
    } else if (format == WL_GX_TEX_C4) {
        // tiles of 8 by 8, a nibble a texel, the left one on top; the transfer has the left one below
        std::memset(out, 0, bytes);
        for (std::uint32_t y = 0; y < h; ++y) {
            std::uint8_t *tiles = out + static_cast<std::size_t>(y / 8) * ((tw + 7) / 8) * 32 + (y & 7) * 4;
            for (std::uint32_t x = 0; x < w; x += 2) {
                const std::size_t at = static_cast<std::size_t>(y) * s.w + x;
                const std::uint8_t b = s.data[at / 2];
                // (rows of an odd width share a byte: the nibble position follows the pixel's number)
                const std::uint8_t left = (at & 1u) ? b >> 4 : b & 15u;
                const std::uint8_t right = x + 1 < w ? (((at + 1) & 1u) ? s.data[(at + 1) / 2] >> 4 : s.data[(at + 1) / 2] & 15u) : 0;
                tiles[(x / 8) * 32 + ((x & 7) >> 1)] = static_cast<std::uint8_t>((left << 4) | right);
            }
        }
    } else {
        // RGB5A3: tiles of 4 by 4, sixteen texels of two bytes, the high one first. RGBA8: tiles of 4 by 4, sixteen AR
        // pairs then sixteen GB pairs. (The pixel's format is chosen once, not for every texel: a movie's frame is 300
        // thousand of them.)
        const std::uint32_t tiles_x = (tw + 3) / 4;
        if (w != tw || h != th) std::memset(out, 0, bytes);
        const bool rgba8 = format != WL_GX_TEX_RGB5A3;
        const auto fill = [&](auto texel) {
            for (std::uint32_t y = 0; y < h; ++y) {
                const std::size_t row = static_cast<std::size_t>(y) * s.w;
                if (rgba8) {
                    std::uint8_t *const tiles = out + static_cast<std::size_t>(y / 4) * tiles_x * 64 + (y & 3) * 8;
                    for (std::uint32_t x = 0; x < w; ++x) {
                        const std::uint32_t c = texel(row + x);
                        std::uint8_t *const at = tiles + (x / 4) * 64 + (x & 3) * 2;
                        at[0] = alpha2(c >> 24);
                        at[1] = static_cast<std::uint8_t>(c);
                        at[32] = static_cast<std::uint8_t>(c >> 8);
                        at[33] = static_cast<std::uint8_t>(c >> 16);
                    }
                } else {
                    std::uint8_t *const tiles = out + static_cast<std::size_t>(y / 4) * tiles_x * 32 + (y & 3) * 8;
                    for (std::uint32_t x = 0; x < w; ++x) {
                        const std::uint16_t c = rgb5a3(texel(row + x));
                        std::uint8_t *const at = tiles + (x / 4) * 32 + (x & 3) * 2;
                        at[0] = static_cast<std::uint8_t>(c >> 8);
                        at[1] = static_cast<std::uint8_t>(c);
                    }
                }
            }
        };
        const std::uint8_t *const data = s.data.data();
        if (!rgba8 && s.psm != PSMCT24 && s.psm != PSMCT16 && s.psm != PSMCT16S && (w & 3u) == 0) {
            // 32 bits to RGB5A3, four texels of a tile's row at a time, the colour by masks (a movie's frame, 300
            // thousand texels: 44 cycles a texel the general way)
            for (std::uint32_t y = 0; y < h; ++y) {
                const std::uint8_t *in = data + static_cast<std::size_t>(y) * s.w * 4;
                std::uint8_t *tile = out + static_cast<std::size_t>(y / 4) * tiles_x * 32 + (y & 3) * 8;
                for (std::uint32_t x = 0; x < w; x += 4, in += 16, tile += 32) {
                    for (int k = 0; k < 4; ++k) {
                        const std::uint32_t c = load<std::uint32_t>(in + k * 4), a = c >> 24;
                        std::uint32_t v;
                        if (a >= 0x70u) {
                            v = 0x8000u | ((c & 0xF8u) << 7) | ((c >> 6) & 0x3E0u) | ((c >> 19) & 0x1Fu);
                        } else {
                            const std::uint32_t a2 = a * 2u;
                            v = ((a2 >> 5) << 12) | ((c & 0xF0u) << 4) | ((c >> 8) & 0xF0u) | ((c >> 20) & 0x0Fu);
                        }
                        tile[k * 2] = static_cast<std::uint8_t>(v >> 8);
                        tile[k * 2 + 1] = static_cast<std::uint8_t>(v);
                    }
                }
            }
        } else {
        const std::uint32_t ta0 = static_cast<std::uint32_t>(texa) & 0xFFu, ta1 = static_cast<std::uint32_t>(texa >> 32) & 0xFFu;
        const bool aem = (texa >> 15) & 1u;
        switch (s.psm) {
        case PSMCT24:
            fill([&](std::size_t i) {
                const std::uint32_t rgb = data[i * 3] | (data[i * 3 + 1] << 8) | (data[i * 3 + 2] << 16);
                return rgb | ((aem && !rgb ? 0u : ta0) << 24);
            });
            break;
        case PSMCT16: case PSMCT16S:
            fill([&](std::size_t i) {
                const std::uint32_t c = load<std::uint16_t>(data + i * 2);
                const std::uint32_t rgb = ((c & 0x1Fu) << 3) | ((c & 0x3E0u) << 6) | ((c & 0x7C00u) << 9);
                return rgb | (((c & 0x8000u) ? ta1 : (aem && !rgb ? 0u : ta0)) << 24);
            });
            break;
        default:
            fill([&](std::size_t i) { return load<std::uint32_t>(data + i * 4); });
            break;
        }
        }
    }
    ++g_stats.images;
    wl_gpu_buffer_commit(s.image, bytes);
    s.image_version = s.version;
    s.image_w = tw;
    s.image_h = th;
    s.image_format = format;
    s.image_texa = texa;
    wl_gx_direct_texture_invalidate();
    // only a palette's pixels are read again (a small slot); a picture's are in its image now
    if (s.data.size() > 1024) std::vector<std::uint8_t>().swap(s.data), s.raw_gone = true;
    return true;
}

// `lines` whole cache lines (32 bytes) from `from` (8-byte aligned) to `to` (32-byte aligned): each line made in the
// cache (dcbz) and filled, not read from memory first, eight bytes a move. A host picture's tiles into its image.
inline void copy_lines(std::uint8_t *to, const std::uint8_t *from, std::uint32_t lines) {
    for (std::uint32_t i = 0; i < lines; ++i, to += 32, from += 32) {
#if defined(__wii__)
        __asm__ volatile("dcbz 0,%0" : : "r"(to) : "memory");
#endif
        double a, b, c, d;
        std::memcpy(&a, from, 8);
        std::memcpy(&b, from + 8, 8);
        std::memcpy(&c, from + 16, 8);
        std::memcpy(&d, from + 24, 8);
        std::memcpy(to, &a, 8);
        std::memcpy(to + 8, &b, 8);
        std::memcpy(to + 16, &c, 8);
        std::memcpy(to + 24, &d, 8);
    }
}

// A kHostYuv picture's slot as three GX images in one block: Y (I8, tw x th), then Cb and Cr (I8, half that each
// way), its columns' rows of tiles side by side (host_yuv_planes says where). tw a multiple of 16, th of 8.
bool host_yuv_image(Slot &s, std::uint32_t tw, std::uint32_t th) {
    constexpr std::uint8_t format = WL_GX_TEX_I8;
    if (s.image && s.image_version == s.version && s.image_w == tw && s.image_h == th && s.image_format == format) return true;
    if (tw % 16u || th % 8u) return false;
    const std::size_t luma = std::size_t{tw} * th, bytes = luma + luma / 2;
    if (s.cached || bytes > s.image_bytes) {
        release_image(s);
        s.image = alloc32_try(bytes);
        s.image_bytes = s.image ? bytes : 0;
        s.image_generations.clear();  // (a new block: nothing in it yet)
    }
    if (!s.image) return false;
    const bool same = s.image_w == tw && s.image_h == th && s.image_format == format && s.image_generations == s.host_generations &&
                      std::find(s.host_generations.begin(), s.host_generations.end(), 0u) == s.host_generations.end();
    if (same) {
        // (the very pictures it was made from, sent again: nothing to make)
        s.image_version = s.version;
        return true;
    }
    auto *const y_out = static_cast<std::uint8_t *>(s.image);
    std::uint8_t *const cb_out = y_out + luma, *const cr_out = cb_out + luma / 4;
    const std::uint32_t h = s.h, tiles_x = tw / 8, column_tiles = s.host_w / 8, rows = std::min(th, h) / 4;
    const std::uint32_t ctiles_x = tw / 16, ccolumn_tiles = s.host_w / 16, crows = std::min(th, h) / 8;
    if (tw > s.w || th > h || std::find(s.host_columns.begin(), s.host_columns.end(), nullptr) != s.host_columns.end()) {
        std::memset(y_out, 0, luma);
        std::memset(cb_out, 128, luma / 2);
    }
    for (std::size_t c = 0; c < s.host_columns.size(); ++c) {
        const std::uint8_t *const from = s.host_columns[c];
        if (!from || (c + 1) * s.host_w > tw) continue;
        for (std::uint32_t r = 0; r < rows; ++r)
            copy_lines(y_out + (static_cast<std::size_t>(r) * tiles_x + c * column_tiles) * 32, from + static_cast<std::size_t>(r) * column_tiles * 32, column_tiles);
        const std::uint8_t *const cb_from = from + std::size_t{s.host_w} * h, *const cr_from = cb_from + std::size_t{s.host_w} * h / 4;
        for (std::uint32_t r = 0; r < crows; ++r) {
            const std::size_t to = (static_cast<std::size_t>(r) * ctiles_x + c * ccolumn_tiles) * 32, at = static_cast<std::size_t>(r) * ccolumn_tiles * 32;
            copy_lines(cb_out + to, cb_from + at, ccolumn_tiles);
            copy_lines(cr_out + to, cr_from + at, ccolumn_tiles);
        }
    }
    s.image_generations = s.host_generations;
    ++g_stats.images;
    wl_gpu_buffer_commit(s.image, bytes);
    s.image_version = s.version;
    s.image_w = tw;
    s.image_h = th;
    s.image_format = format;
    s.image_texa = 0;
    wl_gx_direct_texture_invalidate();
    return true;
}

// A host picture's slot as a GX image: its columns' rows of tiles side by side
bool host_image(Slot &s, std::uint32_t tw, std::uint32_t th) {
    if (s.host_yuv) return host_yuv_image(s, tw, th);
    constexpr std::uint8_t format = WL_GX_TEX_RGB5A3;
    if (s.image && s.image_version == s.version && s.image_w == tw && s.image_h == th && s.image_format == format) return true;
    const std::size_t bytes = wl_gx_tex_bytes(WL_GX_TEX_RGB5A3, tw, th);
    if (s.cached || bytes > s.image_bytes) {
        release_image(s);
        s.image = alloc32_try(bytes);
        s.image_bytes = s.image ? bytes : 0;
    }
    if (!s.image) return false;
    auto *const out = static_cast<std::uint8_t *>(s.image);
    const std::uint32_t tiles_x = (tw + 3) / 4, column_tiles = s.host_w / 4, rows = std::min(th, s.h) / 4;
    if (tw > s.w || th > s.h || std::find(s.host_columns.begin(), s.host_columns.end(), nullptr) != s.host_columns.end()) std::memset(out, 0, bytes);
    for (std::size_t c = 0; c < s.host_columns.size(); ++c) {
        const std::uint8_t *const from = s.host_columns[c];
        if (!from || (c + 1) * s.host_w > tw) continue;
        for (std::uint32_t r = 0; r < rows; ++r)
            std::memcpy(out + (static_cast<std::size_t>(r) * tiles_x + c * column_tiles) * 32, from + static_cast<std::size_t>(r) * column_tiles * 32, column_tiles * 32);
    }
    ++g_stats.images;
    wl_gpu_buffer_commit(s.image, bytes);
    s.image_version = s.version;
    s.image_w = tw;
    s.image_h = th;
    s.image_format = format;
    s.image_texa = 0;
    wl_gx_direct_texture_invalidate();
    return true;
}

// Palettes: a slot's 256 (or 16) colours as an RGB5A3 TLUT.
struct Palette {
    std::uint64_t key = 0;
    std::uint32_t stamp = 0;
    std::uint16_t *entries = nullptr;
    WlGxTlut tlut;
};
// (as many as a frame of a game with many textures uses, so that none is made over while GX may still have a load of
// it waiting: Tekken 5 puts every texture's palette into the same place of the GS's memory in turn, a hundred a frame)
Palette g_palettes[128];
std::uint32_t g_palette_stamp = 0;
std::uint32_t g_palette_stamp_shown[2] = {0, 0};  // the stamp at the last frame's end, and at the one before

std::uint16_t rgb5a3(std::uint32_t c) {
    const std::uint32_t r = c & 0xFFu, g = (c >> 8) & 0xFFu, b = (c >> 16) & 0xFFu, a = alpha2(c >> 24);
    if (a >= 0xE0u) return static_cast<std::uint16_t>(0x8000u | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3));
    return static_cast<std::uint16_t>(((a >> 5) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4));
}

inline std::uint64_t palette_key_of(const Slot &s, std::uint32_t cbp, std::uint32_t csa, bool four_bit, std::uint64_t texa) {
    const std::uint64_t pixels_key = s.key ? s.key * 0xD6E8FEB86659FD93ull : (static_cast<std::uint64_t>(cbp) << 48) ^ (static_cast<std::uint64_t>(s.version) << 16);
    return pixels_key ^ (csa << 8) ^ (four_bit ? 1u : 0u) ^ (static_cast<std::uint64_t>(texa & 0xFF000080FFull) * 0x9E3779B97F4A7C15ull);
}

const WlGxTlut *palette_for(std::uint64_t tex0, std::uint64_t texa, bool four_bit) {
    const std::uint32_t cbp = static_cast<std::uint32_t>(tex0 >> 37) & 0x3FFFu, cpsm = static_cast<std::uint32_t>(tex0 >> 51) & 0xFu;
    const std::uint32_t csm = static_cast<std::uint32_t>(tex0 >> 55) & 1u, csa = static_cast<std::uint32_t>(tex0 >> 56) & 0x1Fu;
    const Slot *const found = slot_at(cbp);
    if (!found || found->data.empty()) {
        once("a palette that was not uploaded where CBP points (or a large one)", cbp, cpsm);
        return nullptr;
    }
    const Slot &s = *found;
    if (csm) once("a palette in CSM2 layout", cbp, cpsm);
    const std::uint32_t count = four_bit ? 16u : 256u;
    // by what the palette's pixels are (a whole upload's key), so the same palette put there again is the same entry;
    // one written in parts by where it is and how often that changed
    const std::uint64_t key = palette_key_of(s, cbp, csa, four_bit, texa);
    // (where a key was found last, by its low bits: two hundred binds a frame each walked the hundred palettes)
    static std::uint8_t found_at[256];
    const std::uint32_t slot_of_key = static_cast<std::uint32_t>(key ^ (key >> 29)) & 255u;
    if (Palette &p = g_palettes[found_at[slot_of_key]]; p.key == key && p.entries) {
        p.stamp = ++g_palette_stamp;
        return &p.tlut;
    }
    Palette *use = &g_palettes[0];
    for (Palette &p : g_palettes) {
        if (p.key == key && p.entries) {
            p.stamp = ++g_palette_stamp;
            found_at[slot_of_key] = static_cast<std::uint8_t>(&p - g_palettes);
            return &p.tlut;
        }
        if (p.stamp < use->stamp) use = &p;
    }
    found_at[slot_of_key] = static_cast<std::uint8_t>(use - g_palettes);
    ++g_stats.palettes;
    // (written over where it lies: not while GX may still load it, see free32)
    if (use->entries && use->stamp > g_palette_stamp_shown[1]) settle();
    if (!use->entries) use->entries = static_cast<std::uint16_t *>(alloc32(512));
    const std::uint32_t ta0 = static_cast<std::uint32_t>(texa) & 0xFFu, ta1 = static_cast<std::uint32_t>(texa >> 32) & 0xFFu;
    const bool aem = (texa >> 15) & 1u;
    const std::uint32_t pixels = s.w * s.h;
    for (std::uint32_t i = 0; i < count; ++i) {
        // CSM1: a 256-colour palette is 16 by 16 with the middle two of every four rows of eight swapped; CSA picks
        // the 16 of a 4-bit texture
        std::uint32_t n = four_bit ? csa * 16u + i : i;
        if (!four_bit || s.w > 8) n = (n & ~0x18u) | ((n & 0x08u) << 1) | ((n & 0x10u) >> 1);
        std::uint32_t c = 0;
        if (n < pixels) {
            if (s.psm == PSMCT16 || s.psm == PSMCT16S) {
                const std::uint32_t v = load<std::uint16_t>(s.data.data() + static_cast<std::size_t>(n) * 2);
                const std::uint32_t rgb = ((v & 0x1Fu) << 3) | ((v & 0x3E0u) << 6) | ((v & 0x7C00u) << 9);
                c = rgb | (((v & 0x8000u) ? ta1 : (aem && !rgb ? 0u : ta0)) << 24);
            } else if (s.psm == PSMCT24) {
                const std::uint32_t rgb = s.data[n * 3] | (s.data[n * 3 + 1] << 8) | (s.data[n * 3 + 2] << 16);
                c = rgb | ((aem && !rgb ? 0u : ta0) << 24);
            } else {
                c = load<std::uint32_t>(s.data.data() + static_cast<std::size_t>(n) * 4);
            }
        }
        const std::uint16_t e = rgb5a3(c);
        use->entries[i] = kBigEndianHost ? e : bswap(e);  // GX's words are big-endian, on the host's layer too
    }
    wl_gpu_buffer_commit(use->entries, 512);
    wl_gx_tlut_init(&use->tlut, use->entries, WL_GX_TLUT_RGB5A3, static_cast<std::uint16_t>(count));
    // (a key of its own: these entries are not written again while the palette stands for them, so a bind that finds
    // its slot holding this key compares none of its 512 bytes)
    use->tlut.key = wl_gx_shadow_tlut_key_new();
    wl_gx_tlut_invalidate();
    use->key = key;
    use->stamp = ++g_palette_stamp;
    return &use->tlut;
}

// A setup's words compared and copied where they are used. Its hundred-odd bytes through memcmp and memcpy are calls
// into routines made for kilobytes, three or four for every part of a model, eight hundred parts a frame.
// (The file is compiled so that these loops stay loops: wii/CMakeLists.txt.)
template <typename T>
[[gnu::always_inline]] inline bool same_words(const T &a, const T &b) {
    static_assert(sizeof(T) % 4 == 0 && alignof(T) >= 4, "words");
    typedef std::uint32_t __attribute__((__may_alias__)) Word;
    const Word *const p = reinterpret_cast<const Word *>(&a), *const q = reinterpret_cast<const Word *>(&b);
    std::uint32_t differ = 0;
    for (std::size_t i = 0; i < sizeof(T) / 4; ++i) differ |= p[i] ^ q[i];
    return differ == 0;
}
template <typename T>
[[gnu::always_inline]] inline void copy_words(T &to, const T &from) {
    static_assert(sizeof(T) % 4 == 0 && alignof(T) >= 4, "words");
    typedef std::uint32_t __attribute__((__may_alias__)) Word;
    Word *const p = reinterpret_cast<Word *>(&to);
    const Word *const q = reinterpret_cast<const Word *>(&from);
    for (std::size_t i = 0; i < sizeof(T) / 4; ++i) p[i] = q[i];
}

// ---- frame buffers: the EFB and its copies --------------------------------------------------------------------------------
//
// GX has one frame buffer, the EFB. The GS's frame buffer that is drawn into has it; when another one is drawn into,
// the EFB's colour is copied out into the first one's own image (which is also what a texture over that buffer reads)
// and the second one's image is drawn back. Depth buffers go the same way, by ZBP: the one a draw tests or writes
// has the EFB's depth, and a depth buffer that leaves is copied out (Z24X8) and comes back through a Z texture.

struct Surface {
    std::uint32_t fbp = ~0u;
    void *copy = nullptr;       // RGBA8 (or RGB565: copy_format), cw by ch (the part of the EFB that was drawn into when it was made)
    std::uint8_t copy_format = WL_GX_TEX_RGBA8;
    std::uint32_t cw = 0, ch = 0;
    std::size_t copy_bytes = 0;
    std::uint32_t w = 0, h = 0; // the part drawn into so far (the scissors' reach), in whole 4 by 4 tiles
    bool copy_valid = false;    // the copy holds its newest pixels (false while only the EFB does)
    bool drawn = false;
    std::uint64_t drawn_frame = 0;  // the frame of the last draw into it
    std::uint64_t shown_frame = 0;  // and of the last time it was the picture shown
    std::uint64_t read_frame = 0;   // and read as a texture (0: never)
    WlGxTexObj tex;
    std::uint32_t stamp = 0;    // g_clock at the last draw into it
};
constexpr int kSurfaces = 6;
Surface g_surfaces[kSurfaces];
int g_efb = -1;                 // the surface the EFB holds

struct Depth {
    std::uint32_t zbp = ~0u;
    void *copy = nullptr;       // Z24X8, cw by ch
    std::uint32_t cw = 0, ch = 0;
    std::size_t copy_bytes = 0;
    bool copy_valid = false;
    std::uint32_t stamp = 0;
    std::uint64_t frame = 0;    // of its last copy out or back
};
constexpr int kDepths = 3;
Depth g_depths[kDepths];

// What this file holds of the heap, to stderr: the uploads' pixels and images, the images kept by content, the copies
// of the frame and depth buffers. (Said when an allocation fails: alloc32.)
void say_holdings() {
    std::size_t raw = 0, own = 0;
    for (const auto &[dbp, slot] : g_slots) {
        raw += slot.data.capacity();
        if (!slot.cached) own += slot.image_bytes;
        if (slot.data.capacity() >= 65536 || (!slot.cached && slot.image_bytes >= 65536))
            std::fprintf(stderr, "[gx] holds: slot %04X %ux%u psm %02X: %zu KB of pixels, %zu KB image%s\n", dbp, slot.w, slot.h, slot.psm, slot.data.capacity() >> 10, slot.image_bytes >> 10,
                         slot.cached ? " (kept by content)" : "");
    }
    for (const auto &[key, image] : g_images)
        if (image.bytes >= 65536) std::fprintf(stderr, "[gx] holds: image %ux%u format %u, %zu KB, %u slots show it\n", image.w, image.h, image.format, image.bytes >> 10, image.refs);
    std::size_t copies = 0;
    for (const Surface &surface : g_surfaces) {
        copies += surface.copy_bytes;
        if (surface.copy_bytes)
            std::fprintf(stderr, "[gx] holds: copy of frame buffer %03X, %ux%u format %u, %zu KB%s\n", surface.fbp, surface.cw, surface.ch, surface.copy_format, surface.copy_bytes >> 10,
                         surface.copy_valid ? "" : " (not valid)");
    }
    for (const Depth &depth : g_depths) {
        copies += depth.copy_bytes;
        if (depth.copy_bytes)
            std::fprintf(stderr, "[gx] holds: copy of depth buffer %03X, %ux%u, %zu KB%s\n", depth.zbp, depth.cw, depth.ch, depth.copy_bytes >> 10, depth.copy_valid ? "" : " (not valid)");
    }
    std::fprintf(stderr, "[gx] holds: %zu KB of uploads' pixels, %zu KB of slots' own images, %zu KB of images kept by content, %zu KB of buffer copies\n", raw >> 10, own >> 10, g_image_bytes >> 10,
                 copies >> 10);
}

extern std::uint32_t g_efb_zbp;  // (below)
}  // namespace
// (the runner's census: what this file holds, its large things one a line)
void report_holdings() { say_holdings(); }
void set_kept_room(KeptAlloc alloc, KeptRelease release) {
    g_kept_alloc = alloc;
    g_kept_release = release;
}
namespace {
// (gs::set_unseen_buffers: the frame buffers' pages nothing is drawn into; none while the span is ~0. `also`: one
// more, from a frame's first draw into the others to that frame's end)
std::uint32_t g_unseen_first = 0, g_unseen_span = ~0u, g_unseen_also = ~0u;
std::uint64_t g_unseen_frame = ~0ull;
}
void set_unseen_buffers(std::uint32_t first, std::uint32_t last, std::uint32_t also) {
    g_unseen_first = first;
    g_unseen_span = first <= last ? last - first : ~0u;
    g_unseen_also = also;
}
namespace {
// The copy of a buffer that was neither drawn into, nor shown, nor read as a texture for half a second goes back to the
// heap (its picture is lost: a game that comes back to a buffer after that long draws it anew; the menus' buffers
// were 1 MB of a heap that the fight's cutscene needed). Returns its bytes, 0: there is none.
unsigned long drop_stale_copy(std::uint64_t age) {
    const std::uint64_t now = ps2::frame_count();
    for (int i = 0; i < kSurfaces; ++i) {
        Surface &surface = g_surfaces[i];
        if (i == g_efb || !surface.copy || std::max({surface.drawn_frame, surface.shown_frame, surface.read_frame}) + age > now) continue;
        const unsigned long bytes = static_cast<unsigned long>(surface.copy_bytes);
        free32(surface.copy);
        surface.copy = nullptr;
        surface.copy_bytes = 0;
        surface.copy_valid = false;
        surface.cw = surface.ch = 0;
        return bytes;
    }
    for (Depth &depth : g_depths) {
        if (depth.zbp == g_efb_zbp || !depth.copy || depth.frame + age > now) continue;
        const unsigned long bytes = static_cast<unsigned long>(depth.copy_bytes);
        free32(depth.copy);
        depth.copy = nullptr;
        depth.copy_bytes = 0;
        depth.copy_valid = false;
        depth.cw = depth.ch = 0;
        return bytes;
    }
    return 0;
}

// The image no draw has used for longest, if that is half a second, though slots still show it: it goes, and the
// slots are as if nothing had been uploaded to them (a game sends its textures again, Tekken 5 every frame: the
// next upload of the picture makes it anew). Returns its bytes, 0: there is none.
unsigned long drop_unbound_image(std::uint64_t age) {
    const std::uint64_t now = ps2::frame_count();
    auto victim = g_images.end();
    for (auto it = g_images.begin(); it != g_images.end(); ++it)
        if (it->second.bound_frame + age <= now && (victim == g_images.end() || it->second.bound_frame < victim->second.bound_frame)) victim = it;
    if (victim == g_images.end()) return 0;
    Image *const image = &victim->second;
    for (auto &[dbp, slot] : g_slots)
        if (slot.cached == image) {
            slot.cached = nullptr;
            slot.image = nullptr;
            slot.image_bytes = 0;
            slot.image_version = ~0u;
            slot.key = 0;
            slot.bytes = 0;
            slot.raw_gone = false;
            std::vector<std::uint8_t>().swap(slot.data);
        }
    const unsigned long bytes = static_cast<unsigned long>(image->bytes);
    g_image_bytes -= image->bytes;
    free32(image->pixels);
    g_images.erase(victim);
    return bytes | 1u;
}

// The memory of a buffer's copy that holds nothing (made invalid when the EFB took the buffer, which has gone on to
// another since without saving it here: it was drawn over whole, or not drawn). Returns its bytes, 0: there is none.
unsigned long drop_empty_copy() {
    for (int i = 0; i < kSurfaces; ++i) {
        Surface &surface = g_surfaces[i];
        if (i == g_efb || !surface.copy || surface.copy_valid) continue;
        const unsigned long bytes = static_cast<unsigned long>(surface.copy_bytes);
        free32(surface.copy);
        surface.copy = nullptr;
        surface.copy_bytes = 0;
        surface.cw = surface.ch = 0;
        return bytes;
    }
    return 0;
}

// What can be done without, given back to the heap a piece at a call (host/platform_start.hpp, reclaim): an image no
// slot shows, the pixels of an upload no draw has asked for, the copy of a buffer that was neither drawn into nor
// shown for two seconds. Not while this file is at work on what it would free (g_busy).
int g_busy = 0;
unsigned long give_back(unsigned long) {
    if (g_busy) return 0;
    // (first what was let go and waits for GX, this file's and others' that went through it: free32)
    if (!g_retired[0].empty() || !g_retired[1].empty()) {
        settle();
        return 1;
    }
    const std::size_t images = g_image_bytes;
    if (evict_image()) return static_cast<unsigned long>(images - g_image_bytes) | 1u;
    std::size_t held = 0;
    if (shed_raw(nullptr, &held, 0)) return 1;
    if (const unsigned long bytes = drop_stale_copy()) return bytes;
    if (const unsigned long bytes = drop_empty_copy()) return bytes;
    if (const unsigned long bytes = drop_unbound_image()) return bytes;
    // (nothing more to give: what is still held, said the first time it comes to that)
    static bool said = false;
    if (!said) {
        said = true;
        say_holdings();
    }
    return 0;
}
std::uint32_t g_efb_zbp = ~0u;  // the depth buffer the EFB's depth is (~0: nobody's)
bool g_efb_depth_written = false;
std::uint32_t g_efb_depth_w = 0, g_efb_depth_h = 0;  // the part of it that was written or brought back
bool g_frame_open = false;
// GX holds a transformed strip's layout, projection, position matrix and culling (strip_transform): whatever sets the
// plain projection ends that.
bool g_mode = false;
bool g_lights_sent = false;  // GX's lights are those of the last lit strip (they stay when the mode is left)
// skingx: what each matrix of the palette holds, as its maker named it (strip_palette's keys; 0: not known). A model's
// parts share their bones at the same matrices, so a part after the first mostly finds its matrices loaded: nothing is
// made or sent for them. Forgotten when the strip's rows change (each matrix is a bone times them) and when GX's state is
// made unknown.
std::uint64_t g_palette_key[WL_GX_DIRECT_MATRICES];
void palette_forget() { std::memset(g_palette_key, 0, sizeof g_palette_key); }

// Whether GX holds the state of the last prepare() (false after anything else touched GX's state or a texture changed).
struct Applied {
    bool valid = false;
    bool fine = false;  // and its parts are known one by one (apply(), Fine): not after anything else set GX's state
} g_applied;

void begin_frame() {
    if (g_frame_open) return;
    // (the lists' rooms and the frame overlap from the first frame on: a frame's end waited for GX until the first
    // list, so the loading screen, StarBlade, the movie and the menus, which draw none, waited for every frame; 6.8 ms
    // a vblank of the loading screen's)
    lists_ask();
    wl_gx_begin_frame(0x000000FFu);
    wl_gx_direct_begin();
    palette_forget();
    wl_gx_direct_position_matrix(nullptr);
    g_applied.fine = false;
    g_mode = false;
    g_lights_sent = false;
    g_frame_open = true;
}

// ---- GX state ---------------------------------------------------------------------------------------------------------------


void set_projection() {
    if (g_mode) {
        g_mode = false;
        wl_gx_direct_position_matrix(nullptr);
    }
    float m[4][4];
    std::memset(m, 0, sizeof m);
    // pixels, y down; z: the vertex's 24 bits as GX's depth
    m[0][0] = 2.0f / static_cast<float>(kEfbW);
    m[0][3] = -1.0f;
    m[1][1] = -2.0f / static_cast<float>(kEfbH);
    m[1][3] = 1.0f;
    m[2][2] = 1.0f;
    m[2][3] = -1.0f;
    m[3][3] = 1.0f;
    wl_gx_direct_projection(const_cast<const float (*)[4]>(m), true);
    wl_gx_direct_viewport(0.0f, 0.0f, static_cast<float>(kEfbW), static_cast<float>(kEfbH));
    wl_gx_direct_cull(WL_GX_CULL_NONE);
}

// A display buffer's copy in RGB565, 0.6 MB and not 1.2, where images are lean (the Wii, lean_images): one that has been
// shown and never read as a texture. (Every copy in 16 bits broke the picture on the Wii's GX, not on the PC's: Tekken
// 5 draws its fighters' shadows into a 256 by 256 target and reads that back, and its 16-bit copy darkened half the
// screen.) PS2_GX_LEAN_COPIES=0: 32 bits for all.
bool lean_copies(const struct Surface &s);

bool lean_copies(const Surface &s) {
    static const bool off = std::getenv("PS2_GX_LEAN_COPIES") && std::getenv("PS2_GX_LEAN_COPIES")[0] == '0';
    return lean_images() && !off && s.shown_frame != 0 && s.read_frame == 0;
}

void save_efb() {
    const Busy busy;
    if (g_efb < 0) return;
    Surface &s = g_surfaces[g_efb];
    if (!s.drawn || !s.w || !s.h) return;
    // (in 16 bits where images are lean: lean_copies)
    WlGxTexFormat format = lean_copies(s) ? WL_GX_TEX_RGB565 : WL_GX_TEX_RGBA8;
    std::size_t bytes = wl_gx_tex_bytes(format, s.w, s.h);
    if (bytes > s.copy_bytes || bytes * 2 <= s.copy_bytes) {
        free32(s.copy);
        s.copy = nullptr;
        s.copy_bytes = 0;
        // (a heap with no block that large left, as late in a session on the Wii: the copy in 16 bits, else none and
        // its pixels lost, not the run)
        void *p = alloc32_try(bytes);
        if (!p && format == WL_GX_TEX_RGBA8) {
            format = WL_GX_TEX_RGB565;
            bytes = wl_gx_tex_bytes(format, s.w, s.h);
            p = alloc32_try(bytes);
            once("no memory for a buffer's 32-bit copy: 16 bits", s.w, s.h);
        }
        if (!p) {
            once("no memory for a buffer's copy: its pixels are lost", s.w, s.h);
            s.copy_valid = false;
            return;
        }
        s.copy = p;
        s.copy_bytes = bytes;
        wl_gpu_buffer_discard(s.copy, (bytes + 31u) & ~static_cast<std::size_t>(31));  // (see init: the copies are the GPU's alone)
    }
    s.copy_format = static_cast<std::uint8_t>(format);
    s.cw = s.w;
    s.ch = s.h;
    ++g_stats.colour_copies;
    wl_gx_copy_efb_texture(0, 0, static_cast<int>(s.cw), static_cast<int>(s.ch), s.copy, format, false);
    wl_gx_tex_init(&s.tex, s.copy, s.cw, s.ch, format, false, false);
    s.copy_valid = true;
}

// The copy of a surface drawn into the EFB: the rows [0, rows) of it over the EFB's rows [y, y + h), as wide as it is.
// The EFB's rectangle [x0, x1) x [y0, y1) black: drawn as draw_copy draws, so it is drawn wherever the picture is (the target
// layer's clear is a quad at the far plane, which the console's GX and Dolphin keep or drop differently: the console left
// the rows above the picture as they were, a strip of the game's half-height field picture)
void fill_black(float x0, float y0, float x1, float y1) {
    if (y1 <= y0 || x1 <= x0) return;
    static const WlGxDirectLayout layout = {.colors = 1u};
    WlTevProgram tev;
    wl_tev_recipe(&tev, WL_GX_RECIPE_VERTEX_COLOR);
    wl_gx_direct_layout(&layout);
    wl_tev_apply(&tev);
    set_projection();
    wl_gx_direct_scissor(0, 0, kEfbW, kEfbH);
    wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    wl_gx_direct_alpha_compare(WL_GX_ALWAYS, 0);
    wl_gx_direct_color_update(true, true);
    wl_gx_direct_zmode(false, WL_GX_ALWAYS, false);
    WlGxDirectVertex v[4];
    std::memset(v, 0, sizeof v);
    const float corner[4][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
    for (int i = 0; i < 4; ++i) {
        v[i].position[0] = corner[i][0];
        v[i].position[1] = corner[i][1];
        v[i].color[0][3] = 0xFF;
    }
    wl_gx_direct_draw(WL_GX_DIRECT_QUADS, v, 4);
    g_applied.valid = g_applied.fine = false;
}

// `cols` (0: as wide as the copy) the copy's columns [0, cols) across the whole width of the EFB: a display narrower
// than 640 (Tekken 5's first loading screen, 512) fills the screen as the PS2's display circuit widens it.
void draw_copy(const Surface &s, std::uint32_t rows, float y, float h, bool linear, std::uint32_t cols = 0) {
    rows = std::min(rows, s.ch);
    static const WlGxDirectLayout layout = {.texcoords = 1u};
    WlTevProgram tev;
    wl_tev_recipe(&tev, WL_GX_RECIPE_TEX_REPLACE);
    wl_gx_direct_layout(&layout);
    wl_tev_apply(&tev);
    set_projection();
    wl_gx_direct_scissor(0, 0, kEfbW, kEfbH);
    wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    wl_gx_direct_alpha_compare(WL_GX_ALWAYS, 0);
    wl_gx_direct_color_update(true, true);
    wl_gx_direct_zmode(false, WL_GX_ALWAYS, false);
    WlGxSampler sampler;
    std::memset(&sampler, 0, sizeof sampler);
    sampler.wrap_s = sampler.wrap_t = WL_GX_WRAP_CLAMP;
    sampler.mag_filter = sampler.min_filter = linear ? WL_GX_FILTER_LINEAR : WL_GX_FILTER_NEAREST;
    wl_gx_direct_texture(0, &s.tex, &sampler, nullptr);
    WlGxDirectVertex v[4];
    std::memset(v, 0, sizeof v);
    const float w = cols ? static_cast<float>(kEfbW) : static_cast<float>(s.cw), t = static_cast<float>(rows) / static_cast<float>(s.ch);
    const float r = cols ? static_cast<float>(std::min(cols, s.cw)) / static_cast<float>(s.cw) : 1.0f;
    const float corner[4][4] = {{0, y, 0, 0}, {w, y, r, 0}, {w, y + h, r, t}, {0, y + h, 0, t}};
    for (int i = 0; i < 4; ++i) {
        v[i].position[0] = corner[i][0];
        v[i].position[1] = corner[i][1];
        v[i].texcoord[0][0] = corner[i][2];
        v[i].texcoord[0][1] = corner[i][3];
    }
    ++g_stats.copy_draws;
    wl_gx_direct_draw(WL_GX_DIRECT_QUADS, v, 4);
    g_applied.valid = g_applied.fine = false;
}

// (goes up when a surface is given another frame buffer's page: what a kept bind, g_bound, knew of the surfaces)
std::uint32_t g_surface_pages = 1;
int surface_for(std::uint32_t fbp) {
    int oldest = -1;
    for (int i = 0; i < kSurfaces; ++i) {
        if (g_surfaces[i].fbp == fbp) return i;
        if (i != g_efb && (oldest < 0 || g_surfaces[i].stamp < g_surfaces[oldest].stamp)) oldest = i;
    }
    Surface &s = g_surfaces[oldest];
    ++g_surface_pages;
    s.fbp = fbp;
    s.copy_valid = false;
    s.drawn = false;
    s.stamp = 0;
    s.w = s.h = 0;
    return oldest;
}

// The EFB's colour becomes the frame buffer at fbp (in pages).
void target(std::uint32_t fbp) {
    const Busy busy;
    begin_frame();
    if (g_efb >= 0 && g_surfaces[g_efb].fbp == fbp) return;
    save_efb();
    const int next = surface_for(fbp);
    Surface &s = g_surfaces[next];
    g_efb = next;
    if (s.copy_valid) draw_copy(s, s.ch, 0.0f, static_cast<float>(s.ch), false);
    s.copy_valid = false;
}

// The EFB's depth becomes the depth buffer at zbp (in pages).
void depth_target(std::uint32_t zbp) {
    const Busy busy;
    if (g_efb_zbp == zbp) return;
    Depth *mine = nullptr, *other = nullptr, *oldest = &g_depths[0];
    for (Depth &d : g_depths) {
        if (d.zbp == g_efb_zbp && g_efb_zbp != ~0u) mine = &d;
        if (d.zbp == zbp) other = &d;
        if (d.stamp < oldest->stamp) oldest = &d;
    }
    if (g_efb_zbp != ~0u && g_efb_depth_written) {
        // the depth that leaves: copied out
        if (!mine) {
            mine = oldest == other ? &g_depths[(oldest - g_depths + 1) % kDepths] : oldest;
            mine->zbp = g_efb_zbp;
        }
        const std::uint32_t w = g_efb_depth_w ? g_efb_depth_w : kEfbW, h = g_efb_depth_h ? g_efb_depth_h : kEfbH;
        const std::size_t bytes = wl_gx_tex_bytes(WL_GX_TEX_RGBA8, w, h);
        if (bytes > mine->copy_bytes) {
            free32(mine->copy);
            mine->copy = alloc32_try(bytes);
            mine->copy_bytes = mine->copy ? bytes : 0;
            if (mine->copy) wl_gpu_buffer_discard(mine->copy, (bytes + 31u) & ~static_cast<std::size_t>(31));
            else once("no memory for a depth buffer's copy: its depth is lost", w, h);
        }
        if (!mine->copy) {
            mine->copy_valid = false;
        } else {
        mine->cw = w;
        mine->ch = h;
        wl_gx_target_be_copy_begin();
        ++g_stats.depth_copies;
        wl_gx_target_be_copy(mine->copy, 0, w, h, WL_GX_TARGET_COPY_Z24X8, true);
        wl_gx_target_be_copy_end();
        mine->copy_valid = true;
        mine->stamp = ++g_clock;
        mine->frame = ps2::frame_count();
        }
    }
    g_efb_depth_w = g_efb_depth_h = 0;
    if (other && other->copy_valid) {
        ++g_stats.depth_restores;
        wl_gx_target_be_restore_depth(other->copy, 0, other->cw, other->ch, kEfbW, kEfbH);
        g_efb_depth_w = other->cw;
        g_efb_depth_h = other->ch;
        g_applied.valid = g_applied.fine = false;
        wl_gx_direct_begin();
        palette_forget();
    }
    g_efb_zbp = zbp;
    g_efb_depth_written = false;
}

// ---- batches ----------------------------------------------------------------------------------------------------------------

struct Setup {
    std::uint64_t prim, texa, texclut, fogcol;
    Context ctx;
};

struct Batch {
    Setup setup;
    std::uint32_t generation = ~0u;
    int kind = -1;  // WlGxDirectPrim
    std::uint32_t count = 0;
    bool have = false;
    // per vertex, as the GS has it
    struct V {
        float x, y, z, s, t, q;
        std::uint8_t r, g, b, a;
    } v[kMaxVerts];
} g_batch;

WlGxDirectVertex g_out[kMaxVerts];

std::uint64_t attributes(const State &s) { return (s.prmodecont & 1u) ? s.prim : ((s.prim & 7u) | (s.prmode & ~7ull)); }

struct Binding {
    bool textured = false, projected = false;
    bool yuv = false;  // maps 0, 1, 2 hold a kHostYuv picture's Y, Cb, Cr: the TEV converts (apply)
    float su = 1.0f, sv = 1.0f;  // from the GS's normalised or texel coordinates to the GX image's
    bool texel_coords = false;
};

// A palette's place among GX's: the one that holds it, else the one used longest ago. (Eight: the places are 8K
// apart, gx_shadow.h. With one place for all, every bind of another texture loaded its palette again, and the
// texture after it.)
std::uint32_t tlut_place(const WlGxTlut *tlut) {
    static struct Place {
        std::uint32_t key = 0, stamp = 0;
    } places[8];
    static std::uint32_t clock = 0;
    Place *use = &places[0];
    for (Place &p : places) {
        if (p.key == tlut->key) {
            use = &p;
            break;
        }
        if (p.stamp < use->stamp) use = &p;
    }
    use->key = tlut->key;
    use->stamp = ++clock;
    return static_cast<std::uint32_t>(use - places);
}
// (the texture's object as GX takes it, kept by what it is made of: a hundred textures, bound some two hundred
// times a frame. Its palette's place is not part of that: the palettes go round the eight places, and with the
// place in it every second bind made the object anew; the place is set in the kept object as it is bound.)
struct Made {
    const void *image = nullptr;
    std::uint32_t size = 0, how = 0;
    WlGxTexObj obj;
};
Made g_made[128];

// The binds of pictures as they were made the last time, by TEX0 and what else decides them: a model's part binds
// the texture it bound the frame before, in a slot that holds the image it held and with the palette it had, and
// finding that out again went through all of bind_texture, palette_for and slot_image, a dozen kilobytes of code
// between one part's drawing and the next's, more than the instruction cache keeps beside them. A kept bind is
// taken when the slot shows the image it showed (made for the pixels it has now), the palette's slot gives the key
// it gave and that palette still stands, and no surface has taken the texture's page since.
// PS2_GX_BOUND=0: none is kept.
struct Bound {
    std::uint64_t tex0 = 0, texa = 0;
    std::uint32_t how = ~0u, surfaces = 0;
    Slot *slot = nullptr;
    const void *image = nullptr;
    std::uint32_t gw = 0, gh = 0;
    const Slot *clut = nullptr;
    Palette *palette = nullptr;
    std::uint64_t palette_key = 0;
    Made *made = nullptr;
    WlGxSampler sampler;
    Binding out;
};
Bound g_bound[256];
Binding bind_texture(const Setup &b) {
    const Busy busy;
    Binding out;
    const std::uint64_t tex0 = b.ctx.tex0;
    const std::uint32_t tbp = static_cast<std::uint32_t>(tex0) & 0x3FFFu, psm = static_cast<std::uint32_t>(tex0 >> 20) & 0x3Fu;
    const std::uint32_t tw = 1u << (static_cast<std::uint32_t>(tex0 >> 26) & 0xFu), th = 1u << (static_cast<std::uint32_t>(tex0 >> 30) & 0xFu);
    const bool fst = (b.prim >> 8) & 1u;
    const std::uint32_t wms = static_cast<std::uint32_t>(b.ctx.clamp) & 3u, wmt = static_cast<std::uint32_t>(b.ctx.clamp >> 2) & 3u;
    WlGxSampler sampler;
    std::memset(&sampler, 0, sizeof sampler);
    sampler.wrap_s = (wms == 0 || wms == 3) ? WL_GX_WRAP_REPEAT : WL_GX_WRAP_CLAMP;
    sampler.wrap_t = (wmt == 0 || wmt == 3) ? WL_GX_WRAP_REPEAT : WL_GX_WRAP_CLAMP;
    const bool linear = (b.ctx.tex1 >> 5) & 1u;
    sampler.mag_filter = linear ? WL_GX_FILTER_LINEAR : WL_GX_FILTER_NEAREST;
    sampler.min_filter = linear ? WL_GX_FILTER_LINEAR : WL_GX_FILTER_NEAREST;

    ps2::spans::Laps lap;
    // the bind as it was made the last time, if all it was made of still stands (Bound)
    static const bool bound_on = !std::getenv("PS2_GX_BOUND") || std::getenv("PS2_GX_BOUND")[0] != '0';
    const std::uint32_t how_key = (static_cast<std::uint32_t>(b.ctx.clamp) & 15u) | (linear ? 16u : 0u) | (fst ? 32u : 0u);
    Bound &kept = g_bound[(static_cast<std::uint32_t>(tex0) ^ static_cast<std::uint32_t>(tex0 >> 14) ^ static_cast<std::uint32_t>(tex0 >> 37) ^ how_key * 7u) & 255u];
    if (bound_on && kept.slot && kept.tex0 == tex0 && kept.texa == b.texa && kept.how == how_key && ((tbp & 31u) != 0 || kept.surfaces == g_surface_pages)) {
        Slot &slot = *kept.slot;
        const WlGxTlut *tlut = nullptr;
        bool stands = slot.image == kept.image && slot.image_version == slot.version && slot.image_w == kept.gw && slot.image_h == kept.gh && !slot.host_w &&
                      kept.made->image == kept.image;
        if (stands && kept.clut) {
            const Slot &clut = *kept.clut;
            Palette &pal = *kept.palette;
            stands = !clut.data.empty() &&
                     palette_key_of(clut, static_cast<std::uint32_t>(tex0 >> 37) & 0x3FFFu, static_cast<std::uint32_t>(tex0 >> 56) & 0x1Fu, psm_bits(psm) == 4, b.texa) == kept.palette_key &&
                     pal.key == kept.palette_key && pal.entries;
            if (stands) {
                pal.stamp = ++g_palette_stamp;
                tlut = &pal.tlut;
            }
        }
        if (stands) {
            if (slot.cached) slot.cached->used = g_clock, slot.cached->bound_frame = ps2::frame_count();
            Made &m = *kept.made;
            if (tlut) {
                const std::uint32_t place = tlut_place(tlut);
                if (m.obj.tlut != place) wl_gx_tex_set_tlut(&m.obj, place);
            }
            ++g_stats.binds;
            ++g_bound_counts[0];
            wl_gx_direct_texture(0, &m.obj, &kept.sampler, tlut);
            return kept.out;
        }
    }
    kept.slot = nullptr;
    ++g_bound_counts[1];
    Slot *const found = slot_at(tbp);
    const bool have_slot = found && (!found->data.empty() || found->image || found->raw_gone || found->host_w);
    // a frame buffer read as a texture (its copy), when it was drawn after anything was uploaded there
    bool surface_there = false;
    if ((tbp & 31u) == 0) {
        for (int i = 0; i < kSurfaces; ++i) {
            Surface &s = g_surfaces[i];
            if (s.fbp == tbp / 32) surface_there = true;
            if (s.fbp != tbp / 32 || !(s.drawn || s.copy_valid)) continue;
            if (have_slot && found->stamp > s.stamp) break;
            if (i == g_efb) save_efb();
            if (!s.copy_valid) break;
            s.read_frame = ps2::frame_count();
            sampler.wrap_s = sampler.wrap_t = WL_GX_WRAP_CLAMP;
            wl_gx_direct_texture(0, &s.tex, &sampler, nullptr);
            out.textured = true;
            out.su = static_cast<float>(tw) / static_cast<float>(s.cw);
            out.sv = static_cast<float>(th) / static_cast<float>(s.ch);
            out.projected = !fst;
            out.texel_coords = fst;
            if (fst) {
                out.su = 1.0f / (16.0f * static_cast<float>(s.cw));
                out.sv = 1.0f / (16.0f * static_cast<float>(s.ch));
            }
            return out;
        }
    }
    if (!have_slot) {
        once("a texture that was not uploaded where TBP points", tbp, psm);
        return out;
    }
    Slot &slot = *found;
    const std::uint32_t bits = psm_bits(psm);
    const bool indexed = bits <= 8;
    if (psm_bits(slot.psm) != bits) {
        once("a texture read in another format than it was uploaded in", tbp, (slot.psm << 8) | psm);
        return out;
    }
    if (psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH) once("a texture in the upper bits of a 32-bit buffer", tbp, psm);
    const WlGxTlut *tlut = nullptr;
    lap(0xC001u);
    if (indexed) {
        tlut = palette_for(tex0, b.texa, bits == 4);
        if (!tlut) return out;
    }
    lap(0xC002u);
    // GX repeats a power of two only; a clamped texture needs no more than the slot has
    const bool repeats = sampler.wrap_s == WL_GX_WRAP_REPEAT || sampler.wrap_t == WL_GX_WRAP_REPEAT;
    const std::uint32_t gw = std::min<std::uint32_t>(repeats ? tw : std::min(tw, (slot.w + 7u) & ~7u), 1024), gh = std::min<std::uint32_t>(repeats ? th : std::min(th, (slot.h + 7u) & ~7u), 1024);
    if (!slot_image(slot, gw, gh, indexed, b.texa) && slot.host_yuv) return out;
    lap(0xC003u);
    if (slot.host_yuv) {
        // (a movie's picture as its planes: Y on map 0 as the game samples it, Cb and Cr on 1 and 2 by the same
        // coordinates, half its size each way, filtered)
        WlGxSampler chroma = sampler;
        chroma.wrap_s = chroma.wrap_t = WL_GX_WRAP_CLAMP;
        chroma.mag_filter = chroma.min_filter = WL_GX_FILTER_LINEAR;
        auto *const y_image = static_cast<std::uint8_t *>(slot.image);
        const std::size_t luma = std::size_t{gw} * gh;
        static WlGxTexObj planes[3];
        const std::uint8_t *const at[3] = {y_image, y_image + luma, y_image + luma + luma / 4};
        for (int k = 0; k < 3; ++k) {
            WlGxTexDesc desc;
            std::memset(&desc, 0, sizeof desc);
            desc.image = const_cast<std::uint8_t *>(at[k]);
            desc.width = static_cast<std::uint16_t>(k ? gw / 2 : gw);
            desc.height = static_cast<std::uint16_t>(k ? gh / 2 : gh);
            desc.format = WL_GX_TEX_I8;
            desc.mips = 1;
            desc.sampler = k ? chroma : sampler;
            if (wl_gx_tex_init_ex(&planes[k], &desc) != WL_OK) {
                once("a movie picture's plane GX does not take", gw, gh);
                return out;
            }
            wl_gx_direct_texture(static_cast<std::uint32_t>(k), &planes[k], k ? &chroma : &sampler, nullptr);
        }
        ++g_stats.binds;
        out.textured = true;
        out.yuv = true;
        out.projected = !fst;
        out.texel_coords = fst;
        if (fst) {
            out.su = 1.0f / (16.0f * static_cast<float>(gw));
            out.sv = 1.0f / (16.0f * static_cast<float>(gh));
        } else {
            out.su = static_cast<float>(tw) / static_cast<float>(gw);
            out.sv = static_cast<float>(th) / static_cast<float>(gh);
        }
        return out;
    }
    const std::uint32_t place = tlut ? tlut_place(tlut) : 0u;
    const std::uint32_t size = gw << 16 | gh;
    const std::uint32_t how = slot.image_format | static_cast<std::uint32_t>(sampler.wrap_s) << 16 | static_cast<std::uint32_t>(sampler.wrap_t) << 20 | (linear ? 1u << 24 : 0u);
    Made &m = g_made[(static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(slot.image) >> 5) ^ how >> 16) & 127u];
    if (m.image != slot.image || m.size != size || m.how != how) {
        WlGxTexDesc desc;
        std::memset(&desc, 0, sizeof desc);
        desc.image = slot.image;
        desc.width = static_cast<std::uint16_t>(gw);
        desc.height = static_cast<std::uint16_t>(gh);
        desc.format = slot.image_format;
        desc.mips = 1;
        desc.tlut = static_cast<decltype(desc.tlut)>(place);
        desc.sampler = sampler;
        m.image = nullptr;
        if (wl_gx_tex_init_ex(&m.obj, &desc) != WL_OK) {
            once("a texture GX does not take", gw, gh);
            return out;
        }
        m.image = slot.image;
        m.size = size;
        m.how = how;
    } else if (tlut && m.obj.tlut != place) {
        wl_gx_tex_set_tlut(&m.obj, place);
    }
    const WlGxTexObj &obj = m.obj;
    ++g_stats.binds;
    lap(0xC004u);
    wl_gx_direct_texture(0, &obj, &sampler, tlut);
    lap(0xC005u);
    out.textured = true;
    out.projected = !fst;
    out.texel_coords = fst;
    if (fst) {
        out.su = 1.0f / (16.0f * static_cast<float>(gw));
        out.sv = 1.0f / (16.0f * static_cast<float>(gh));
    } else {
        out.su = static_cast<float>(tw) / static_cast<float>(gw);
        out.sv = static_cast<float>(th) / static_cast<float>(gh);
    }
    // (kept for the next bind of the same: a picture in a slot's image, made for the pixels the slot has, at a page
    // no surface has)
    if (!surface_there && slot.image && slot.image_version == slot.version && slot.image_w == gw && slot.image_h == gh && !slot.host_w) {
        kept.tex0 = tex0;
        kept.texa = b.texa;
        kept.how = how_key;
        kept.surfaces = g_surface_pages;
        kept.image = slot.image;
        kept.gw = gw;
        kept.gh = gh;
        kept.made = &m;
        kept.sampler = sampler;
        kept.out = out;
        kept.clut = nullptr;
        kept.palette = nullptr;
        bool keep = true;
        if (tlut) {
            const std::uint32_t cbp = static_cast<std::uint32_t>(tex0 >> 37) & 0x3FFFu;
            kept.clut = slot_at(cbp);
            kept.palette = reinterpret_cast<Palette *>(reinterpret_cast<char *>(const_cast<WlGxTlut *>(tlut)) - offsetof(Palette, tlut));
            keep = kept.clut != nullptr;
            if (keep) kept.palette_key = palette_key_of(*kept.clut, cbp, static_cast<std::uint32_t>(tex0 >> 56) & 0x1Fu, bits == 4, b.texa);
            keep = keep && kept.palette->key == kept.palette_key;
        }
        if (keep) kept.slot = &slot;
    }
    return out;
}

// The blend (A - B) * C + D as GX's factors of the source and the destination.
struct Blend {
    WlGxBlendMode mode = WL_GX_BM_NONE;
    WlGxBlendFactor src = WL_GX_BL_ONE, dst = WL_GX_BL_ZERO;
    bool premultiply = false;  // the TEV multiplies the colour by its alpha (Cd - C * Cs)
    bool fix = false;          // C is FIX: the TEV's alpha is that constant
    bool by_dest = false;      // C is the destination's alpha: the factors are the EFB's alpha (dst_alpha)
    std::uint8_t fix_alpha = 255;
};

// The EFB keeps a destination alpha (RGBA6: six bits a channel, dithered), and a blend by the GS's destination alpha
// is GX's by the EFB's: a stage's ground is drawn in layers, each blended by the alpha the one under it left. Without it
// (PS2_GX_DSTALPHA=0) that alpha is taken as 1.0, eight bits a channel: the layers show as rectangles.
bool dst_alpha() {
    static const bool on = !(std::getenv("PS2_GX_DSTALPHA") && std::getenv("PS2_GX_DSTALPHA")[0] == '0');
    return on;
}

Blend blend_of(std::uint64_t alpha) {
    Blend out;
    const std::uint32_t a = static_cast<std::uint32_t>(alpha) & 3u, b = static_cast<std::uint32_t>(alpha >> 2) & 3u;
    const std::uint32_t c = static_cast<std::uint32_t>(alpha >> 4) & 3u, d = static_cast<std::uint32_t>(alpha >> 6) & 3u;
    const std::uint32_t fix = static_cast<std::uint32_t>(alpha >> 32) & 0xFFu;
    // coefficient of Cs and of Cd as k0 + k1 * C
    int s0 = d == 0, s1 = (a == 0) - (b == 0), d0 = d == 1, d1 = (a == 1) - (b == 1);
    bool c_is_one = false, c_is_zero = false;
    if (c == 2) {
        if (fix >= 0x80u) c_is_one = true;
        else if (fix == 0) c_is_zero = true;
        else {
            out.fix = true;
            out.fix_alpha = alpha2(fix);
        }
    } else if (c == 1) {
        // the destination's alpha: the EFB's (dst_alpha); a subtracting blend by it, or no alpha in the EFB, takes it as 1.0
        const bool subtracting = s0 <= 0 && s1 <= 0 && (s0 < 0 || s1 < 0);
        if (dst_alpha() && !subtracting) {
            out.by_dest = true;
        } else {
            c_is_one = true;
            static bool said = false;
            if (!said) { said = true; once("a blend by the destination's alpha (taken as 1.0)"); }
        }
    }
    if (c_is_one) { s0 += s1; d0 += d1; s1 = d1 = 0; }
    if (c_is_zero) s1 = d1 = 0;
    const bool by_dest = out.by_dest;
    const auto factor = [by_dest](int k0, int k1) {
        if (k1 == 0) return k0 > 0 ? WL_GX_BL_ONE : WL_GX_BL_ZERO;
        if (k0 == 0 && k1 == 1) return by_dest ? WL_GX_BL_DSTALPHA : WL_GX_BL_SRCALPHA;
        if (k0 == 1 && k1 == -1) return by_dest ? WL_GX_BL_INVDSTALPHA : WL_GX_BL_INVSRCALPHA;
        return WL_GX_BL_ONE;
    };
    out.mode = WL_GX_BM_BLEND;
    if (s0 <= 0 && s1 <= 0 && (s0 < 0 || s1 < 0)) {
        // Cd - Cs or Cd - C * Cs
        out.mode = WL_GX_BM_SUBTRACT;
        out.premultiply = s1 < 0;
        if (d0 != 1 || d1 != 0) once("a subtracting blend with a scaled destination", static_cast<std::uint32_t>(alpha));
        return out;
    }
    if ((s0 == 1 && s1 == 1) || (d0 == 1 && d1 == 1) || s0 < 0 || d0 < 0 || (d0 == 0 && d1 < 0)) once("a blend GX has no factors for (approximated)", static_cast<std::uint32_t>(alpha));
    out.src = factor(s0, s1);
    out.dst = factor(d0, d1);
    if (out.src == WL_GX_BL_ONE && out.dst == WL_GX_BL_ZERO) out.mode = WL_GX_BM_NONE;
    return out;
}

// (a kind of draw for prepare() and apply(): a triangle strip under an environment map, strip_open's env)
constexpr int kEnvKind = 0x100;
WlGxDirectLayout g_plain_layout;  // the layout of the last apply()
// The parts of the last setup applied, each by what it was made of: a setup that differs from it only in its texture,
// which most do, sends none of them again (while g_applied.fine says they are what GX holds).
// The IPU's CSC (1.164 (Y - 16) + 1.596 (Cr - 128) and so on) as TEV stages over maps 0,
// 1, 2 (Y, Cb, Cr), half of it summed and doubled at the end: each chroma stage is lerp(a, b, chroma) = a + (b - a)
// chroma, a slope of each sign and an offset per channel, the offsets' rest preloaded in REG0 and two biases of -128.
// (Fitted against the CSC over all Y, Cb, Cr with wl_tev_eval: 0.6 of 255 off on average, 4 at most; the 16-bit
// RGB5A3 picture before it was up to 7 off.) Then the GS's texture function: modulate by the vertex colour (x2),
// or decal; the alpha the CSC's (opaque) or the vertex's.
void yuv_stages(WlTevProgram &tev, WlTevStage *st, std::uint32_t tfx, bool tcc) {
    wl_tev_preload(&tev, WL_TEV_REG0, 0x90AA7700u);  // (144, 170, 119)
    wl_tev_preload(&tev, WL_TEV_REG1, 0x00320000u);  // (0, 50, 0)
    wl_tev_preload(&tev, WL_TEV_REG2, 0x00680000u);  // (0, 104, 0)
    const int k_cb = wl_tev_konst_slot(&tev, 0x0000FFFFu), k_cr = wl_tev_konst_slot(&tev, 0xCC0000FFu), k_y = wl_tev_konst_slot(&tev, 0x949494FFu);
    wl_tev_stage_order(st, 0, 1, WL_TEV_NONE);
    st->kcsel = wl_tev_kcsel(static_cast<std::uint32_t>(k_cb), WL_TEV_K_RGB);
    wl_tev_stage_color(st, WL_TEV_CC_C1, WL_TEV_CC_KONST, WL_TEV_CC_TEXC, WL_TEV_CC_C0, WL_TEV_ADD, WL_TEV_BIAS_SUBHALF, WL_TEV_SCALE_1, false, WL_TEV_PREV);
    st = wl_tev_add_stage(&tev);
    wl_tev_stage_order(st, 0, 2, WL_TEV_NONE);
    st->kcsel = wl_tev_kcsel(static_cast<std::uint32_t>(k_cr), WL_TEV_K_RGB);
    wl_tev_stage_color(st, WL_TEV_CC_C2, WL_TEV_CC_KONST, WL_TEV_CC_TEXC, WL_TEV_CC_CPREV, WL_TEV_ADD, WL_TEV_BIAS_SUBHALF, WL_TEV_SCALE_1, false, WL_TEV_PREV);
    st = wl_tev_add_stage(&tev);
    wl_tev_stage_order(st, 0, 0, WL_TEV_CH_COLOR0A0);
    st->kcsel = wl_tev_kcsel(static_cast<std::uint32_t>(k_y), WL_TEV_K_RGB);
    wl_tev_stage_color(st, WL_TEV_CC_ZERO, WL_TEV_CC_KONST, WL_TEV_CC_TEXC, WL_TEV_CC_CPREV, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_2, true, WL_TEV_PREV);
    if (tcc && tfx == 1) {
        st->kasel = wl_tev_kasel(static_cast<std::uint32_t>(k_y), WL_TEV_K_A);
        wl_tev_stage_alpha(st, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_KONST, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
    } else {
        wl_tev_stage_alpha(st, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_RASA, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
    }
    if (tfx != 1) {
        st = wl_tev_add_stage(&tev);
        wl_tev_stage_order(st, WL_TEV_NONE, WL_TEV_NONE, WL_TEV_CH_COLOR0A0);
        wl_tev_stage_color(st, WL_TEV_CC_ZERO, WL_TEV_CC_CPREV, WL_TEV_CC_RASC, WL_TEV_CC_ZERO, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_2, true, WL_TEV_PREV);
    }
}

struct Fine {
    std::uint32_t tev = 0, compare = 0, depth = 0, colour = 0;
    std::uint64_t scissor = 0, blend = 0;
} g_fine;
// The plain layout and projection of the setup applied were not sent: its strip was to go through the transform
// unit, which sets its own (strip_transform). Whoever draws plain vertices under it sends them first (plain_mode).
bool g_plain_due = false;
void apply(const Setup &b, const Binding &tex, int kind, bool transformed) {
    ++g_stats.applies;
    if (!g_stats_at_exit.first_frame) g_stats_at_exit.first_frame = ps2::frame_count();
    const std::uint64_t prim = b.prim;
    const bool tme = tex.textured, abe = (prim >> 6) & 1u;
    const std::uint32_t tfx = static_cast<std::uint32_t>(b.ctx.tex0 >> 35) & 3u;
    const bool tcc = (b.ctx.tex0 >> 34) & 1u;
    const std::uint64_t test = b.ctx.test;

    WlGxDirectLayout layout;
    std::memset(&layout, 0, sizeof layout);
    layout.colors = 1;
    if (tme) {
        if (tex.projected) layout.texcoords_projected = 1u;
        else layout.texcoords = 1u;
    }
    g_plain_layout = layout;
    Fine &fine = g_fine;
    const bool all = !g_applied.fine;

    const Blend blend = abe ? blend_of(b.ctx.alpha) : Blend{};

    // (a strip under an environment map, strip_open's env: the lit colour doubled and held to 1 by a stage of its
    // own, then times the texture)
    const bool env = tme && (kind & kEnvKind) != 0;
    const bool yuv = tme && tex.yuv;
    const std::uint32_t tev_key = (tme ? 1u | (tfx << 1) | (tcc ? 8u : 0u) : 0u) | (blend.fix ? 16u : 0u) | (blend.premultiply ? 32u : 0u) | (env ? 64u : 0u) |
                                  (static_cast<std::uint32_t>(blend.fix_alpha) << 8) | (yuv ? 1u << 16 : 0u);
    if (all || fine.tev != tev_key) {
    fine.tev = tev_key;
    WlTevProgram tev;
    wl_tev_program_init(&tev);
    WlTevStage *st = wl_tev_add_stage(&tev);
    if (yuv) {
        yuv_stages(tev, st, tfx, tcc);
    } else if (env) {
        wl_tev_stage_order(st, WL_TEV_NONE, WL_TEV_NONE, WL_TEV_CH_COLOR0A0);
        wl_tev_stage_color(st, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_RASC, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_2, true, WL_TEV_PREV);
        wl_tev_stage_alpha(st, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_RASA, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        st = wl_tev_add_stage(&tev);
        wl_tev_stage_order(st, 0, 0, WL_TEV_NONE);
        if (tfx == 1) wl_tev_stage_color(st, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_TEXC, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        else wl_tev_stage_color(st, WL_TEV_CC_ZERO, WL_TEV_CC_TEXC, WL_TEV_CC_CPREV, WL_TEV_CC_ZERO, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        if (!tcc) wl_tev_stage_alpha(st, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_APREV, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        else if (tfx == 0) wl_tev_stage_alpha(st, WL_TEV_CA_ZERO, WL_TEV_CA_TEXA, WL_TEV_CA_APREV, WL_TEV_CA_ZERO, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        else wl_tev_stage_alpha(st, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_TEXA, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
    } else if (tme) {
        wl_tev_stage_order(st, 0, 0, WL_TEV_CH_COLOR0A0);
        if (tfx == 1) wl_tev_stage_color(st, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_TEXC, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        else wl_tev_stage_color(st, WL_TEV_CC_ZERO, WL_TEV_CC_TEXC, WL_TEV_CC_RASC, WL_TEV_CC_ZERO, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_2, true, WL_TEV_PREV);
        if (!tcc) wl_tev_stage_alpha(st, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_RASA, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        else if (tfx == 0) wl_tev_stage_alpha(st, WL_TEV_CA_ZERO, WL_TEV_CA_TEXA, WL_TEV_CA_RASA, WL_TEV_CA_ZERO, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        else wl_tev_stage_alpha(st, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_TEXA, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        if (tfx >= 2) once("the highlight texture functions (drawn as modulate)", tfx);
    } else {
        wl_tev_stage_order(st, WL_TEV_NONE, WL_TEV_NONE, WL_TEV_CH_COLOR0A0);
        wl_tev_stage_color(st, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_RASC, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        wl_tev_stage_alpha(st, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_RASA, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
    }
    if (blend.fix || blend.premultiply) {
        WlTevStage *more = wl_tev_add_stage(&tev);
        wl_tev_stage_order(more, WL_TEV_NONE, WL_TEV_NONE, WL_TEV_NONE);
        if (blend.fix) {
            const int slot = wl_tev_konst_slot(&tev, 0xFFFFFF00u | blend.fix_alpha);
            more->kasel = wl_tev_kasel(static_cast<std::uint32_t>(slot < 0 ? 0 : slot), WL_TEV_K_A);
            wl_tev_stage_alpha(more, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_KONST, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        } else {
            wl_tev_stage_alpha(more, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_APREV, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        }
        if (blend.premultiply) wl_tev_stage_color(more, WL_TEV_CC_ZERO, WL_TEV_CC_CPREV, blend.fix ? WL_TEV_CC_KONST : WL_TEV_CC_APREV, WL_TEV_CC_ZERO, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        else wl_tev_stage_color(more, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_CPREV, WL_TEV_ADD, WL_TEV_BIAS_ZERO, WL_TEV_SCALE_1, true, WL_TEV_PREV);
        if (blend.premultiply && blend.fix) more->kcsel = wl_tev_kcsel(0, WL_TEV_K_A);
    }
    wl_tev_apply_unchecked(&tev);
    }

    if (transformed) {
        g_plain_due = true;
    } else {
        wl_gx_direct_layout(&layout);
        set_projection();
        g_plain_due = false;
    }
    if (all || fine.scissor != b.ctx.scissor) {
        fine.scissor = b.ctx.scissor;
        const std::uint32_t x0 = static_cast<std::uint32_t>(b.ctx.scissor) & 0x7FFu, x1 = static_cast<std::uint32_t>(b.ctx.scissor >> 16) & 0x7FFu;
        const std::uint32_t y0 = static_cast<std::uint32_t>(b.ctx.scissor >> 32) & 0x7FFu, y1 = static_cast<std::uint32_t>(b.ctx.scissor >> 48) & 0x7FFu;
        const std::uint32_t sx = std::min(x0, kEfbW), sy = std::min(y0, kEfbH);
        const std::uint32_t ex = std::min(x1 + 1, kEfbW), ey = std::min(y1 + 1, kEfbH);
        wl_gx_direct_scissor(sx, sy, ex > sx ? ex - sx : 0, ey > sy ? ey - sy : 0);
    }

    const std::uint64_t blend_key = abe ? b.ctx.alpha | (1ull << 63) : 0ull;
    if (all || fine.blend != blend_key) {
        fine.blend = blend_key;
        wl_gx_direct_blend(blend.mode, blend.src, blend.dst);
    }

    // the alpha test: what fails is not drawn (AFAIL KEEP); the other AFAIL modes draw part of it, and are drawn whole
    const std::uint32_t compare_key = (test & 1u) ? static_cast<std::uint32_t>(test) & 0x3FFFu : 0u;
    if (all || fine.compare != compare_key) {
    fine.compare = compare_key;
    WlGxCompare compare = WL_GX_ALWAYS;
    std::uint8_t ref = 0;
    if (test & 1u) {
        const std::uint32_t atst = static_cast<std::uint32_t>(test >> 1) & 7u, afail = static_cast<std::uint32_t>(test >> 12) & 3u;
        static const WlGxCompare kCompare[8] = {WL_GX_NEVER, WL_GX_ALWAYS, WL_GX_LESS, WL_GX_LEQUAL, WL_GX_EQUAL, WL_GX_GEQUAL, WL_GX_GREATER, WL_GX_NEQUAL};
        if (afail == 0) {
            compare = kCompare[atst];
            ref = alpha2(static_cast<std::uint32_t>(test >> 4) & 0xFFu);
        } else if (atst != 1) {
            once("an alpha test that keeps part of a failing pixel (AFAIL)", atst, afail);
        }
    }
    wl_gx_direct_alpha_compare(compare, ref);
    }

    const std::uint32_t fbmsk = static_cast<std::uint32_t>(b.ctx.frame >> 32);
    const std::uint32_t colour_key = ((fbmsk & 0x00FFFFFFu) != 0x00FFFFFFu ? 1u : 0u) | ((fbmsk & 0xFF000000u) != 0xFF000000u ? 2u : 0u);
    if (all || fine.colour != colour_key) {
        fine.colour = colour_key;
        wl_gx_direct_color_update((colour_key & 1u) != 0, (colour_key & 2u) != 0);
    }

    const bool zte = (test >> 16) & 1u, zmsk = (b.ctx.zbuf >> 32) & 1u;
    const std::uint32_t ztst = static_cast<std::uint32_t>(test >> 17) & 3u;
    const std::uint32_t depth_key = zte ? 1u | (ztst << 1) | (zmsk ? 8u : 0u) : 0u;
    if (all || fine.depth != depth_key) {
        fine.depth = depth_key;
        static const WlGxCompare kDepth[4] = {WL_GX_NEVER, WL_GX_ALWAYS, WL_GX_GEQUAL, WL_GX_GREATER};
        if (!zte) wl_gx_direct_zmode(false, WL_GX_ALWAYS, false);
        else wl_gx_direct_zmode(true, kDepth[ztst], !zmsk);
    }
    // A pixel the alpha test drops writes no depth: where it would, the depth is tested and written after the texture, not
    // before it (the quicker way, and GX's choice unless told). The layer sends only what changes.
    const bool drops = (test & 1u) && ((test >> 1) & 7u) != 1u && ((test >> 12) & 3u) == 0u;
    wl_gx_direct_zcompare_early(!(drops && zte && !zmsk));
    g_applied.fine = true;
}

// GX made ready for draws with this setup: the target and its depth, the texture, the state. Nothing is done when the
// last prepare was for the same setup and nothing changed GX since. False: nothing of it can be drawn (its texture is
// not there).
Setup g_prepared;
std::uint32_t g_prepares = 0;
Binding g_prepared_tex;
int g_prepared_kind = -1;
// (after a transformed strip: the layout and the projection of the setup that is applied, for vertices that come
// transformed)
void plain_mode() {
    wl_gx_direct_layout(&g_plain_layout);
    set_projection();
    g_plain_due = false;
}
// `transformed`: for a strip that may go through the transform unit (strip_open: the mode is then left as it is, and
// whoever draws sees to it).
bool prepare(const Setup &b, int kind, Binding &tex, bool transformed = false) {
    // (a title's unseen buffers: a draw into one is not made, and what an earlier use left of the buffer goes: nothing
    // is then there to be read as a texture, and a draw that asks for it finds none and is not made, bind_texture)
    if (g_unseen_span != ~0u) {
        const std::uint32_t page = static_cast<std::uint32_t>(b.ctx.frame) & 0x1FFu;
        const bool in = page - g_unseen_first <= g_unseen_span;
        if (in) g_unseen_frame = ps2::frame_count();
        if (in || (page == g_unseen_also && g_unseen_frame == ps2::frame_count())) {
            for (int i = 0; i < kSurfaces; ++i) {
                Surface &s = g_surfaces[i];
                if (i != g_efb && s.fbp == page && (s.drawn || s.copy_valid)) {
                    s.drawn = false;
                    s.copy_valid = false;
                }
            }
            tex = Binding{};
            return false;
        }
    }
    const std::uint64_t test = b.ctx.test;
    const bool zte = (test >> 16) & 1u, zwrite = zte && !((b.ctx.zbuf >> 32) & 1u), ztest = zte && ((test >> 17) & 3u) >= 2;
    // (only the texture another than the setup's that GX is ready for: its place, its size, its palette, how it wraps
    // and is filtered. A model's parts come so, one after the other, and what the target, the stages, the blend and the
    // tests are made ready by is the same words: the texture is bound and the rest stands. The stages read TEX0's
    // function and its alpha's source, bits 34 to 36, and of the bind whether there is a texture, projected or not.
    // PS2_GX_TEXTURE_ONLY=0: such a setup is made ready whole.)
    static const bool texture_only_on = !std::getenv("PS2_GX_TEXTURE_ONLY") || std::getenv("PS2_GX_TEXTURE_ONLY")[0] != '0';
    const auto texture_only = [&] {
        const Setup &a = g_prepared;
        return texture_only_on && ((b.prim >> 4) & 1u) && a.prim == b.prim && a.fogcol == b.fogcol && a.ctx.xyoffset == b.ctx.xyoffset && a.ctx.scissor == b.ctx.scissor &&
               a.ctx.alpha == b.ctx.alpha && a.ctx.test == b.ctx.test && a.ctx.fba == b.ctx.fba && a.ctx.frame == b.ctx.frame && a.ctx.zbuf == b.ctx.zbuf &&
               ((a.ctx.tex0 ^ b.ctx.tex0) & (7ull << 34)) == 0 && g_prepared_tex.textured && !g_prepared_tex.yuv;
    };
    bool ready = false;
    if (g_applied.valid && g_prepared_kind == kind && same_words(g_prepared, b)) {
        if ((g_mode || g_plain_due) && !transformed) plain_mode();
        ready = true;
    } else if (g_applied.valid && g_prepared_kind == kind && texture_only()) {
        ++g_prepares;
        ++g_texture_only[0];
        const Binding was = g_prepared_tex;
        Binding now;
        {
            const ps2::spans::Span bind(ps2::spans::kGxBind);
            const ps2::phase::Scope phase_bind(ps2::phase::kBind);
            now = bind_texture(b);
        }
        if (g_applied.valid && now.textured && !now.yuv && now.projected == was.projected) {
            g_prepared_tex = now;
            copy_words(g_prepared, b);
            if ((g_mode || g_plain_due) && !transformed) plain_mode();
            ready = true;
        } else {
            --g_texture_only[0];
        }
    }
    if (!ready) {
        ++g_texture_only[1];
        if (static const bool why = std::getenv("PS2_GX_WHOLE_WHY") != nullptr; why) {
            static std::uint32_t n[14], calls = 0;
            const Setup &a = g_prepared;
            ++n[!g_applied.valid ? 0 : g_prepared_kind != kind ? 1 : !((b.prim >> 4) & 1u) ? 2 : a.prim != b.prim ? 3 : a.fogcol != b.fogcol ? 4 : a.ctx.xyoffset != b.ctx.xyoffset ? 5 :
                a.ctx.scissor != b.ctx.scissor ? 6 : a.ctx.alpha != b.ctx.alpha ? 7 : a.ctx.test != b.ctx.test ? 8 : a.ctx.fba != b.ctx.fba ? 9 : a.ctx.frame != b.ctx.frame ? 10 :
                a.ctx.zbuf != b.ctx.zbuf ? 11 : ((a.ctx.tex0 ^ b.ctx.tex0) & (7ull << 34)) ? 12 : 13];
            if ((++calls & 4095u) == 0)
                std::fprintf(stderr, "[gx] made ready whole: %u nothing applied, %u kind, %u no texture, %u prim, %u fogcol, %u offset, %u scissor, %u alpha, %u test, %u fba, %u frame, %u zbuf, %u tex function, %u bind\n",
                             n[0], n[1], n[2], n[3], n[4], n[5], n[6], n[7], n[8], n[9], n[10], n[11], n[12], n[13]);
        }
        const ps2::spans::Span span(ps2::spans::kGxPrepare);
        const ps2::phase::Scope phase_scope(ps2::phase::kPrepare);
        ++g_prepares;
        // (the target and its depth stand when GX is as the last setup left it and this one draws into the same
        // buffers, with a depth or without as that one: PS2_GX_TEXTURE_ONLY=0 asks for them every time)
        static bool depth_was = false;
        const bool depth_now = zwrite || ztest;
        const bool targets_stand = texture_only_on && g_applied.valid && g_prepared.ctx.frame == b.ctx.frame && g_prepared.ctx.zbuf == b.ctx.zbuf && depth_was == depth_now;
        g_applied.valid = false;
        ps2::spans::Laps lap;
        if (!targets_stand) {
            const ps2::phase::Scope phase_target(ps2::phase::kTarget);
            target(static_cast<std::uint32_t>(b.ctx.frame) & 0x1FFu);
            if (depth_now) depth_target(static_cast<std::uint32_t>(b.ctx.zbuf) & 0x1FFu);
        }
        depth_was = depth_now;
        lap(0xF001u);
        g_prepared_tex = Binding{};
        if ((b.prim >> 4) & 1u) {
            const ps2::spans::Span bind(ps2::spans::kGxBind);
            const ps2::phase::Scope phase_bind(ps2::phase::kBind);
            g_prepared_tex = bind_texture(b);
        }
        copy_words(g_prepared, b);
        g_prepared_kind = kind;
        if (!((b.prim >> 4) & 1u) || g_prepared_tex.textured) {
            const ps2::spans::Span applying(ps2::spans::kGxApply);
            const ps2::phase::Scope phase_apply(ps2::phase::kApply);
            apply(b, g_prepared_tex, kind, transformed);
            g_applied.valid = true;
        }
    }
    tex = g_prepared_tex;
    // a texture that is not there: nothing of it is drawn (white shapes over the picture are worse)
    if (((b.prim >> 4) & 1u) && !tex.textured) return false;
    Surface &into = g_surfaces[g_efb];
    const std::uint32_t reach_x = std::min((static_cast<std::uint32_t>(b.ctx.scissor >> 16) & 0x7FFu) + 4u, kEfbW) & ~3u;
    const std::uint32_t reach_y = std::min((static_cast<std::uint32_t>(b.ctx.scissor >> 48) & 0x7FFu) + 4u, kEfbH) & ~3u;
    into.w = std::max(into.w, reach_x);
    into.h = std::max(into.h, reach_y);
    into.drawn = true;
    into.drawn_frame = ps2::frame_count();
    into.stamp = ++g_clock;
    if (zwrite) {
        g_efb_depth_written = true;
        g_efb_depth_w = std::max(g_efb_depth_w, reach_x);
        g_efb_depth_h = std::max(g_efb_depth_h, reach_y);
    }
    return true;
}

// (the shape of the kept list called last, while nothing but arrays was set since: whatever draws or sets state ends it;
// strip_again)
std::uint64_t g_called_shape = 0;
void flush_batch() {
    Batch &b = g_batch;
    if (!b.count) return;
    g_called_shape = 0;
    const std::uint32_t count = b.count;
    b.count = 0;
    Binding tex;
    if (!prepare(b.setup, b.kind, tex)) return;
    for (std::uint32_t i = 0; i < count; ++i) {
        const Batch::V &in = b.v[i];
        WlGxDirectVertex &o = g_out[i];
        o.position[0] = in.x;
        o.position[1] = in.y;
        o.position[2] = in.z;
        o.color[0][0] = in.r;
        o.color[0][1] = in.g;
        o.color[0][2] = in.b;
        o.color[0][3] = in.a;
        if (tex.textured) {
            o.texcoord[0][0] = in.s * tex.su;
            o.texcoord[0][1] = in.t * tex.sv;
            if (tex.projected) o.texcoord_q[0] = in.q;
        }
    }
    ++g_stats.batches;
    g_stats.vertices += count;
    wl_gx_direct_draw(static_cast<WlGxDirectPrim>(b.kind), g_out, count);
}

// The setup of the next draws, as the registers are now.
void capture(const State &s, std::uint64_t prim, Setup &now) {
    static_assert(sizeof(Setup) == 17 * 8, "a setup is its registers, nothing between them");
    now.prim = prim & 0x7F8u;  // what is drawn how; the type is the batch's kind
    now.texa = s.texa;
    now.texclut = s.texclut;
    now.fogcol = s.fogcol;
    copy_words(now.ctx, s.ctx[(prim >> 9) & 1u]);
    if (!((prim >> 4) & 1u)) now.ctx.tex0 = now.ctx.tex1 = now.ctx.clamp = 0;  // untextured: the texture registers do not matter
}

inline void put(const State &s, const Setup &b, const Vertex &v, const Vertex &flat, float zscale, std::uint32_t zshift, float ofx, float ofy, bool uv) {
    Batch::V &o = g_batch.v[g_batch.count++];
    o.x = static_cast<float>(v.x) * (1.0f / 16.0f) - ofx + 0.5f;
    o.y = static_cast<float>(v.y) * (1.0f / 16.0f) - ofy + 0.5f;
    o.z = static_cast<float>(v.z >> zshift) * zscale;
    const Vertex &c = ((b.prim >> 3) & 1u) ? v : flat;
    o.r = c.r;
    o.g = c.g;
    o.b = c.b;
    o.a = alpha2(c.a);
    if (uv) {
        o.s = static_cast<float>(v.u);
        o.t = static_cast<float>(v.v);
        o.q = 1.0f;
    } else {
        o.s = v.s;
        o.t = v.t;
        o.q = v.q;
    }
    (void)s;
}

}  // namespace

// ---- the interface ------------------------------------------------------------------------------------------------------------

bool host_upload(std::uint32_t dbp, std::uint32_t dbw, std::uint32_t psm, std::uint32_t w, std::uint32_t h, const std::uint8_t *pixels, std::size_t bytes);

bool init(Mode m) {
    static bool up = false;
    if (!up) {
#if !defined(__wii__)
        if (!wl_gxsoft_attached() && wl_gxsoft_attach(nullptr) != WL_OK) return false;
#endif
        if (wl_platform_video_init() != WL_OK) return false;
        if (!wl_gx_ready()) wl_gx_set_efb_alpha(dst_alpha());  // (before GX starts: it sets the EFB's format)
        if (!wl_gx_ready() && wl_gx_init() != WL_OK) return false;
#if defined(__wii__)
        // The copies of the EFB (the render targets' pictures and depths) are textures and nothing else here: the
        // processor never reads or writes them, so its cache is not walked for every copy (each is discarded once,
        // where it is allocated).
        wl_gpu_buffer_invalidate_untouched(true);
#endif
        // A palette's entries stay as they are while GX may still load them (palette_for, settle): the load reads
        // them where they lie. The layer's own copies of every table it loads are sixteen, searched by their bytes
        // and written anew for most of the hundred palettes a frame of Tekken 5 takes in turn: 0.4 ms a frame.
        wl_gx_direct_tlut_source_old(true);
        // (and a palette here is found by what it holds, palette_for: two keys never name the same entries)
        wl_gx_shadow_tlut_keys_only(true);
        // PS2_GX_XF_SAFE=1: the transform unit's flush strip before the first primitive after any raster state, not
        // only after a copy or a token (wl/platform/gx_direct.h, wl_gx_direct_set_xf_flush_safe)
        if (const char *const safe = std::getenv("PS2_GX_XF_SAFE")) wl_gx_direct_set_xf_flush_safe(safe[0] == '1');
        // PS2_GX_TEV_SYNC: what goes ahead of a TEV colour register's load (wl/platform/tev.h, wl_tev_set_regsync): 1, the
        // default here, a pixel sync, without which a console gave some pixels in flight the wrong colour; 2 waits for
        // all of them; 0 nothing.
        const char *const tev_sync = std::getenv("PS2_GX_TEV_SYNC");
        wl_tev_set_regsync(tev_sync && *tev_sync ? std::atoi(tev_sync) : 1);
        // PS2_GX_RULES=1: every command read back out of the FIFO and out of the display lists it calls, and held
        // against the rules a console's GX has (wl/platform/gx_rules.h); a list written over while in use is named too
        if (const char *const rules = std::getenv("PS2_GX_RULES")) wl_gx_direct_rules(rules[0] == '1');
        // PS2_GX_BISECT=<name>[,<name>...]: the layer's switches for finding on a console what hangs its GPU
        // (wl/platform/gx_direct.h, WlGxBisect), by their names there; all off without it.
        if (const char *const names = std::getenv("PS2_GX_BISECT")) {
            WlGxBisect bisect = *wl_gx_bisect();
            static const struct {
                const char *name;
                bool WlGxBisect::*field;
            } kSwitches[] = {
                {"hang_try", &WlGxBisect::hang_try},         {"tlut_always", &WlGxBisect::tlut_always},     {"tlut_mem1", &WlGxBisect::tlut_mem1},
                {"no_tlut", &WlGxBisect::no_tlut},           {"no_textures", &WlGxBisect::no_textures},     {"tex_whole", &WlGxBisect::tex_whole},
                {"maps_fixed", &WlGxBisect::maps_fixed},     {"tex_flush_old", &WlGxBisect::tex_flush_old}, {"tex_flush_imask", &WlGxBisect::tex_flush_imask},
                {"copy_tex_sync", &WlGxBisect::copy_tex_sync}, {"regions_libogc", &WlGxBisect::regions_libogc}, {"tmem_shared", &WlGxBisect::tmem_shared},
                {"tmem_b", &WlGxBisect::tmem_b},             {"tmem_apart", &WlGxBisect::tmem_apart},       {"arrays_always", &WlGxBisect::arrays_always},
                {"vtx_inval", &WlGxBisect::vtx_inval},       {"fence_eager", &WlGxBisect::fence_eager},     {"frame_inv_old", &WlGxBisect::frame_inv_old},
                {"no_copies", &WlGxBisect::no_copies},       {"no_quads", &WlGxBisect::no_quads},           {"no_z_restore", &WlGxBisect::no_z_restore},
            };
            const std::string all = std::string(",") + names + ",";
            for (const auto &k : kSwitches)
                if (all.find(std::string(",") + k.name + ",") != std::string::npos) {
                    bisect.*(k.field) = true;
                    std::fprintf(stderr, "[gx] bisect: %s\n", k.name);
                }
            wl_gx_bisect_set(&bisect);
        }
        ps2wii::add_reclaimer(&give_back);
        if (!std::getenv("PS2_GX_NO_HOST_UPLOAD")) gs::set_host_upload(&host_upload);
        // (free32's lists have their room before memory runs short: a reclaimer must not allocate)
        g_retired[0].reserve(8192);
        g_retired[1].reserve(8192);
        up = true;
    }
    g_current_mode = m;
    std::fprintf(stderr, "[gx] the GS is drawn by GX (%s)\n", m == Mode::primary ? "alone" : "beside the software GS");
    return true;
}

void draw(const State &s, const Vertex *v, int count) {
    Batch &b = g_batch;
    const std::uint64_t prim = attributes(s);
    const std::uint32_t type = static_cast<std::uint32_t>(prim) & 7u;
    const int kind = type == 0 ? WL_GX_DIRECT_POINTS : (type == 1 || type == 2) ? WL_GX_DIRECT_LINES : type == 6 ? WL_GX_DIRECT_QUADS : WL_GX_DIRECT_TRIANGLES;
    if (b.generation != g_setup_generation || !b.have) {
        Setup now;
        capture(s, prim, now);
        if (!b.have || !same_words(now, b.setup)) {
            flush_batch();
            copy_words(b.setup, now);
            b.have = true;
        }
        b.generation = g_setup_generation;
    }
    const std::uint32_t emits = kind == WL_GX_DIRECT_QUADS ? 4u : static_cast<std::uint32_t>(count);
    if (b.kind != kind || b.count + emits > kMaxVerts) {
        flush_batch();
        b.kind = kind;
    }
    const Context &c = b.setup.ctx;
    const float ofx = static_cast<float>(static_cast<std::uint32_t>(c.xyoffset) & 0xFFFFu) * (1.0f / 16.0f);
    const float ofy = static_cast<float>(static_cast<std::uint32_t>(c.xyoffset >> 32) & 0xFFFFu) * (1.0f / 16.0f);
    const std::uint32_t zpsm = static_cast<std::uint32_t>(c.zbuf >> 24) & 0xFu;
    const std::uint32_t zshift = zpsm == 0 ? 8u : 0u;
    const float zscale = (zpsm == 2 || zpsm == 10) ? 256.0f / 16777215.0f : 1.0f / 16777215.0f;
    const bool uv = (b.setup.prim >> 8) & 1u;
    const Vertex &last = v[count - 1];
    if (kind == WL_GX_DIRECT_QUADS) {
        // a sprite: two corners, the second one's depth and colour
        Vertex a = v[0], d = v[1];
        a.z = d.z;
        Vertex bq = a, cq = d;
        bq.x = d.x;
        cq.x = a.x;
        if (uv) {
            bq.u = d.u;
            cq.u = a.u;
        } else {
            // one q for the sprite: plain coordinates
            const float q = d.q != 0.0f ? d.q : 1.0f;
            a.s /= q; a.t /= q; d.s /= q; d.t /= q;
            a.q = d.q = 1.0f;
            bq = a; cq = d;
            bq.x = d.x; bq.s = d.s;
            cq.x = a.x; cq.s = a.s;
        }
        bq.y = a.y;
        cq.y = d.y;
        if (uv) { bq.v = a.v; cq.v = d.v; } else { bq.t = a.t; cq.t = d.t; }
        put(s, b.setup, a, last, zscale, zshift, ofx, ofy, uv);
        put(s, b.setup, bq, last, zscale, zshift, ofx, ofy, uv);
        put(s, b.setup, d, last, zscale, zshift, ofx, ofy, uv);
        put(s, b.setup, cq, last, zscale, zshift, ofx, ofy, uv);
        return;
    }
    for (int i = 0; i < count; ++i) put(s, b.setup, v[i], last, zscale, zshift, ofx, ofy, uv);
}

// ---- display lists -------------------------------------------------------------------------------------------------
// A strip's vertices are written into memory as a display list, and the FIFO only gets the call (nine bytes): GX reads
// the list itself. Sending vertices through the FIFO is what an emulator's host pays most for (Dolphin leaves its
// translated code for every 32 bytes the write-gather pipe has taken, to hand them to its GPU thread: 24000 times a
// fight frame). The lists of a frame fill the room from its start: wl_gx_end_frame waits until GX has drawn the
// frame, so nothing reads them after it. A frame with more than fits sends the rest through the FIFO.
// PS2_GX_NO_LISTS=1: all of them through the FIFO, to compare.
// (640 KB each: a fight frame of Tekken 5 fills 466 KB at most, its story stage's 552, PS2_GX_STATS's "of the lists'
// room used at most"; with 512 its fighters' parts went the game's way once the room was full)
constexpr std::uint32_t kListRoom = 640u * 1024u;
// PS2_GX_NORMALS_APART=1: a lit strip's normals, which a title hands over in one row with their places, copied into an array
// of their own, 12 bytes each from a line's start. xi-on-anything saw GX light such rows in wrong colours on a console,
// for a reason not known, and arrays of normals alone right; Tekken 5's fight was seen right on one with the rows. So this is
// off, for a title whose lit models look wrong on a console and right in Dolphin. It costs the copy, and 320 KB more room.
bool normals_apart() {
    static const bool on = std::getenv("PS2_GX_NORMALS_APART") && std::getenv("PS2_GX_NORMALS_APART")[0] == '1';
    return on;
}
std::uint32_t list_room_bytes() { return normals_apart() ? kListRoom + 320u * 1024u : kListRoom; }
struct ListRoom {
    std::uint8_t *room[2] = {nullptr, nullptr};
    std::uint32_t used = 0;
    int now = 0;
    bool asked = false, taken = false;
} g_lists;

// (the rooms' memory: taken when first asked for, or before that by list_rooms_now)
void rooms_take() {
    ListRoom &l = g_lists;
    if (l.taken) return;
    l.taken = true;
    if (std::getenv("PS2_GX_NO_LISTS")) return;
    // (two rooms taken in turns: GX may still be reading the last frame's lists. PS2_GX_NO_OVERLAP=1: one room,
    // and every frame's end waits for GX, as before; to compare)
    g_overlap = std::getenv("PS2_GX_NO_OVERLAP") == nullptr;
    l.room[0] = static_cast<std::uint8_t *>(std::aligned_alloc(32, list_room_bytes()));
    if (g_overlap) l.room[1] = static_cast<std::uint8_t *>(std::aligned_alloc(32, list_room_bytes()));
    if (!l.room[0] || (g_overlap && !l.room[1])) {
        std::fprintf(stderr, "[gx] no memory for display lists: vertices go through the FIFO\n");
        std::free(l.room[0]);
        std::free(l.room[1]);
        l.room[0] = l.room[1] = nullptr;
        g_overlap = false;
    }
}

void lists_ask() {
    ListRoom &l = g_lists;
    if (l.asked) return;
    l.asked = true;
    rooms_take();
    // (said to the layer below once it is up: the first frame or list comes after that)
    if (!std::getenv("PS2_GX_NO_LISTS")) wl_gx_set_frame_overlap(g_overlap);
}
std::uint8_t *list_room(std::uint32_t bytes) {
    ListRoom &l = g_lists;
    lists_ask();
    // (a run that presents nothing, a check on a PC without a window: the game's own frames start the room anew)
    if (!g_stats.presents) {
        static std::uint64_t frame = 0;
        if (frame != ps2::frame_count()) {
            frame = ps2::frame_count();
            if (l.used > g_stats.room_most) g_stats.room_most = l.used;
            l.used = 0;
            if (g_overlap) l.now ^= 1;
        }
    }
    if (!l.room[0] || l.used + bytes > list_room_bytes()) return nullptr;
    return l.room[l.now] + l.used;
}
// (a frame was handed to GX: its lists stay where they are while the next frame's go into the other room)
void lists_next_frame() {
    if (g_lists.used > g_stats.room_most) g_stats.room_most = g_lists.used;
    g_lists.used = 0;
    if (g_overlap) g_lists.now ^= 1;
}

// Triangle strips of `n` vertices of `each` words, of which a vertex may say that its triangle is not drawn (cut). They
// go to GX as one strip: a primitive costs the host of an emulator far more than a vertex does, and a frame of Tekken 5
// has three cuts for every strip. Where triangles are left out the strip goes on through triangles without area: the
// last vertex before the gap again, and when the next drawn triangle does not start at that vertex, its first vertex
// twice (a, a, p, p, q, r: only p q r has area). Nothing is culled by its winding here, so the order of what follows
// does not matter.
void emit_strip(const std::uint32_t *words, std::uint32_t each, const std::uint8_t *cut, std::uint32_t n) {
    static const bool split = std::getenv("PS2_GX_SPLIT_STRIPS") != nullptr;  // (to compare: a strip for every run)
    if (split) {
        const auto emit_run = [&](std::uint32_t a, std::uint32_t b) {
            if (b - a < 3) return;
            ++g_stats.strips;
            g_stats.vertices += b - a;
            wl_gx_direct_primitive_begin(WL_GX_DIRECT_TRIANGLE_STRIP, b - a);
#if defined(__wii__)
            wl_gx_direct_vertex_words(words + a * each, (b - a) * each);
#else
            for (std::uint32_t v = a; v < b; ++v) wl_gx_direct_vertex_words(words + v * each, each);
#endif
            wl_gx_direct_primitive_end();
        };
        std::uint32_t start = 0;
        for (std::uint32_t i = 2; i < n; ++i) {
            if (!cut[i]) continue;
            emit_run(start, i);
            start = i - 1;
        }
        emit_run(start, n);
        return;
    }
    std::uint32_t first = 2;  // the first triangle that is drawn ends at this vertex
    while (first < n && cut[first]) ++first;
    if (first >= n) return;
    std::uint32_t end = n;
    while (cut[end - 1]) --end;
    // the pieces of the vertex array that make the strip, one after the other
    static std::uint16_t pieces[2050 * 2][2];
    std::uint32_t count = 0, np = 0, from = first - 2;
    const auto piece = [&](std::uint32_t a, std::uint32_t b) __attribute__((always_inline)) {
        pieces[np][0] = static_cast<std::uint16_t>(a);
        pieces[np][1] = static_cast<std::uint16_t>(b);
        ++np;
        count += b - a;
    };
    for (std::uint32_t i = first + 1; i < end; ++i) {
        if (!cut[i]) continue;
        std::uint32_t next = i + 1;  // the next triangle that is drawn ends there (one is: `end` says so)
        while (cut[next]) ++next;
        piece(from, i);
        if (next - 2 > i - 1) piece(i - 1, i);  // (otherwise the next piece starts with it)
        from = next - 2;
        if (from > i - 1) piece(from, from + 1);
        i = next;
    }
    piece(from, end);
    ++g_stats.strips;
    g_stats.vertices += count;
    // as a display list: a no-operation byte, the strip's opcode and its count (so the vertices lie on words), the
    // vertices as the FIFO would get them, and zeros (no operations) up to the next 32 bytes
    const std::uint32_t bytes = (4u + count * each * 4u + 31u) & ~31u;
    if (std::uint8_t *const at = list_room(bytes)) {
        std::uint8_t *to = at + 4;
        at[0] = 0;
        at[1] = static_cast<std::uint8_t>(wl_gx_list_opcode[WL_GX_DIRECT_TRIANGLE_STRIP] | WL_GX_LIST_FORMAT);
        at[2] = static_cast<std::uint8_t>(count >> 8);
        at[3] = static_cast<std::uint8_t>(count);
        for (std::uint32_t k = 0; k < np; ++k) {
            const std::uint32_t *from = words + pieces[k][0] * each;
            const std::uint32_t nw = (pieces[k][1] - pieces[k][0]) * each;
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
            std::memcpy(to, from, nw * 4u);
            to += nw * 4u;
#else
            for (std::uint32_t i = 0; i < nw; ++i, to += 4) {
                to[0] = static_cast<std::uint8_t>(from[i] >> 24);
                to[1] = static_cast<std::uint8_t>(from[i] >> 16);
                to[2] = static_cast<std::uint8_t>(from[i] >> 8);
                to[3] = static_cast<std::uint8_t>(from[i]);
            }
#endif
        }
        std::memset(to, 0, static_cast<std::size_t>(at + bytes - to));
        wl_gpu_buffer_commit_nosync(at, bytes);
        const WlGxDirectList list = {at, bytes, 1, count, wl_gx_direct_list_shape()};
        if (wl_gx_direct_list_call(&list)) {
            g_lists.used += bytes;
            return;
        }
    }
    wl_gx_direct_primitive_begin(WL_GX_DIRECT_TRIANGLE_STRIP, count);
    for (std::uint32_t k = 0; k < np; ++k) {
#if defined(__wii__)
        wl_gx_direct_vertex_words(words + pieces[k][0] * each, (pieces[k][1] - pieces[k][0]) * each);
#else
        for (std::uint32_t v = pieces[k][0]; v < pieces[k][1]; ++v) wl_gx_direct_vertex_words(words + v * each, each);
#endif
    }
    wl_gx_direct_primitive_end();
}

// A strip written a vertex at a time into a display list (gs.hpp, StripWriter): room for the most its vertices can
// become (a gap of triangles that are not drawn puts at most two more vertices than it leaves out), and at the end the
// list's first word (a no-operation byte, the strip's opcode, the count), the padding and the call.
gs::StripWriter g_writer;
std::uint8_t *g_writer_list = nullptr;

// (where a strip is written when the lists' room is full: it goes through the FIFO then)
alignas(32) std::uint8_t g_writer_spare[32u + (256u * 2u + 8u) * 10u * 4u];

gs::StripWriter *writer_begin(std::uint32_t each, std::uint32_t count, bool always = false) {
    static const bool off = std::getenv("PS2_GX_NO_WRITER") != nullptr;  // (to compare: every strip through emit_strip)
    if ((off && !always) || g_writer_list) return nullptr;
    std::uint8_t *at = off ? nullptr : list_room((4u + (count * 2u + 8u) * each * 4u + 31u) & ~31u);
    if (!at) {
        if (!always || count > 256u || each > 10u) return nullptr;
        at = g_writer_spare;
    }
    g_writer = gs::StripWriter{};
    g_writer.each = each;
    g_writer.out = reinterpret_cast<std::uint32_t *>(at + 4);
    g_writer.lead = static_cast<std::uint32_t>(wl_gx_list_opcode[WL_GX_DIRECT_TRIANGLE_STRIP] | WL_GX_LIST_FORMAT) << 16;
    g_writer_list = at;
    return &g_writer;
}

// `keep`: the list goes into memory of its own, where it stays (gs.hpp, StripKept).
void writer_end(gs::StripKept *keep = nullptr) {
    std::uint8_t *at = g_writer_list;
    g_writer_list = nullptr;
    if (keep) *keep = gs::StripKept{};
    if (!at || !g_writer.any) return;
    std::uint32_t *first = reinterpret_cast<std::uint32_t *>(at + 4);
    const std::uint32_t words = static_cast<std::uint32_t>(g_writer.out - first), count = words / g_writer.each;
    const std::uint32_t bytes = (4u + words * 4u + 31u) & ~31u;
    ++g_stats.strips;
    g_stats.vertices += count;
    const bool room = at != g_writer_spare;
    if (keep && count <= 65535u && wl_gx_direct_list_shape() != 0) {
        void *room = g_kept_alloc ? g_kept_alloc(bytes) : nullptr;
        if (!room) room = alloc32_try(bytes);
        if (std::uint8_t *const own = static_cast<std::uint8_t *>(room)) {
            std::memcpy(own + 4, first, words * 4u);
            at = own;
            first = reinterpret_cast<std::uint32_t *>(at + 4);
            keep->at = own;
            keep->bytes = bytes;
            keep->count = count;
            keep->shape = wl_gx_direct_list_shape();
        }
    }
    const bool kept = keep && keep->at;
    const WlGxDirectList list = {at, bytes, 1, count, wl_gx_direct_list_shape()};
    if (list.shape == 0 || count > 65535u || (!room && !kept)) {  // (no list can be called now: the vertices through the FIFO)
        wl_gx_direct_primitive_begin(WL_GX_DIRECT_TRIANGLE_STRIP, count);
#if defined(__wii__)
        wl_gx_direct_vertex_words(first, words);
#else
        for (std::uint32_t v = 0; v < count; ++v) wl_gx_direct_vertex_words(first + v * g_writer.each, g_writer.each);
#endif
        wl_gx_direct_primitive_end();
        return;
    }
    at[0] = 0;
    at[1] = static_cast<std::uint8_t>(wl_gx_list_opcode[WL_GX_DIRECT_TRIANGLE_STRIP] | WL_GX_LIST_FORMAT);
    at[2] = static_cast<std::uint8_t>(count >> 8);
    at[3] = static_cast<std::uint8_t>(count);
#if __BYTE_ORDER__ != __ORDER_BIG_ENDIAN__
    for (std::uint32_t i = 0; i < words; ++i) first[i] = __builtin_bswap32(first[i]);  // (a list's words are the console's)
#endif
    std::memset(first + words, 0, bytes - 4u - words * 4u);
    wl_gpu_buffer_commit_nosync(at, bytes);
    if (wl_gx_direct_list_call(&list)) {
        if (!kept) g_lists.used += bytes;
        return;
    }
    if (kept) {  // (not as a list after all: nothing is kept)
        free32(keep->at);
        *keep = gs::StripKept{};
    }
#if __BYTE_ORDER__ != __ORDER_BIG_ENDIAN__
    for (std::uint32_t i = 0; i < words; ++i) first[i] = __builtin_bswap32(first[i]);
#endif
    wl_gx_direct_primitive_begin(WL_GX_DIRECT_TRIANGLE_STRIP, count);
#if defined(__wii__)
    wl_gx_direct_vertex_words(first, words);
#else
    for (std::uint32_t v = 0; v < count; ++v) wl_gx_direct_vertex_words(first + v * g_writer.each, g_writer.each);
#endif
    wl_gx_direct_primitive_end();
}

#if defined(__wii__)
// An integer of a vertex made a number without the way from an integer register to a float one, which is a store of
// four bytes read back as eight (an emulator's host waits out such a load: 9 ns each in Dolphin, three a vertex). A
// quantized load reads a 16-bit integer straight into a float register: GQR 2 as it is, GQR 3 divided by 16.
[[gnu::noinline]] void quantize_16() {
    __asm__ volatile("mtspr 914,%0" : : "r"(0x00050005u));
    __asm__ volatile("mtspr 915,%0" : : "r"(0x04050405u));
}
[[gnu::always_inline]] inline double u16_number(const void *p) {
    double f;
    __asm__("psq_l %0,0(%1),1,2" : "=f"(f) : "b"(p));
    return f;
}
[[gnu::always_inline]] inline double u16_sixteenths(const void *p) {
    double f;
    __asm__("psq_l %0,0(%1),1,3" : "=f"(f) : "b"(p));
    return f;
}
const float kSixteenths[16] = {0.0f, 0.0625f, 0.125f, 0.1875f, 0.25f, 0.3125f, 0.375f, 0.4375f, 0.5f, 0.5625f, 0.625f, 0.6875f, 0.75f, 0.8125f, 0.875f, 0.9375f};
#endif

// A run of a Gouraud-shaded triangle strip's vertices as the GIF brings them in PACKED form: ST, RGBAQ and XYZF2, three
// quadwords a vertex. `have` vertices of the strip came before (0 to 2: `before` holds the last ones). The vertices go
// to GX as triangle strips, cut where a vertex says its triangle is not drawn (ADC). False: not a case for this path.
bool strip_packed(const State &s, const std::uint8_t *data, std::uint32_t count, const Vertex *before, std::uint32_t have, bool vu_words) {
    const std::uint64_t prim = attributes(s);
    if ((prim & 7u) != 4 || !((prim >> 3) & 1u) || ((prim >> 8) & 1u) || count + have > 2048) return false;
    flush_batch();
    Batch &b = g_batch;
    if (b.generation != g_setup_generation || !b.have) {
        capture(s, prim, b.setup);
        b.have = true;
        b.generation = g_setup_generation;
    }
    Binding tex;
    if (!prepare(b.setup, WL_GX_DIRECT_TRIANGLE_STRIP, tex)) return true;  // (nothing to draw, but taken)
    const Context &c = b.setup.ctx;
    const float ofx = static_cast<float>(static_cast<std::uint32_t>(c.xyoffset) & 0xFFFFu) * (1.0f / 16.0f) - 0.5f;
    const float ofy = static_cast<float>(static_cast<std::uint32_t>(c.xyoffset >> 32) & 0xFFFFu) * (1.0f / 16.0f) - 0.5f;
    const std::uint32_t zpsm = static_cast<std::uint32_t>(c.zbuf >> 24) & 0xFu;
    const float zscale = (zpsm == 2 || zpsm == 10) ? 256.0f / 16777215.0f : 1.0f / 16777215.0f;
    const bool textured = tex.textured;
    const std::uint32_t each = textured ? 7u : 4u;
    static std::uint32_t words[2050 * 7];
    static std::uint8_t cut[2050];  // 1: this vertex's triangle is not drawn
    std::uint32_t *w = words;
    std::uint32_t n = 0;
    // (into a display list as they are made; without room for one, into `words` and through emit_strip)
    gs::StripWriter *const writer = writer_begin(each, count + have);
    const auto next = [&](bool not_drawn) __attribute__((always_inline)) {
        if (writer) {
            w = writer->where(not_drawn);
        } else {
            w = words + n * each;
            cut[n] = not_drawn ? 1 : 0;
        }
        ++n;
    };
    const auto put_float = [](std::uint32_t *at, float f) __attribute__((always_inline)) { *reinterpret_cast<VuFloat *>(at) = f; };
    for (std::uint32_t i = 0; i < have; ++i) {
        const Vertex &v = before[i];
        next(true);
        put_float(w, static_cast<float>(v.x) * (1.0f / 16.0f) - ofx);
        put_float(w + 1, static_cast<float>(v.y) * (1.0f / 16.0f) - ofy);
        put_float(w + 2, static_cast<float>(zpsm == 0 ? v.z >> 8 : v.z) * zscale);
        if (textured) {
            put_float(w + 3, v.s * tex.su);
            put_float(w + 4, v.t * tex.sv);
            put_float(w + 5, v.q);
        }
        w[each - 1] = (static_cast<std::uint32_t>(v.r) << 24) | (static_cast<std::uint32_t>(v.g) << 16) | (static_cast<std::uint32_t>(v.b) << 8) | alpha2(v.a);
    }
    // a vertex: twelve words (S, T, Q, -, R, G, B, A, X, Y, Z and F with the no-draw bit), in the host's order when they
    // lie in VU1's own memory (then S, T and Q are floats as they are)
    const auto vertex = [&](const auto *v) __attribute__((always_inline)) {
        next((v[11] >> 15) & 1u);
        put_float(w, static_cast<float>(v[8] & 0xFFFFu) * (1.0f / 16.0f) - ofx);
        put_float(w + 1, static_cast<float>(v[9] & 0xFFFFu) * (1.0f / 16.0f) - ofy);
        put_float(w + 2, static_cast<float>((v[10] >> 4) & 0xFFFFFFu) * zscale);
        if (textured) {
            const auto *st = reinterpret_cast<const VuFloat *>(v);  // (S and T are floats as they lie)
            put_float(w + 3, st[0] * tex.su);
            put_float(w + 4, st[1] * tex.sv);
            w[5] = v[2];
        }
        w[each - 1] = (v[4] << 24) | ((v[5] & 0xFFu) << 16) | ((v[6] & 0xFFu) << 8) | alpha2(v[7] & 0xFFu);
    };
    if (vu_words) {
        // (read where they lie, a quadword-aligned place in VU1's memory: a memcpy of 48 bytes is a call on the Wii,
        // once for every vertex of the game)
        typedef std::uint32_t __attribute__((__may_alias__)) Word;
#if defined(__wii__)
        // (the same numbers, worked out in double precision from quantized loads: X and Y are the low halves of their
        // words, Z the 24 bits above the lowest four of its word)
        quantize_16();
        const double dofx = ofx, dofy = ofy, dz = zscale, dsu = tex.su, dsv = tex.sv;
        for (std::uint32_t i = 0; i < count; ++i, data += 48) {
            const Word *const v = reinterpret_cast<const Word *>(data);
            if (v[10] >> 28) [[unlikely]] {
                vertex(v);
                continue;
            }
            next((v[11] >> 15) & 1u);
            put_float(w, static_cast<float>(u16_sixteenths(data + 34) - dofx));
            put_float(w + 1, static_cast<float>(u16_sixteenths(data + 38) - dofy));
            const double z = u16_number(data + 40) * 4096.0 + u16_sixteenths(data + 42) - kSixteenths[data[43] & 15u];
            put_float(w + 2, static_cast<float>(z * dz));
            if (textured) {
                const auto *st = reinterpret_cast<const VuFloat *>(data);
                put_float(w + 3, static_cast<float>(st[0] * dsu));
                put_float(w + 4, static_cast<float>(st[1] * dsv));
                w[5] = v[2];
            }
            w[each - 1] = (v[4] << 24) | ((v[5] & 0xFFu) << 16) | ((v[6] & 0xFFu) << 8) | alpha2(v[7] & 0xFFu);
        }
#else
        for (std::uint32_t i = 0; i < count; ++i, data += 48) vertex(reinterpret_cast<const Word *>(data));
#endif
    } else {
        for (std::uint32_t i = 0; i < count; ++i, data += 48) {
            std::uint32_t v[12];
            for (int k = 0; k < 12; ++k) v[k] = load<std::uint32_t>(data + k * 4);
            vertex(v);
        }
    }
    if (writer) writer_end();
    else emit_strip(words, each, cut, n);
    return true;
}

// ---- strips from programs written by hand (gs.hpp, StripSpace) -----------------------------------------------------------

std::uint32_t g_strip_each = 0;  // words a vertex of the strip that is open
bool g_strip_transformed = false;  // the open strip goes through the transform unit

bool strip_open(const State &s, StripSpace &space, bool env) {
    g_called_shape = 0;
    const int kind = WL_GX_DIRECT_TRIANGLE_STRIP | (env ? kEnvKind : 0);
    const std::uint64_t prim = attributes(s);
    if ((prim & 7u) != 4 || !((prim >> 3) & 1u) || ((prim >> 8) & 1u)) return false;
    flush_batch();
    Batch &b = g_batch;
    // (a strip opened on the set-up of the strip before, with GX still made ready for it: the same space, and nothing
    // to compare or to make ready. g_prepares counts the times prepare() made GX ready anew.)
    static struct Opened {
        std::uint32_t generation = 0, prepares = 0;
        StripSpace space;
        bool valid = false;
    } opened;
    if (opened.valid && b.have && b.generation == g_setup_generation && opened.generation == g_setup_generation && opened.prepares == g_prepares && g_applied.valid &&
        g_prepared_kind == kind) {
        space = opened.space;
        g_strip_transformed = false;
        g_strip_each = space.textured ? 7u : 4u;
        return true;
    }
    if (b.generation != g_setup_generation || !b.have) {
        capture(s, prim, b.setup);
        b.have = true;
        b.generation = g_setup_generation;
    }
    Binding tex;
    space.draw = prepare(b.setup, kind, tex, true);
    g_strip_transformed = false;
    const Context &c = b.setup.ctx;
    space.ofx = static_cast<float>(static_cast<std::uint32_t>(c.xyoffset) & 0xFFFFu) * (1.0f / 16.0f) - 0.5f;
    space.ofy = static_cast<float>(static_cast<std::uint32_t>(c.xyoffset >> 32) & 0xFFFFu) * (1.0f / 16.0f) - 0.5f;
    const std::uint32_t zpsm = static_cast<std::uint32_t>(c.zbuf >> 24) & 0xFu;
    space.zscale = (zpsm == 2 || zpsm == 10) ? 256.0f / 16777215.0f : 1.0f / 16777215.0f;
    space.textured = tex.textured;
    space.su = tex.su;
    space.sv = tex.sv;
    g_strip_each = tex.textured ? 7u : 4u;
    opened.valid = space.draw;
    opened.generation = g_setup_generation;
    opened.prepares = g_prepares;
    opened.space = space;
    return true;
}

// The open strip's vertices through GX's transform unit (gs.hpp, StripTransform). GX's eye space is made the GS's
// clip space: its x and y are X w and Y w, its z is -w, and the projection (a perspective one: x' = p0 x + p1 z,
// y' = p2 y + p3 z, z' = p4 z + p5, w' = -z) gives the pixels and the depth set_projection() gives vertices that come
// transformed: X and Y less the offsets on the 640 by 480 of the EFB, the depth (za + zb / w) zscale. The depth is the
// game's when its row of Z is its row of w times a number and a constant, which a perspective matrix's is: the number
// is the one that fits the row best (Tekken 5 writes its rows with few digits: the depth is right to a few units).
// What GX holds of all this from the strip before is not sent again: a model's parts come one after the other with
// one matrix and one set of lights.
struct Sent {
    gs::StripTransform t;
    float ofx, ofy, zscale;
    bool textured;
} g_sent;
float g_scrolled[2] = {0.0f, 0.0f};
// Which of GX's two ways of culling leaves out what turns clockwise on the GS's screen.
const WlGxCull kCullClockwise = WL_GX_CULL_FRONT;
const float kBehind = [] { const char *e = std::getenv("PS2_GX_BEHIND"); return e ? static_cast<float>(std::atof(e)) : 8.0f; }();

bool strip_transform(const gs::StripTransform &t, const gs::StripSpace &space) {
    const ps2::phase::Scope phase_scope(ps2::phase::kTransform);
    static const bool off = std::getenv("PS2_GX_NO_TRANSFORM") != nullptr;
    if (off) return false;
    g_called_shape = 0;
    ps2::spans::Laps lap;
    Sent &was = g_sent;
    const bool mode = g_mode;
    g_mode = true;
    g_strip_transformed = true;
    const bool env = t.env && t.lit && space.textured;
    const bool tinted = t.lit && t.tinted;
    g_strip_each = (t.indexed ? 1u : 3u + (t.lit ? 3u : 1u)) + (tinted ? 1u : 0u) + (space.textured && !env ? 2u : 0u);
    ++g_stats.transformed;
    // (the lights of a strip that is not lit do not count: `was` keeps those GX holds)
    const bool rows = same_words(was.t.x, t.x) && same_words(was.t.y, t.y) && same_words(was.t.z, t.z) && same_words(was.t.w, t.w);
    const bool lights = !t.lit || (g_lights_sent && same_words(was.t.light, t.light) && same_words(was.t.colour, t.colour) && same_words(was.t.ambient, t.ambient));
    // (what the texture coordinate's matrix holds, g_scrolled: a strip without a texture leaves it)
    const bool scroll = !space.textured || env || same_words(g_scrolled, t.scroll);
    const bool was_env = was.t.env != 0;
    const bool env_same = was_env == env && (!env || same_words(was.t.env_rows, t.env_rows));
    const bool scaled = t.lit ? tinted : t.scaled != 0;
    const bool palette = t.palette && t.indexed && t.lit;
    if (mode && rows && lights && scroll && env_same && was.t.alpha == t.alpha && was.t.lit == t.lit && was.t.cull == t.cull && was.t.indexed == t.indexed &&
        (was.t.scaled != 0) == scaled && (was.t.tinted != 0) == tinted && (was.t.palette != 0) == palette &&
        was.textured == space.textured && was.ofx == space.ofx && was.ofy == space.ofy && was.zscale == space.zscale)
        return true;
    ++g_stats.transforms;
    lap(0xD001u);
    const bool laid = !mode || was.t.lit != t.lit || was.t.indexed != t.indexed || was.textured != space.textured || was_env != env || (was.t.scaled != 0) != scaled ||
                      (was.t.tinted != 0) != tinted || (was.t.palette != 0) != palette;
    if (laid) {
        WlGxDirectLayout layout;
        std::memset(&layout, 0, sizeof layout);
        layout.colors = 1;
        if (tinted) {
            layout.lit = 1u;              // (COLOR0 from the lights times the vertex's colour; the alpha the vertex's)
            layout.lit_vertex = 1u;
        } else if (t.lit) {
            layout.lit = 1u;              // (COLOR0 from the lights; its alpha, not lit, from the register)
            layout.colors_register = 1u;
        }
        if (t.indexed) layout.indexed = static_cast<std::uint16_t>((1u << WL_GX_DIRECT_ARRAY_POSITION) | (1u << (t.lit ? WL_GX_DIRECT_ARRAY_NORMAL : WL_GX_DIRECT_ARRAY_COLOR0)));
        // (skingx: each vertex its matrix's byte first, and the int16 arrays' second format: strip_keep_palette)
        if (palette) layout.matrix_index = 1u, layout.quantized = 1u;
        if (env) layout.texcoords_generated = 1u;
        else if (space.textured) layout.texcoords = 1u;
        if (scaled) layout.alpha_scaled = 1u;
        wl_gx_direct_layout(&layout);
    }
    // (the texture's coordinates moved: a matrix of the coordinate's own; a layout set anew has none)
    if (laid) g_scrolled[0] = g_scrolled[1] = 0.0f;
    // (an environment map: the coordinates from the normal)
    if (env && (laid || !env_same)) wl_gx_direct_texgen(0, WL_GX_DIRECT_TG_NORMAL, t.env_rows);
    if (space.textured && !env && !same_words(g_scrolled, t.scroll)) {
        if (t.scroll[0] != 0.0f || t.scroll[1] != 0.0f) {
            const float m[2][4] = {{1.0f, 0.0f, 0.0f, t.scroll[0]}, {0.0f, 1.0f, 0.0f, t.scroll[1]}};
            wl_gx_direct_texgen(0, WL_GX_DIRECT_TG_INPUT0, m);
        } else {
            wl_gx_direct_texgen(0, WL_GX_DIRECT_TG_INPUT0, nullptr);
        }
        copy_words(g_scrolled, t.scroll);
    }
    lap(0xD002u);
    if (!mode || was.t.cull != t.cull) wl_gx_direct_cull(t.cull ? kCullClockwise : WL_GX_CULL_NONE);
    // (W the same for every vertex, a flat view: GX's orthographic projection, its eye space the GS's X, Y and Z)
    const bool flat = !palette && t.w[0] == 0.0f && t.w[1] == 0.0f && t.w[2] == 0.0f && t.w[3] > 0.0f;
    if (flat && (!mode || !same_words(was.t.w, t.w) || was.ofx != space.ofx || was.ofy != space.ofy || was.zscale != space.zscale)) {
        float p[4][4];
        std::memset(p, 0, sizeof p);
        p[0][0] = 2.0f / static_cast<float>(kEfbW);
        p[0][3] = -1.0f - 2.0f * space.ofx / static_cast<float>(kEfbW);
        p[1][1] = -2.0f / static_cast<float>(kEfbH);
        p[1][3] = 1.0f + 2.0f * space.ofy / static_cast<float>(kEfbH);
        p[2][2] = space.zscale;
        p[2][3] = -1.0f - kBehind * space.zscale;
        p[3][3] = 1.0f;
        wl_gx_direct_projection(const_cast<const float (*)[4]>(p), true);
    } else if (!flat && (!mode || !same_words(was.t.z, t.z) || !same_words(was.t.w, t.w) || was.ofx != space.ofx || was.ofy != space.ofy ||
        was.zscale != space.zscale)) {
        const float ww = t.w[0] * t.w[0] + t.w[1] * t.w[1] + t.w[2] * t.w[2];
        const float za = ww > 0.0f ? (t.z[0] * t.w[0] + t.z[1] * t.w[1] + t.z[2] * t.w[2]) / ww : 0.0f;
        const float zb = t.z[3] - za * t.w[3];
        float p[4][4];
        std::memset(p, 0, sizeof p);
        p[0][0] = 2.0f / static_cast<float>(kEfbW);
        p[0][2] = 1.0f + 2.0f * space.ofx / static_cast<float>(kEfbW);
        p[1][1] = -2.0f / static_cast<float>(kEfbH);
        p[1][2] = -1.0f - 2.0f * space.ofy / static_cast<float>(kEfbH);
        // (a little further away than the program's own depth: a pass over the same triangles whose vertices the
        // processor moved must still pass the depth test against these)
        p[2][2] = 1.0f - (za - kBehind) * space.zscale;
        p[2][3] = zb * space.zscale;
        p[3][2] = -1.0f;
        wl_gx_direct_projection(const_cast<const float (*)[4]>(p), false);
    }
    lap(0xD003u);
    if (!mode || !same_words(was.t.x, t.x) || !same_words(was.t.y, t.y) || !same_words(was.t.w, t.w) || (flat && !same_words(was.t.z, t.z))) {
        palette_forget();  // (the palette's matrices are bones times these rows)
        float m[3][4];
        for (int i = 0; i < 4; ++i) {
            m[0][i] = t.x[i];
            m[1][i] = t.y[i];
            m[2][i] = -t.w[i];
            if (flat) m[0][i] = t.x[i] / t.w[3], m[1][i] = t.y[i] / t.w[3], m[2][i] = t.z[i] / t.w[3];
        }
        wl_gx_direct_position_matrix(const_cast<const float (*)[4]>(m));
    }
    lap(0xD004u);
    if (t.lit) {
        if (!lights) {
            WlGxDirectLighting l;
            std::memset(&l, 0, sizeof l);
            l.normal_matrix[0][0] = l.normal_matrix[1][1] = l.normal_matrix[2][2] = 1.0f;
            const ps2wii::GxLights held = ps2wii::gx_lights(t);
            for (int i = 0; i < held.count; ++i) {
                float *const direction = i == 0 ? l.direction[0] : l.extra_direction[i - 1];
                std::uint8_t *const colour = i == 0 ? l.color[0] : l.extra_color[i - 1];
                for (int k = 0; k < 3; ++k) direction[k] = held.direction[i][k], colour[k] = held.colour[i][k];
                colour[3] = 0xFF;
            }
            for (int k = 0; k < 3; ++k) l.ambient[0][k] = held.ambient[k];
            l.ambient[0][3] = 0xFF;
            l.extra[0] = static_cast<std::uint8_t>((1u << (held.count - 1)) - 1u);
            l.clamped = 1u;
            wl_gx_direct_lighting(&l);
            g_lights_sent = true;
            wl_gx_direct_material(0, 0xFFFFFF00u | (t.alpha & 0xFFu));
        } else if (!mode || !was.t.lit || was.t.alpha != t.alpha) {
            wl_gx_direct_material(0, 0xFFFFFF00u | (t.alpha & 0xFFu));
        }
    }
    // (the number the vertices' alpha is multiplied by, after the lighting, which sets the same register: the direct
    // layer keeps what it sent)
    if (scaled) wl_gx_direct_alpha_scale(0, static_cast<std::uint8_t>(t.alpha > 255u ? 255u : t.alpha));
    lap(0xD005u);
    // (the lights GX holds stay those of the last lit strip)
    copy_words(was.t.x, t.x);
    copy_words(was.t.y, t.y);
    copy_words(was.t.z, t.z);
    copy_words(was.t.w, t.w);
    if (t.lit) {
        copy_words(was.t.light, t.light);
        copy_words(was.t.colour, t.colour);
        copy_words(was.t.ambient, t.ambient);
    }
    was.t.alpha = t.alpha;
    was.t.lit = t.lit;
    was.t.cull = t.cull;
    was.t.indexed = t.indexed;
    was.t.scaled = scaled ? 1u : 0u;
    was.t.tinted = tinted ? 1u : 0u;
    was.t.palette = palette ? 1u : 0u;
    was.t.env = env ? 1u : 0u;
    if (env) copy_words(was.t.env_rows, t.env_rows);
    was.ofx = space.ofx;
    was.ofy = space.ofy;
    was.zscale = space.zscale;
    was.textured = space.textured;
    return true;
}

void strip_send(const std::uint32_t *words, const std::uint8_t *cut, std::uint32_t count) {
    g_called_shape = 0;
    if ((g_mode || g_plain_due) && !g_strip_transformed) plain_mode();
    emit_strip(words, g_strip_each, cut, count);
}
gs::StripWriter *strip_begin(std::uint32_t count) {
    g_called_shape = 0;
    if ((g_mode || g_plain_due) && !g_strip_transformed) plain_mode();
    return writer_begin(g_strip_each, count, g_strip_transformed);
}
void strip_end() { writer_end(); }
// The runs as the list's primitives: each begins with a no-operation byte, the opcode and the count, a word as writer_end makes it,
// so that every vertex stays on a word.
void strip_end_runs(const std::uint32_t *end, std::uint32_t runs, std::uint32_t vertices) {
    std::uint8_t *const at = g_writer_list;
    g_writer_list = nullptr;
    if (!at || !runs) return;
    std::uint32_t *const first = reinterpret_cast<std::uint32_t *>(at);
    const std::uint32_t words = static_cast<std::uint32_t>(end - first), bytes = (words * 4u + 31u) & ~31u;
    g_stats.strips += runs;
    g_stats.vertices += vertices;
    const WlGxDirectList list = {at, bytes, runs, vertices, wl_gx_direct_list_shape()};
    if (list.shape != 0 && at != g_writer_spare) {
#if __BYTE_ORDER__ != __ORDER_BIG_ENDIAN__
        for (std::uint32_t i = 0; i < words; ++i) first[i] = __builtin_bswap32(first[i]);
#endif
        std::memset(first + words, 0, bytes - words * 4u);
        wl_gpu_buffer_commit_nosync(at, bytes);
        if (wl_gx_direct_list_call(&list)) {
            g_lists.used += bytes;
            return;
        }
#if __BYTE_ORDER__ != __ORDER_BIG_ENDIAN__
        for (std::uint32_t i = 0; i < words; ++i) first[i] = __builtin_bswap32(first[i]);
#endif
    }
    // (no list can be called now: the vertices through the FIFO)
    for (const std::uint32_t *run = first; run < end;) {
        const std::uint32_t count = *run++ & 0xFFFFu;
        wl_gx_direct_primitive_begin(WL_GX_DIRECT_TRIANGLE_STRIP, count);
#if defined(__wii__)
        wl_gx_direct_vertex_words(run, count * g_writer.each);
#else
        for (std::uint32_t v = 0; v < count; ++v) wl_gx_direct_vertex_words(run + v * g_writer.each, g_writer.each);
#endif
        wl_gx_direct_primitive_end();
        run += count * g_writer.each;
    }
}
// (PS2_GX_YUV=0: the 16-bit pictures the decoder converts, as before the TEV did it)
HostPictureFormat host_picture_format() {
    static const bool yuv = !std::getenv("PS2_GX_YUV") || std::strcmp(std::getenv("PS2_GX_YUV"), "0") != 0;
    return lean_images() ? (yuv ? kHostYuv : kHostRgb5a3) : kHostNone;
}
void host_picture(std::uint32_t base, std::uint32_t stride, std::uint32_t columns, std::uint32_t column_w, std::uint32_t height) {
    HostPicture *into = nullptr;
    for (HostPicture &p : g_host_pictures)
        if (p.base == base || (!into && !p.columns)) into = &p;
    if (!into) into = &*std::min_element(std::begin(g_host_pictures), std::end(g_host_pictures), [](const HostPicture &a, const HostPicture &b) { return a.frame < b.frame; });
    *into = {base, stride, columns, column_w, height, ps2::frame_count(), host_picture_format() == kHostYuv, ++g_host_generation};
}
void *strip_room(std::uint32_t bytes) {
    bytes = (bytes + 31u) & ~31u;
    std::uint8_t *const at = list_room(bytes);
    if (at) g_lists.used += bytes;
    return at;
}
void strip_arrays(const void *places, std::uint32_t stride, const void *colours, std::uint32_t count) {
    if (colours) {
        wl_gx_direct_array_words(WL_GX_DIRECT_ARRAY_POSITION, places, stride);
        wl_gx_direct_array_words(WL_GX_DIRECT_ARRAY_COLOR0, colours, 4);
        wl_gpu_buffer_commit_nosync(const_cast<void *>(colours), (count * 4u + 31u) & ~31u);
        wl_gpu_buffer_commit_nosync(const_cast<void *>(places), (count * stride + 31u) & ~31u);
        wl_gx_direct_arrays_changed();  // (GX's cache of vertices read by index: these are new)
        return;
    }
    // (places and normals, a lit strip's: the two arrays and the cache in one call)
    wl_gpu_buffer_commit_nosync(const_cast<void *>(places), (count * stride + 31u) & ~31u);
    if (normals_apart()) {
        if (std::uint8_t *const apart = static_cast<std::uint8_t *>(strip_room(count * 12u))) {
            const std::uint8_t *from = static_cast<const std::uint8_t *>(places) + 12;
            for (std::uint32_t v = 0; v < count; ++v, from += stride) std::memcpy(apart + v * 12u, from, 12);
            wl_gpu_buffer_commit_nosync(apart, (count * 12u + 31u) & ~31u);
            wl_gx_direct_array_words(WL_GX_DIRECT_ARRAY_POSITION, places, stride);
            wl_gx_direct_array_words(WL_GX_DIRECT_ARRAY_NORMAL, apart, 12);
            wl_gx_direct_arrays_changed();
            return;
        }
    }
    wl_gx_direct_arrays_pair(places, WL_GX_DIRECT_ARRAY_NORMAL, static_cast<const std::uint8_t *>(places) + 12, stride);
}
void strip_keep(gs::StripKept &kept) { writer_end(&kept); }
bool strip_again(const gs::StripKept &kept) {
    if (!kept.at || !g_mode || !g_strip_transformed) return false;
    const WlGxDirectList list = {kept.at, kept.bytes, 1, kept.count, kept.shape};
    // (a model's parts come one after the other under one state: after the first, a list is only its call)
    if (g_called_shape && g_called_shape == kept.shape && wl_gx_direct_list_call_again(&list)) {
    } else {
        if (!wl_gx_direct_list_call(&list)) return false;
        g_called_shape = kept.shape;
    }
    ++g_stats.strips;
    ++g_stats.kept;
    g_stats.vertices += kept.count;
    return true;
}
bool strip_part_again(const void *places, std::uint32_t stride, std::uint32_t count, const gs::StripKept &kept) {
    if (!kept.at || !g_mode || !g_strip_transformed) return false;
    // (a model's parts come one after the other under one state: after the first, a part is its arrays' two
    // addresses and its list's call)
    if (g_called_shape && g_called_shape == kept.shape && !normals_apart()) {
        const WlGxDirectList list = {kept.at, kept.bytes, 1, kept.count, kept.shape};
        if (wl_gx_direct_part_again(&list, places, WL_GX_DIRECT_ARRAY_NORMAL, static_cast<const std::uint8_t *>(places) + 12, stride, (count * stride + 31u) & ~31u)) {
            ++g_stats.strips;
            ++g_stats.kept;
            g_stats.vertices += kept.count;
            return true;
        }
    }
    ps2::spans::Laps lap;
    if (places) strip_arrays(places, stride, nullptr, count);
    lap(0xE001u);
    const bool drawn = gpu::strip_again(kept);
    lap(0xE002u);
    return drawn;
}
void strip_free(gs::StripKept &kept) {
    if (kept.at) free32(kept.at);  // (let go two frames' ends later: GX may still read it)
    kept = gs::StripKept{};
}

// ---- skingx: a skinned model's vertices that one bone moves, moved by GX's matrix palette (gs.hpp, strip_palette) ----
// (what the palette holds: g_palette_key)
bool strip_palette_holds(std::uint32_t k, std::uint64_t key) { return k < WL_GX_DIRECT_MATRICES && key != 0 && g_palette_key[k] == key; }
void strip_palette(const float (*bones)[3][4], const float (*normals)[3][3], std::uint32_t mask, const std::uint64_t *keys) {
    const gs::StripTransform &t = g_sent.t;
    float m0[3][4];
    for (int i = 0; i < 4; ++i) m0[0][i] = t.x[i], m0[1][i] = t.y[i], m0[2][i] = -t.w[i];
    for (std::uint32_t k = 1; k < WL_GX_DIRECT_MATRICES; ++k) {
        if (!(mask & (1u << k))) continue;
        const float(*const b)[4] = bones[k];
        float p[3][4];
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) p[r][c] = m0[r][0] * b[0][c] + m0[r][1] * b[1][c] + m0[r][2] * b[2][c];
            p[r][3] += m0[r][3];
        }
        wl_gx_direct_palette_matrix(k, const_cast<const float (*)[4]>(p), normals[k]);
        g_palette_key[k] = keys[k];
    }
}
// A palette list's vertex: its matrix's byte, its index twice (the position's and the normal's), its words after the
// first (big-endian, as GX reads a list), the vertices behind the list's first word as writer_end lays it out.
bool strip_keep_palette(const std::uint32_t *words, std::uint32_t each, std::uint32_t count, bool still, gs::StripKept &kept) {
    kept = gs::StripKept{};
    const std::uint64_t shape = wl_gx_direct_list_shape();
    if (!count || count > 65535u || !each || shape == 0) return false;
    const std::uint32_t vertex = 5u + (each - 1u) * 4u, bytes = (4u + count * vertex + 31u) & ~31u;
    void *room = g_kept_alloc ? g_kept_alloc(bytes) : nullptr;
    if (!room) room = alloc32_try(bytes);
    std::uint8_t *const at = static_cast<std::uint8_t *>(room);
    if (!at) return false;
    at[0] = 0;
    at[1] = static_cast<std::uint8_t>(wl_gx_list_opcode[WL_GX_DIRECT_TRIANGLE_STRIP] | (still ? WL_GX_LIST_FORMAT_QUANTIZED : WL_GX_LIST_FORMAT));
    at[2] = static_cast<std::uint8_t>(count >> 8);
    at[3] = static_cast<std::uint8_t>(count);
    std::uint8_t *to = at + 4;
    for (std::uint32_t v = 0; v < count; ++v, words += each) {
        const std::uint32_t first = words[0];
        to[0] = static_cast<std::uint8_t>(first >> 16);
        to[1] = to[3] = static_cast<std::uint8_t>(first >> 8);
        to[2] = to[4] = static_cast<std::uint8_t>(first);
        to += 5;
        for (std::uint32_t i = 1; i < each; ++i, to += 4) {
            to[0] = static_cast<std::uint8_t>(words[i] >> 24);
            to[1] = static_cast<std::uint8_t>(words[i] >> 16);
            to[2] = static_cast<std::uint8_t>(words[i] >> 8);
            to[3] = static_cast<std::uint8_t>(words[i]);
        }
    }
    std::memset(to, 0, static_cast<std::size_t>(at + bytes - to));
    wl_gpu_buffer_commit_nosync(at, bytes);
    kept.at = at;
    kept.bytes = bytes;
    kept.count = count;
    kept.shape = shape;
    return true;
}
bool strip_part_still(const void *records, const gs::StripKept &kept) {
    if (!kept.at || !g_mode || !g_strip_transformed) return false;
    // (the int16 arrays: a record of 16 bytes a vertex, the normal 8 bytes on; written back once, strip_commit, so
    // nothing to write back here. After the first part of a model, its arrays' addresses and the list's call alone.)
    const void *const normals = static_cast<const std::uint8_t *>(records) + 8;
    if (g_called_shape && g_called_shape == kept.shape) {
        const WlGxDirectList list = {kept.at, kept.bytes, 1, kept.count, kept.shape};
        if (wl_gx_direct_part_again(&list, records, WL_GX_DIRECT_ARRAY_NORMAL, normals, 16, 0)) {
            ++g_stats.strips;
            ++g_stats.kept;
            g_stats.vertices += kept.count;
            return true;
        }
    }
    wl_gx_direct_arrays_pair(records, WL_GX_DIRECT_ARRAY_NORMAL, normals, 16);
    return gpu::strip_again(kept);
}
void strip_commit(const void *at, std::uint32_t bytes) {
    // (whole lines of the cache: from the one it starts in to the one it ends in)
    const std::uintptr_t from = reinterpret_cast<std::uintptr_t>(at) & ~std::uintptr_t{31}, to = (reinterpret_cast<std::uintptr_t>(at) + bytes + 31u) & ~std::uintptr_t{31};
    wl_gpu_buffer_commit_nosync(reinterpret_cast<void *>(from), to - from);
}
void strip_free_later(void *block) { free32(block); }

void image_begin(const State &s) {
    Upload &u = g_upload;
    // (the buffer for an upload sent in pieces kept from one to the next: grown once to the largest, it needs no block
    // of that size again from a heap that in a fight on the console has none, all of it in pieces)
    std::vector<std::uint8_t> held = std::move(u.held);
    held.clear();
    u = Upload{};
    u.held = std::move(held);
    u.dbp = static_cast<std::uint32_t>(s.bitbltbuf >> 32) & 0x3FFFu;
    u.dbw = static_cast<std::uint32_t>(s.bitbltbuf >> 48) & 0x3Fu;
    u.psm = static_cast<std::uint32_t>(s.bitbltbuf >> 56) & 0x3Fu;
    u.x = static_cast<std::uint32_t>(s.trxpos >> 32) & 0x7FFu;
    u.y = static_cast<std::uint32_t>(s.trxpos >> 48) & 0x7FFu;
    u.w = static_cast<std::uint32_t>(s.trxreg) & 0xFFFu;
    u.h = static_cast<std::uint32_t>(s.trxreg >> 32) & 0xFFFu;
    u.need = (static_cast<std::size_t>(u.w) * u.h * psm_bits(u.psm) + 7) / 8;
    u.active = u.need != 0;
}

void image_data(const std::uint8_t *data, std::size_t bytes) {
    const Busy busy;
    Upload &u = g_upload;
    if (!u.active) return;
    flush_batch();  // what was drawn before it used the old pixels
    g_applied.valid = false;
    if (u.held.empty() && bytes >= u.need) {
        store_upload(data, u.need, true);
        u.active = false;
        return;
    }
    // (the whole upload's room at once: grown by doubling, a big picture's pieces took the old block and one twice its
    // size together, which on the console's short heap failed as Tekken 5's story picture came: std::bad_alloc. A heap
    // with no block that large left: room made as alloc32_try makes it, and the upload dropped if there is still none,
    // its texture left as it was, not the run)
    try {
        if (u.held.empty() && u.held.capacity() < u.need) {
            try {
                u.held.reserve(u.need);
            } catch (const std::bad_alloc &) {
                std::vector<std::uint8_t>().swap(u.held);
                if (void *const room = alloc32_try(u.need)) std::free(room);
                u.held.reserve(u.need);
            }
        }
        u.held.insert(u.held.end(), data, data + bytes);
    } catch (const std::bad_alloc &) {
        once("no memory for an upload sent in pieces: dropped", static_cast<std::uint32_t>(u.need >> 10), u.dbp);
        std::vector<std::uint8_t>().swap(u.held);
        u.active = false;
        return;
    }
    if (u.held.size() >= u.need) {
        store_upload(u.held.data(), u.need, false);
        u.active = false;
        u.held.clear();
    }
}

// gs.hpp, kHostUpload: a whole picture from where the game keeps it, to DBP. The same pixels that are there already
// (they came from the same place, with the same few words, and nothing was uploaded over them since: that empties
// a slot) are left as they are, and nothing that was made ready for drawing is undone; every sixty-fourth time,
// and whenever anything differs, the upload goes the usual way (store_upload: its keys, its images by content).
bool host_upload(std::uint32_t dbp, std::uint32_t dbw, std::uint32_t psm, std::uint32_t w, std::uint32_t h, const std::uint8_t *pixels, std::size_t bytes) {
    const std::size_t need = (static_cast<std::size_t>(w) * h * psm_bits(psm) + 7) / 8;
    if (!need || need > bytes) return false;
    Slot *const there = slot_at(dbp);
    // (a small one, a palette of sixteen colours: by all of its bytes, which the slot keeps)
    if (there && there->source == pixels && there->bytes == need && there->w == w && there->h == h && there->psm == psm && there->dbw == dbw &&
        (need >= 256 ? there->source_glance == glance_key(pixels, need) && (++there->source_same & 63u) != 0
                     : there->data.size() == need && std::memcmp(there->data.data(), pixels, need) == 0)) {
        there->stamp = ++g_clock;
        ++g_host_uploads[0];
        return true;
    }
    ++g_host_uploads[1];
    // (PS2_GX_HOST_WHY: what the pictures that go the usual way are, every four thousand of them)
    static const bool say_why = std::getenv("PS2_GX_HOST_WHY") != nullptr;
    if (say_why) {
        static std::uint32_t why[6], n = 0;
        ++why[need < 256 ? 3 : !there ? 0 : there->source != pixels ? (there->source ? 1 : 2) : (there->bytes != need || there->w != w || there->h != h || there->psm != psm || there->dbw != dbw) ? 4 : 5];
        if ((++n & 4095u) == 0) std::fprintf(stderr, "[gx] host uploads the usual way: %u no slot, %u another source, %u no source, %u small, %u another shape, %u glance or turn\n", why[0], why[1], why[2], why[3], why[4], why[5]);
    }
    const Busy busy;
    flush_batch();  // what was drawn before it used the old pixels
    g_applied.valid = false;
    Upload &u = g_upload;
    std::vector<std::uint8_t> held = std::move(u.held);
    held.clear();
    u = Upload{};
    u.held = std::move(held);
    u.dbp = dbp;
    u.dbw = dbw;
    u.psm = psm;
    u.w = w;
    u.h = h;
    u.need = need;
    store_upload(pixels, need, true);
    // (a picture kept whole as it came, by its key: not one made a tile of one colour, a host picture's column, or
    // dropped for want of memory)
    if (Slot *const now = slot_at(dbp); now && now->key && now->bytes == need && now->w == w && now->h == h && !now->host_w) {
        now->source = pixels;
        if (need >= 256) now->source_glance = glance_key(pixels, need);
        if (now != there) now->source_same = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(pixels) >> 12);  // (not every picture read whole in the same frame)
    }
    return true;
}

void local_copy(const State &s) {
    flush_batch();
    once("a copy inside GS memory", static_cast<std::uint32_t>(s.bitbltbuf), static_cast<std::uint32_t>(s.bitbltbuf >> 32));
}

void load_clut(std::uint64_t, std::uint64_t) {}

void flush() { flush_batch(); }
void texflush() {}
void wait_idle() { flush_batch(); }

void download(std::uint8_t *memory, std::uint32_t offset, std::uint32_t bytes) {
    (void)memory;
    (void)offset;
    (void)bytes;
    once("the game reading GS memory back");
}
bool download_async(std::uint8_t *, std::uint32_t, std::uint32_t, std::uint32_t) { return false; }
bool finish_download(std::uint32_t) { return true; }
// (the depth round trip, gpu.hpp: GX keeps no copy of the GS's memory to save and put back)
bool trip_supported() { return false; }
void trip_save(std::uint32_t, std::uint32_t, std::uint32_t) {}
bool trip_restore(std::uint32_t, std::uint32_t, std::uint32_t) { return false; }
void trip_read(std::uint32_t, std::uint32_t, std::uint8_t *) {}

void read_state(std::vector<std::uint32_t> &vram, std::uint32_t &scale, std::vector<std::uint32_t> &clut) {
    vram.assign(kMemorySize / 4, 0);
    scale = 1;
    clut.assign(512, 0);
}

void write_state(const std::vector<std::uint32_t> &, std::uint32_t, const std::vector<std::uint32_t> &) {
    // a state brings the GS's memory, which nothing here keeps: the textures come with the game's next uploads
    flush_batch();
    for (auto &[dbp, slot] : g_slots) free_slot(slot);
    g_slots.clear();
    std::memset(g_slot_at, 0, sizeof g_slot_at);
    while (evict_image()) {}
    for (Surface &s : g_surfaces) { std::free(s.copy); s = Surface{}; }
    ++g_surface_pages;
    for (Depth &d : g_depths) { std::free(d.copy); d = Depth{}; }
    g_efb = -1;
    g_efb_zbp = ~0u;
}

// The picture of the frame buffer at src, read back (the host's frame dumps).
// Options::draw_every: a game that draws into two buffers in turns and shows the one it has finished shows, after a
// frame that was not drawn, a buffer whose picture is two frames old or older. What is shown then is the last picture
// that was drawn: `src` when its buffer was drawn into in the frame that just ended, otherwise the one shown before.
DisplaySource g_shown;
bool g_shown_any = false;
const DisplaySource &newest_picture(const DisplaySource &src) {
    if (ps2::g_options.draw_every == 1) return src;
    for (const Surface &s : g_surfaces)
        if (s.fbp == src.fbp / 32 && s.drawn_frame + 1 >= ps2::frame_count()) {
            g_shown = src;
            g_shown_any = true;
            return src;
        }
    return g_shown_any ? g_shown : src;
}

bool display(const DisplaySource &asked, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) {
    const DisplaySource &src = newest_picture(asked);
    flush_batch();
    width = std::min(src.width, kEfbW);
    height = std::min(src.height, kEfbH);
    rgba.assign(static_cast<std::size_t>(width) * height, 0xFF000000u);
#if !defined(__wii__)
    const std::uint32_t fbp = src.fbp / 32;
    int at = -1;
    for (int i = 0; i < kSurfaces; ++i)
        if (g_surfaces[i].fbp == fbp) at = i;
    if (at < 0) return true;
    std::vector<std::uint8_t> pixels;
    const std::uint8_t *efb = nullptr;
    std::uint32_t stride = 0, limit_w = kEfbW, limit_h = kEfbH;
    if (at == g_efb) {
        efb = wl_gxsoft_efb();
        stride = WL_GXSOFT_EFB_WIDTH * 4;
    } else if (g_surfaces[at].copy_valid) {
        const Surface &s = g_surfaces[at];
        pixels.resize(static_cast<std::size_t>(s.cw) * s.ch * 4);
        wl_gxc_decode(s.copy_format == WL_GX_TEX_RGB565 ? WL_GXC_RGB565 : WL_GXC_RGBA8, s.copy, wl_gx_tex_bytes(static_cast<WlGxTexFormat>(s.copy_format), s.cw, s.ch), s.cw, s.ch, pixels.data());
        efb = pixels.data();
        stride = s.cw * 4;
        limit_w = s.cw;
        limit_h = s.ch;
    }
    if (!efb) return true;
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint32_t sy = std::min(src.dby + (src.halved ? y / 2 : y), limit_h - 1);
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::uint8_t *p = efb + static_cast<std::size_t>(sy) * stride + std::min(src.dbx + x, limit_w - 1) * 4;
            rgba[static_cast<std::size_t>(y) * width + x] = p[0] | (p[1] << 8) | (p[2] << 16) | 0xFF000000u;
        }
    }
#endif
    return true;
}

bool display_async(const DisplaySource &src, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) { return display(src, rgba, width, height); }

bool attach_surface(const SurfaceTarget &) { return true; }
void resize_surface(std::uint32_t, std::uint32_t) {}
bool has_surface() { return true; }

// The picture of the frame buffer at src goes to the TV: its rows (a field's are shown twice as high) in the middle of
// the screen.
bool present(const DisplaySource &src) {
    const Busy busy;
    const ps2::spans::Span span(ps2::spans::kPresent);
    if (stats_on() && ++g_stats.presents == 60) {
        print_stats(60);
        say_holdings();
        g_stats = Stats{};
    }
    flush_batch();
    // (a frame that was not drawn: the picture on the screen stays, nothing is sent to GX. What a shown frame waits
    // for, a free buffer of the display's, this one waits for by the clock: vblanks are due a sixtieth of a second
    // apart, and one that comes early waits, so that a host with time to spare does not run the game faster than
    // the console would. One that comes late does not wait, and the next ones may make up for it.)
    static std::uint64_t due_us = 0;
    {
        const std::uint64_t now = wl_platform_time_us();
        if (due_us == 0 || now > due_us + 200000u) due_us = now;
        due_us += 16683u;
        // (Options::draw_every 0: how late this frame is decides whether the next one is drawn)
        ps2::frame_late(now > due_us ? static_cast<std::uint32_t>(now - due_us) : 0u);
        if (&newest_picture(src) != &src) {
            if (now < due_us) wl_platform_thread_sleep_us(static_cast<std::uint32_t>(due_us - now));
            return true;
        }
    }
    begin_frame();
    {
        // (which surface the EFB held as the frame was shown, and the display's shape, when they change: the console's
        // picture had a half-height strip of the game's glow buffer over its top rows that Dolphin's does not)
        static std::uint32_t said[6] = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u};
        static std::uint32_t times = 0;
        const std::uint32_t now[6] = {g_efb >= 0 ? g_surfaces[g_efb].fbp : 0xFFFu, src.fbp / 32, src.width, src.height, src.dby, src.halved ? 1u : 0u};
        if (std::memcmp(now, said, sizeof now) != 0 && times < 40) {
            ++times;
            std::memcpy(said, now, sizeof now);
            std::fprintf(stderr, "[gx] shown: the EFB held %03X; the display %03X, %ux%u from row %u%s\n", now[0], now[1], now[2], now[3], now[4], now[5] ? ", halved" : "");
        }
    }
    target(src.fbp / 32);
    save_efb();  // the display copy clears the EFB, and the picture is drawn into its place from the copy
    Surface &s = g_surfaces[g_efb];
    s.shown_frame = ps2::frame_count();
    const std::uint32_t rows = std::min(src.halved ? (src.height + 1) / 2 : src.height, kEfbH), shown = std::min(src.height, kEfbH);
    const float top = static_cast<float>((kEfbH - shown) / 2);
    // (a display narrower than the EFB: widened to it, filtered)
    const std::uint32_t cols = src.width && src.width + 8u < kEfbW && src.width <= s.cw ? src.width : 0u;
    if (s.copy_valid && (src.halved || top > 0.0f || cols)) {
        wl_gx_direct_begin();
        palette_forget();
        draw_copy(s, rows, top, static_cast<float>(shown), src.halved || cols != 0, cols);
        // (the rows above and below the picture black, after it, and the columns right of a copy narrower than the EFB
        // that is not widened: the picture covers the rest)
        const float right = cols ? static_cast<float>(kEfbW) : static_cast<float>(std::min(s.cw, kEfbW)), efb_w = static_cast<float>(kEfbW);
        fill_black(0.0f, 0.0f, efb_w, top);
        fill_black(0.0f, top + static_cast<float>(shown), efb_w, static_cast<float>(kEfbH));
        fill_black(right, top, efb_w, top + static_cast<float>(shown));
    }
    {
        const std::uint64_t t0 = stats_on() ? wl_platform_time_us() : 0;
        wl_gx_end_frame();
        if (stats_on()) g_stats.end_us += static_cast<std::uint32_t>(wl_platform_time_us() - t0);
    }
    // (twice a second: what no draw used for five seconds goes, without being asked, so that the next scene finds
    // the heap a scene before left: Tekken 5's menus and cutscene left 1.5 MB that its fight needed for its parts)
    if (ps2::frame_count() % 30 == 0) {
        const Busy busy;
        while (drop_unbound_image(300) || drop_stale_copy(300)) {}
    }
    lists_next_frame();
    retire_frame();
    g_palette_stamp_shown[1] = g_palette_stamp_shown[0];
    g_palette_stamp_shown[0] = g_palette_stamp;
    g_frame_open = false;
    g_applied.valid = g_applied.fine = false;
    // the EFB is empty now: the surface's pixels are in its copy, the depth nobody's
    s.copy_valid = s.drawn;
    g_efb = -1;
    g_efb_zbp = ~0u;
    g_efb_depth_written = false;
    return true;
}

double busy_ms() { return 0.0; }
void stats() {}

// The display lists' two rooms taken at once (the Wii's runner, as it starts): asked for at the first list they went
// to MEM2, and what MEM1 had left when the first large block did not fit there (half a megabyte in a long run) was out
// of malloc's reach from then on. Now they are the first large blocks, in MEM1.
void list_rooms_now() { rooms_take(); }
// (what this file holds of the heap, to the log: for whoever fails to get memory, host/main_wii.cpp)
void holdings_to_log() { say_holdings(); }

}  // namespace ps2::gs::gpu
