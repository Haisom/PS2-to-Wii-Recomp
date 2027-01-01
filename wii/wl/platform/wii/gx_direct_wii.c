// SPDX-License-Identifier: MIT
// GX driven directly (gx_direct.h) over libogc. The transform unit's flush before a primitive is
// OpenCE-Wii's (d3d8_gx.c, "GX's transform unit kept from hanging"), moved here with the vertex
// layout it needs to know: a strip of eight vertices of zeros in the draw's own format.
#include <malloc.h>
#include <ogc/cache.h>
#include <ogc/gu.h>
#include <ogc/gx.h>
#include <string.h>

#include <ogc/lwp_watchdog.h>

#include "wl/platform/gx_direct.h"
#include "wl/platform/gx_direct_list.h"
#include "wl/platform/gx_fallback.h"
#include "wl/platform/gx_fifo_decode.h"
#include "wl/platform/gx_fifo_verify.h"
#include "wl/platform/gx_ledger.h"
#include "wl/platform/gx_reach.h"
#include "wl/platform/gx_rules.h"
#include "wl/platform/gx_shadow.h"
#include "wl/platform/tex_trace.h"

// the write-gather pipe's stores (gx_pipe_words.h): the pipe read once for a call
#define WL_PIPE_T WGPipe *
#define WL_PIPE_W32(pipe, v) ((pipe)->U32 = (v))
#define WL_PIPE_W16(pipe, v) ((pipe)->U16 = (v))
#define WL_PIPE_W8(pipe, v) ((pipe)->U8 = (v))
#define WL_PIPE_PPC_FP64 // (two words a move: lfd and stfd)
// refs: the pipe's address made again where a loop asks (gx_pipe_words.h's wl_gx_pipe_refs2*): a lis of 0xCC01 and
// the stores' displacement -0x8000, libogc's own 0xCC008000 (wgPipe), in the loop's body
static inline __attribute__((always_inline)) WGPipe *wl_pipe_local(void) {
    uintptr_t high;

    __asm__ volatile("lis %0,-13311" : "=b"(high)); // (0xCC01 << 16)
    return (WGPipe *)(high - 0x8000u);
}
#define WL_PIPE_LOCAL(pipe) wl_pipe_local()
#include "wl/platform/gx_pipe_words.h"
#include "wl/platform/wii/gx_flush_wii.h"
#include "wl/platform/wii/gx_wii_internal.h"

#define DIRECT_FORMAT GX_VTXFMT7
_Static_assert(DIRECT_FORMAT == WL_GX_LIST_FORMAT, "a display list's opcodes carry the direct format");
#define XF_FLUSH_VERTICES 8
// a sphere map's matrices (WlGxDirectLayout.texcoords_sphere): (x, y, z + 1), and after the
// normalize the disc's (x / 2 + 1/2, y / 2 + 1/2, 1)
#define SPHERE_MTX GX_TEXMTX9
#define SPHERE_POST GX_DTTMTX0

_Static_assert(WL_GX_BM_SUBTRACT == GX_BM_SUBTRACT && WL_GX_BM_BLEND == GX_BM_BLEND, "blend modes are GX's");
_Static_assert(WL_GX_BL_INVDSTALPHA == GX_BL_INVDSTALPHA && WL_GX_BL_OTHERCLR == GX_BL_SRCCLR &&
                   WL_GX_BL_OTHERCLR == GX_BL_DSTCLR,
               "blend factors are GX's");
_Static_assert((int)WL_GX_ALWAYS == GX_ALWAYS && (int)WL_GX_GEQUAL == GX_GEQUAL, "compare functions are GX's");
_Static_assert((int)WL_GX_CULL_BACK == GX_CULL_BACK && (int)WL_GX_CULL_FRONT == GX_CULL_FRONT, "cull modes are GX's");

static struct {
    WlGxDirectLayout layout;
    bool layout_known;
    // the transform unit's matrices as loaded: the position matrix's (identity or not) and each
    // coordinate's generator, so that what is asked again is not sent again
    bool position_identity;
    Mtx position;
    // the matrix palette's matrices 1..9 as loaded (bit k: GX_PNMTX0 + 3 k holds palette[k]; wl_gx_direct_begin
    // forgets them, as wl_gx's own loads may have written them)
    uint16_t palette_set;
    Mtx palette[WL_GX_DIRECT_MATRICES];
    // ... and their normal matrices 1..9 as loaded (bit k: GX_PNMTX0 + 3 k's holds normals[k]; forgotten alike)
    uint16_t normals_set;
    float normals[WL_GX_DIRECT_MATRICES][3][3];
    // a matrix_index layout was set since GX_SetCurrentMtx(GX_PNMTX0): its vertices' indices overwrote the current
    // matrix (the RVL SDK's GXSetCurrentMtx page), set back when a layout without them follows
    bool current_lost;
    uint8_t texgen_set; // bit n: coordinate n has a matrix of its own
    // approxskin: the sphere maps' texture matrices as loaded (wl_gx_direct_sphere_matrices; bit k of sphere_set)
    float sphere[WL_GX_DIRECT_SPHERE_ROWS][3][4];
    uint16_t sphere_set;
    uint8_t texgen_source[8];
    // spheremap: the sphere maps' frames as loaded (wl_gx_direct_sphere_frame; bit n of frame_set: coordinate n's at
    // GX_TEXMTX0 + 3 n) and the source each sphere map's direction rides in (wl_gx_direct_layout)
    uint8_t frame_set;
    uint8_t sphere_source[8];
    float frame[8][3][4];
    // each coordinate's input as the transform unit numbers them: the vertex's coordinates in order
    // (GX_TG_TEX0 + the coordinates the vertex sends before it; wl_gx_direct_layout)
    uint8_t tex_input[8];
    // the layout's descriptor as GX holds it (wl_gx_direct_descriptor), and each coordinate's array as
    // asked (wl_gx_direct_array), set into its slot's register before a primitive that reads it (bit n of
    // tex_arrays_due: not yet looked at since it or the layout changed)
    WlGxDirectDescriptor desc;
    struct {
        const void *data;
        uint32_t stride;
    } tex_arrays[8];
    uint8_t tex_arrays_due;
    bool gaps_logged;
    bool color1_logged; // (a layout with colour 1 sent without colour 0 logged once)
    float texgen[8][2][4];
    // a vertex of an indexed layout as the FIFO takes it: each item an index (0) or a number of
    // words; whether every attribute is indexed
    uint8_t order[12], order_count;
    uint32_t vertex_bytes; // (a vertex's bytes: the FIFO's model)
    // the layout's projected coordinates
    unsigned projected;
    // the lit channels' light as loaded (wl_gx_direct_lighting)
    WlGxDirectLighting lighting;
    bool lighting_known;
    // the channels' material registers as set (wl_gx_direct_material; bit c of material_known)
    uint32_t material[2];
    uint8_t material_known;
    // the number a scaled alpha is multiplied by, as set (wl_gx_direct_alpha_scale)
    uint8_t alpha_scale;
    bool alpha_scale_known;
    bool in_primitive;
    // (the registers each map holds: gx_shadow.h's, wl_gx_wii_texmaps_forget forgets them) and the
    // texture object each was last given, as it was before its load (bit n of maps_known)
    GXTexObj maps[GX_MAX_TEXMAP];
    uint8_t maps_known;
    // the maps that have been given a texture, by this layer or behind its back (never cleared: GX's
    // maps keep what they were loaded with)
    uint8_t maps_loaded;
    // the texture state flush (tex_flush): one owed before the next primitive (a map's registers written since
    // the last), and whether the first load since the last primitive has had its flush before it
    bool tex_flush_due, tex_flushed_before;
    // a GXTexModeSync owed before the next primitive whatever the switches (wl_gx_direct_texture_invalidate_sync:
    // the run-time switch texinvalall), and a TLUT's load not followed by its texture's object (tlutreloadold)
    bool tex_sync_forced, tlut_reload_old;
    // a TLUT loaded from the caller's table, as before, not from this layer's copy of it (tlutsrcold: tlut_pooled)
    bool tlut_source_old;
    // the bisection's switches (wl_gx_bisect_set), whether any is on, the primitives of this frame,
    // the fixed texture that stands for the textures left out, and the TLUTs' copies in MEM1
    WlGxBisect bisect;
    bool bisect_on;
    bool tlut512; // (wl_gx_direct_tlut512: the TLUT slots packed 512 bytes apart, the switch tlut512)
    bool draw_sync; // (wl_gx_direct_draw_sync: GX waited for after each primitive, the switch gxdrawsync)
    uint32_t frame_draws;
    GXTexObj fixed;
    // the colour channels and texture coordinates GX makes for the layout
    uint32_t chans, texgens;
    WlGxDirectStats stats;
#ifdef WL_GX_CHECK
    uint32_t check_findings;
#endif
} d;

#ifdef WL_GX_CHECK
// the draw's state checked (wl_gx_check_draw): the first findings logged with the state, then a count
static void check_draw(void) {
    const WlTevProgram *tev = wl_gx_wii_tev_last();
    uint32_t found = wl_gx_check_draw(d.chans, d.texgens, d.maps_loaded, tev), bit, i;

    if (found == 0) {
        return;
    }
    d.check_findings++;
    if (d.check_findings > 8u && (d.check_findings & 1023u) != 0) {
        return;
    }
    for (bit = 0; bit < WL_GX_CHECKS; bit++) {
        if (found & (1u << bit)) {
            WL_LOG_E("GXCHECK", "draw %u (finding %u): %s", (unsigned)d.stats.draws, (unsigned)d.check_findings,
                     wl_gx_check_name(bit));
        }
    }
    WL_LOG_E("GXCHECK", "  layout indexed %04x colours %u texcoords %02x s %02x generated %02x projected %02x lit %x; "
                        "channels %u, coordinates %u, maps loaded %02x",
             d.layout.indexed, d.layout.colors, d.layout.texcoords, d.layout.texcoord_s,
             d.layout.texcoords_generated, d.layout.texcoords_projected, d.layout.lit, (unsigned)d.chans,
             (unsigned)d.texgens, d.maps_loaded);
    for (i = 0; tev != NULL && i < tev->stage_count && i < WL_TEV_MAX_STAGES; i++) {
        const WlTevStage *s = &tev->stages[i];

        WL_LOG_E("GXCHECK", "  stage %u: coordinate %d map %d channel %d, colour %u %u %u %u, alpha %u %u %u %u",
                 (unsigned)i, s->texcoord == WL_TEV_NONE ? -1 : s->texcoord, s->texmap == WL_TEV_NONE ? -1 : s->texmap,
                 s->channel == WL_TEV_NONE ? -1 : s->channel, s->color.in[0], s->color.in[1], s->color.in[2],
                 s->color.in[3], s->alpha.in[0], s->alpha.in[1], s->alpha.in[2], s->alpha.in[3]);
    }
}
#endif

void wl_gx_wii_texmaps_forget(uint32_t maps) {
    d.maps_known &= (uint8_t)~maps;
    if (wl_gx_shadow_texture_forget(maps)) {
        wl_tev_maps_follow(); // (a program applied before the load reads the map loaded: gx_shadow.h)
    }
}

void wl_gx_wii_texmaps_loaded(uint32_t maps) {
    wl_gx_wii_texmaps_forget(maps);
    d.maps_loaded |= (uint8_t)maps;
    d.tex_flush_due = d.tex_flush_due || !d.bisect.tex_flush_old; // (loaded behind load_texture: tex_flush)
}

// ---- the bisection (wl_gx_bisect_set) -----------------------------------------------------------

#define TLUT_COPIES 256u
#define TLUT_COPY_BYTES 512u

// a mid grey, opaque: RGBA8's 4x4 tile, its AR half then its GB half
static uint8_t fixed_texels[64] __attribute__((aligned(32)));
// the TLUTs' copies (of the heap, MEM1 first), each slot used in turn: had when the switch
// tlut_mem1 is first set (128 KB the program's BSS held whether the bisection ran or not)
static uint8_t (*tlut_copies)[TLUT_COPY_BYTES];
static uint32_t tlut_next;

void wl_gx_bisect_set(const WlGxBisect *bisect) {
    unsigned i;

    d.bisect = *bisect;
    wl_gx_shadow_maps_cache(!bisect->maps_fixed);
    d.bisect_on = bisect->no_textures || bisect->no_tlut || bisect->tlut_mem1 || bisect->max_draws != 0 ||
                  bisect->no_quads || bisect->no_z_restore || bisect->no_copies || bisect->late_z || bisect->vtx_inval;
    if (bisect->tlut_mem1 && tlut_copies == NULL) {
        tlut_copies = memalign(32, TLUT_COPIES * TLUT_COPY_BYTES);
    }
    for (i = 0; i < 32u; i += 2u) {
        fixed_texels[i] = 0xFF;
        fixed_texels[i + 1u] = 0x80;
        fixed_texels[32u + i] = 0x80;
        fixed_texels[32u + i + 1u] = 0x80;
    }
    DCFlushRange(fixed_texels, sizeof fixed_texels);
    GX_InitTexObj(&d.fixed, fixed_texels, 4, 4, GX_TF_RGBA8, GX_REPEAT, GX_REPEAT, GX_FALSE);
    GX_InitTexObjFilterMode(&d.fixed, GX_NEAR, GX_NEAR);
    if (wl_gx_ready()) {
        wl_gx_wii_regions_apply();
    }
}

// ---- the texture memory's regions (wl_gx_wii_regions_apply) -------------------------------------
// GX caches each map's texels in a region of its 1 MB texture memory (an even bank, 0..512K, and an
// odd one, 512K..1M); libogc gives each map 32K of each (in three sets by format, which overlap),
// and its TLUTs 256K of the odd bank. A large texture (Halo's are 256x256 RGBA8 and DXT1, the back
// buffer's restore 640x480 RGBA8 and Z24X8) thrashes 32K. Here maps 0-2 (the first stages, and the
// restore's colour and depth) have 128K even halves, the others 32K, every odd half 32K, and no two maps
// share texture memory (gx_shadow.h's wl_gx_shadow_tmem: a draw reads all its maps at once, and the console's
// GPU hung with maps 4-7 on each other's halves since the maps became a cache; the switch gxtmemb lays them out
// as libogc does, each map's halves in opposite banks and of one size, only map 0 128K; the switch gxtmemshare
// puts that layout back); the TLUTs at the top of the odd bank, out of every region's way, 8K a slot and 8K
// aligned (gx_shadow.h's wl_gx_shadow_tlut_tmem: GX copies each entry 16 times into texture memory and ORs the
// texel's index into the slot's address, the SDK's GX.pdf 8.6.3; the switch tlut512 packs them 512 bytes apart
// as before card 20, each load then overwriting the next 15 slots). As libogc does, colour-indexed textures
// and CMPR without mipmaps are cached in one bank only (32K + 32K beside the map's even half: GX keeps the
// TLUTs apart).
#define REGION_MAPS 8u
#define TLUT_REGIONS WL_GX_TLUT_REGIONS

static GXTexRegion tex_regions[REGION_MAPS], even_regions[REGION_MAPS];
static GXTlutRegion tlut_regions[TLUT_REGIONS];
static GXTexRegionCallback libogc_tex_region;
static GXTlutRegionCallback libogc_tlut_region;
// the callbacks GX_LoadTexObj calls now (NULL before the first wl_gx_wii_regions_apply)
static GXTexRegionCallback tex_region;
static GXTlutRegionCallback tlut_region;

static GXTexRegion *map_region(GXTexObj *obj, u8 map) {
    u32 fmt = GX_GetTexObjFmt(obj);

    map = map < REGION_MAPS ? map : 0u;
    if ((fmt >= GX_TF_CI4 && fmt <= GX_TF_CI14) || (fmt == GX_TF_CMPR && GX_GetTexObjMipMap(obj) == 0)) {
        return &even_regions[map];
    }
    return &tex_regions[map];
}

static GXTlutRegion *slot_region(u32 name) {
    return &tlut_regions[name < TLUT_REGIONS ? name : 0u];
}

// a region's size as GX_InitTexCacheRegion takes it
static u8 cache_size(uint32_t bytes) {
    return bytes >= 0x80000u ? GX_TEXCACHE_512K : bytes >= 0x20000u ? GX_TEXCACHE_128K : GX_TEXCACHE_32K;
}

void wl_gx_wii_regions_apply(void) {
    // (each map's two sets as wl_gx_shadow_tmem lays them out, in the layout the switches gxtmemshare and
    // gxtmemb pick)
    static int made = -1;
    WlGxTmemLayout layout = wl_gx_shadow_tmem_layout(d.bisect.tmem_shared, d.bisect.tmem_b, d.bisect.tmem_apart);
    int made_now = (int)layout | (d.tlut512 ? 0x100 : 0);
    unsigned i;
    GXTexRegionCallback tex_was;
    GXTlutRegionCallback tlut_was;

    if (made != made_now) {
        for (i = 0; i < REGION_MAPS; i++) {
            uint32_t own[4], even[4];

            wl_gx_shadow_tmem(i, 0, layout, own);
            wl_gx_shadow_tmem(i, 1, layout, even);
            GX_InitTexCacheRegion(&tex_regions[i], GX_FALSE, own[0], cache_size(own[1]), own[2], cache_size(own[3]));
            GX_InitTexCacheRegion(&even_regions[i], GX_FALSE, even[0], cache_size(even[1]), even[2],
                                  cache_size(even[3]));
        }
        for (i = 0; i < TLUT_REGIONS; i++) {
            uint32_t slot[2];

            // (a load writes the region's size: 256 entries, 8K once copied; packed, slots 16-19 1K entries)
            wl_gx_shadow_tlut_tmem(i, layout, d.tlut512, slot);
            GX_InitTlutRegion(&tlut_regions[i], slot[0], d.tlut512 && i >= 16u ? GX_TLUT_1K : GX_TLUT_256);
        }
        made = made_now;
    }
    tex_was = GX_SetTexRegionCallback(map_region);
    tlut_was = GX_SetTlutRegionCallback(slot_region);
    if (tex_was != map_region) {
        libogc_tex_region = tex_was; // (GX_Init's own, set again by each GX_Init)
    }
    if (tlut_was != slot_region) {
        libogc_tlut_region = tlut_was;
    }
    tex_region = map_region;
    tlut_region = slot_region;
    if (d.bisect.regions_libogc && libogc_tex_region != NULL && libogc_tlut_region != NULL) {
        (void)GX_SetTexRegionCallback(libogc_tex_region);
        (void)GX_SetTlutRegionCallback(libogc_tlut_region);
        tex_region = libogc_tex_region;
        tlut_region = libogc_tlut_region;
    }
    // (what the maps and slots hold is now somewhere else)
    wl_gx_wii_texmaps_forget(0xFFu);
    wl_gx_shadow_tlut_layout(layout, d.tlut512); // (every slot forgotten)
    wl_gx_tlut_invalidate();
    GX_InvalidateTexAll();
    wl_gx_wii_note_tex_invalidate();
    WL_TEX_TRACE(wl_tex_trace_event1(WL_TEX_TRACE_REGIONS, (uint8_t)layout, d.bisect.regions_libogc));
    wl_gx_wii_note_commands();
}

void wl_gx_direct_tlut512(bool packed) {
    if (packed != d.tlut512) {
        d.tlut512 = packed;
        WL_LOG_I("GX", "TLUT slots: %s", packed ? "512 bytes apart (tlut512)" : "8K apart and 8K aligned");
        if (wl_gx_ready()) {
            wl_gx_wii_regions_apply();
        }
    }
}

const WlGxBisect *wl_gx_bisect(void) {
    return &d.bisect;
}

// ---- a texture's registers (gx_shadow.h) --------------------------------------------------------
// GX_LoadTexObjPreloaded writes a map's six BP registers (seven with a TLUT) from the texture object
// and the region, each with the map's register number in its top byte, and keeps the object's mode 0
// and image 0 for the texture coordinates' scale, sent again at the next primitive. Here the same words
// are made and only those that differ from the map's last are written, while the mode 0 and image 0
// stay (libogc's record of them then holds already); otherwise libogc's whole load.
// libogc's texture object (its __gx_texobj), read as GX_LoadTexObjPreloaded reads it
typedef struct {
    u32 mode0, mode1, image0, image3, user, format, tlut;
    u16 tiles;
    u8 tile_type, flags; // (flags bit 1: not colour-indexed, no TLUT register)
} TexObjWords;
_Static_assert(sizeof(TexObjWords) == sizeof(GXTexObj), "a texture object is libogc's eight words");

// the registers of maps 0-3 (those of maps 4-7 0x20 above): mode 0, mode 1, image 0, 1 (the even
// half of the region), 2 (the odd half), 3 (the address), the TLUT
static const u8 k_texreg[WL_GX_TEXREGS] = {0x80, 0x84, 0x88, 0x8C, 0x90, 0x94, 0x98};

static inline u32 texreg(unsigned reg, u8 map, u32 value) {
    return (value & 0x00FFFFFFu) | (u32)(k_texreg[reg] + (map & 3u) + (map >= 4u ? 0x20u : 0u)) << 24;
}

// ---- the texture state flush around a draw's map loads ------------------------------------------
// Card 34: the draws right after a map's load or a texture's move to another map sampled the map's previous
// texture on the console (press_10's shadow receivers the 4x4 flat normal map 3 held before the shadow map's
// load, press_02's lightmap pass 0.22x dark), whole loads and partial ones alike, while the host and the replay
// drew them right and the console's own check (gx_rules.h) read the right registers from the FIFO. GX.pdf 8.4
// p72 says the GP synchronizes texture state with the pixels by itself, but the SDK writes the texture
// register imask, which "must be written in order to force a texture system flush" (man GXState, "texture flush
// issue"), before and after every TMEM invalidation, preload and TLUT load (__GXFlushTextureState, GD's
// GDLoadTlut), and nowhere around a GXLoadTexObj of its own; our draws change maps several times a frame more
// often than an SDK title (and card 34's press_10 had the imask flush already: its loads lay between two
// GXInvalidateTexAll, each wrapped in imask writes). Here the imask flush is written before the first map load
// after a primitive (the earlier primitives' texels fetched with the state they were drawn with), and before
// the next primitive GXTexModeSync (BP 0x63: "allow the texture pipeline to flush before continuing ... makes
// sure that the texture pipeline is finished with that area of the texture memory prior to changing its
// usage", man GXTexModeSync; GX.pdf 8.8 p83 names it for a region's change of use, and a map's load changes
// what its region holds: format, size, the 32-bit mipmap's doubled layout of Figure 8-16 p81). The switch
// texflushold: none, as on card 34; texflushimask: the imask write before the primitive too (the cheaper flush).
// (libogc's own imask on the Wii, __gx->tevIndMask: __GX_SetIndirectMask(0) at GX_Init; __GX_UpdateBPMask,
// the only other writer, is the GameCube's alone)
#define TEX_FLUSH_IMASK 0x0F000000u

static void tex_flush_imask(void) {
    wgPipe->U8 = 0x61; // (a BP write: libogc's __GX_FlushTextureState)
    wgPipe->U32 = TEX_FLUSH_IMASK;
}

// a map's registers about to be written: the flush before the first since the last primitive
static void tex_flush_before_load(void) {
    if (d.bisect.tex_flush_old) {
        return;
    }
    if (!d.tex_flushed_before) {
        tex_flush_imask();
        d.tex_flushed_before = true;
    }
    d.tex_flush_due = true;
}

// before a primitive: the sync owed by the loads since the last
static void tex_flush_before_primitive(void) {
    if (d.tex_sync_forced) {
        GX_TexModeSync(); // (texinvalall's: wl_gx_direct_texture_invalidate_sync)
    } else if (d.tex_flush_due && !d.bisect.tex_flush_old) {
        if (d.bisect.tex_flush_imask) {
            tex_flush_imask();
        } else {
            GX_TexModeSync();
        }
    }
    d.tex_flush_due = false;
    d.tex_flushed_before = false;
    d.tex_sync_forced = false;
}

// texbind: whether two texture objects hold the same words (eight: TexObjWords), a word at a time (d3d8texbindold:
// memcmp's call, as before)
static bool g_texbind_old;

static inline bool texobj_same(const GXTexObj *a, const GXTexObj *b) {
    uint32_t x[8], y[8], diff = 0;
    unsigned i;

    if (g_texbind_old) {
        return memcmp(a, b, sizeof *a) == 0;
    }
    memcpy(x, a, sizeof x);
    memcpy(y, b, sizeof y);
    for (i = 0; i < 8u; i++) {
        diff |= x[i] ^ y[i];
    }
    return diff == 0;
}
_Static_assert(sizeof(GXTexObj) == 8u * sizeof(uint32_t), "a texture object is eight words");

void wl_gx_direct_texbind_old(bool old) {
    g_texbind_old = old;
    wl_gx_shadow_texbind_old(old);
}

// `obj` loaded into map `map`, its registers written where they differ; whether anything was written
static bool load_texture(GXTexObj *obj, u8 map, bool whole) {
    TexObjWords o;
    uint32_t regs[WL_GX_TEXREGS], answer;
    unsigned count = 6, i;
    GXTexRegion *region;
    u32 halves[2];

    if (tex_region == NULL || tlut_region == NULL) {
        tex_flush_before_load();
        GX_LoadTexObj(obj, map); // (before the regions: libogc's own, the shadow told)
        wl_gx_wii_texmaps_forget(1u << map);
        return true;
    }
    // (the object the map was last given, before libogc wrote the register numbers into it: the same
    // object has the same registers, looked at no further)
    if (!whole && !d.bisect.tex_whole && (d.maps_known & (1u << map)) != 0 && texobj_same(obj, &d.maps[map])) {
        wl_gx_shadow_texture_kept();
        return false;
    }
    d.maps[map] = *obj;
    d.maps_known |= (uint8_t)(1u << map);
    region = tex_region(obj, map);
    memcpy(&o, obj, sizeof o);
    memcpy(halves, region, sizeof halves);
    regs[WL_GX_TEXREG_MODE0] = texreg(WL_GX_TEXREG_MODE0, map, o.mode0);
    regs[WL_GX_TEXREG_MODE1] = texreg(WL_GX_TEXREG_MODE1, map, o.mode1);
    regs[WL_GX_TEXREG_IMAGE0] = texreg(WL_GX_TEXREG_IMAGE0, map, o.image0);
    regs[WL_GX_TEXREG_EVEN] = texreg(WL_GX_TEXREG_EVEN, map, halves[0]);
    regs[WL_GX_TEXREG_ODD] = texreg(WL_GX_TEXREG_ODD, map, halves[1]);
    regs[WL_GX_TEXREG_IMAGE3] = texreg(WL_GX_TEXREG_IMAGE3, map, o.image3);
    if ((o.flags & 2u) == 0) {
        u32 tlut_words[2];

        memcpy(tlut_words, tlut_region(o.tlut), sizeof tlut_words);
        regs[WL_GX_TEXREG_TLUT] = texreg(WL_GX_TEXREG_TLUT, map, tlut_words[1]);
        count = 7;
    }
    answer = wl_gx_shadow_texture(map, regs, count, whole || d.bisect.tex_whole);
    if (answer != 0) {
        tex_flush_before_load();
    }
    if ((answer & WL_GX_TEXREG_LOAD) != 0) {
        GX_LoadTexObjPreloaded(obj, region, map);
        return true;
    }
    for (i = 0; i < count; i++) {
        if ((answer & (1u << i)) != 0) {
            wgPipe->U8 = 0x61; // (a BP write: GX_LOAD_BP_REG's)
            wgPipe->U32 = regs[i];
        }
    }
    return answer != 0;
}

// the map logical map `logical`'s texture `obj` goes to (gx_shadow.h: the maps as a cache), its key the
// object's words that do not depend on the map (*held: that map holds it already)
static u8 map_for(u8 logical, GXTexObj *obj, bool *held) {
    TexObjWords o;
    uint32_t key[WL_GX_MAP_KEY_WORDS];

    if (d.bisect.maps_fixed) {
        *held = false;
        WL_TEX_TRACE(wl_tex_trace_gx_map(logical, logical, false));
        return logical;
    }
    memcpy(&o, obj, sizeof o);
    key[0] = o.mode0 & 0x00FFFFFFu;
    key[1] = o.mode1 & 0x00FFFFFFu;
    key[2] = o.image0 & 0x00FFFFFFu;
    key[3] = o.image3 & 0x00FFFFFFu;
    key[4] = (uint32_t)o.flags << 24 | (o.tlut & 0x00FFFFFFu);
    u8 map = (u8)wl_gx_shadow_map_bind(logical, key, held);
    WL_TEX_TRACE(wl_tex_trace_gx_map(logical, map, *held));
    return map;
}

void wl_gx_wii_bisect_frame(void) {
    d.frame_draws = 0;
}

// ---- the TLUTs' copies the loads read (tlut_pooled) ---------------------------------------------
// A TLUT load reads its region's 256 entries from memory when the GP comes to it, not when it is sent, and the
// slot is then believed to hold the bytes the shadow compared (gx_shadow.h) until something loads over it. So a
// load reads this layer's own copy of those bytes: written once and flushed, left as it is while a frame the GPU
// has not retired may still load from it (wl_gx_frame_retired), found again by its bytes (Halo's bump maps share
// one palette: one copy), the entries past the table's zero. Whatever later happens to the caller's table (an
// arena's memory reused, rewritten before the GP came to the load, never flushed), the slot holds what the shadow
// believes. The caller's table is read only with the switch tlutsrcold (as before) or when every copy is held
// by a frame not retired, counted (tlut_from_caller).
#define TLUT_POOL 16u

static uint8_t tlut_pool[TLUT_POOL][TLUT_COPY_BYTES] __attribute__((aligned(32)));
static uint32_t tlut_pool_frame[TLUT_POOL]; // the frame that last loaded from it (wl_gx_frame_index)
static uint16_t tlut_pool_bytes[TLUT_POOL]; // its table's bytes (0: never filled)
static uint8_t tlut_pool_format[TLUT_POOL];

// the copy of `tlut` a load reads, `table` set to it; NULL: none (the caller's table then)
static const void *tlut_pooled(const WlGxTlut *tlut, GXTlutObj *table) {
    static const u8 formats[] = {GX_TL_IA8, GX_TL_RGB565, GX_TL_RGB5A3};
    uint32_t bytes = (uint32_t)tlut->count * 2u, now = wl_gx_frame_index(), i, take = TLUT_POOL;
    bool empty = false;

    if (bytes == 0u || bytes > TLUT_COPY_BYTES || tlut->format > 2u) {
        return NULL;
    }
    for (i = 0; i < TLUT_POOL; i++) {
        if (tlut_pool_bytes[i] == bytes && tlut_pool_format[i] == tlut->format &&
            memcmp(tlut_pool[i], tlut->entries, bytes) == 0) {
            break;
        }
        // (else one never filled, or of those the GPU is done with the one loaded from longest ago)
        if (tlut_pool_bytes[i] == 0u) {
            if (!empty) {
                take = i;
                empty = true;
            }
        } else if (!empty && wl_gx_frame_retired(tlut_pool_frame[i]) &&
                   (take == TLUT_POOL || now - tlut_pool_frame[i] > now - tlut_pool_frame[take])) {
            take = i;
        }
    }
    if (i == TLUT_POOL) {
        if (take == TLUT_POOL) {
            return NULL;
        }
        i = take;
        memcpy(tlut_pool[i], tlut->entries, bytes);
        memset(tlut_pool[i] + bytes, 0, TLUT_COPY_BYTES - bytes);
        DCFlushRange(tlut_pool[i], TLUT_COPY_BYTES);
        tlut_pool_bytes[i] = (uint16_t)bytes;
        tlut_pool_format[i] = tlut->format;
        d.stats.tlut_copies++;
    }
    tlut_pool_frame[i] = now;
    GX_InitTlutObj(table, tlut_pool[i], formats[tlut->format], tlut->count);
    return tlut_pool[i];
}

// a TLUT as the switch tlut_mem1 loads it: its entries copied into MEM1
static const void *tlut_from_mem1(const WlGxTlut *tlut, GXTlutObj *table) {
    static const u8 formats[] = {GX_TL_IA8, GX_TL_RGB565, GX_TL_RGB5A3};
    uint8_t *copy = tlut_copies[tlut_next++ % TLUT_COPIES];
    uint32_t bytes = (uint32_t)tlut->count * 2u;

    bytes = bytes <= TLUT_COPY_BYTES ? bytes : TLUT_COPY_BYTES;
    memcpy(copy, tlut->entries, bytes);
    DCFlushRange(copy, TLUT_COPY_BYTES);
    GX_InitTlutObj(table, copy, formats[tlut->format <= 2u ? tlut->format : 0u], (u16)(bytes / 2u));
    return copy;
}

void wl_gx_direct_begin(void) {
    Mtx identity;
    unsigned stage;

    wl_gx_wii_own_thread();
    // (wl_gx's own TLUT shadow too; the slots' palettes are kept: gx_shadow.h; with the maps as a cache, their
    // textures too: wl/platform's own loads forget the maps they load)
    wl_gx_wii_invalidate_shadow_own();
    wl_gx_shadow_maps_begin();
    d.layout_known = false;
    d.lighting_known = false;
    d.material_known = 0;
    d.alpha_scale_known = false;
    d.position_identity = true;
    d.palette_set = 0;
    d.normals_set = 0;
    d.sphere_set = 0;
    d.current_lost = false;
    d.texgen_set = 0;
    d.frame_set = 0;
    wl_gx_direct_flush_after();
    guMtxIdentity(identity);
    GX_LoadPosMtxImm(identity, GX_PNMTX0);
    GX_SetCurrentMtx(GX_PNMTX0);
    GX_LoadTexMtxImm(identity, GX_IDENTITY, GX_MTX3x4);
    {
        // (a sphere map's generator: WlGxDirectLayout.texcoords_sphere)
        Mtx to_pole = {{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 1.0f}};
        Mtx to_disc = {{0.5f, 0.0f, 0.0f, 0.5f}, {0.0f, 0.5f, 0.0f, 0.5f}, {0.0f, 0.0f, 0.0f, 1.0f}};

        GX_LoadTexMtxImm(to_pole, SPHERE_MTX, GX_MTX3x4);
        GX_LoadTexMtxImm(to_disc, SPHERE_POST, GX_MTX3x4);
    }
    GX_SetNumIndStages(0);
    for (stage = 0; stage < GX_MAX_TEVSTAGE; stage++) {
        GX_SetTevDirect((u8)stage);
    }
    GX_SetMisc(GX_MT_XF_FLUSH, wl_gx_flush_wii_off() ? GX_XF_FLUSH_NONE : GX_XF_FLUSH_SAFE);
    wl_gx_wii_note_commands();
}

// an attribute's input in the layout (GX_INDEX16 or GX_DIRECT), its place in an indexed vertex's
// order noted (an index, or its words after the words before it)
static u8 input_of(const WlGxDirectLayout *layout, unsigned attribute, uint8_t words) {
    if (attribute < 16u && (layout->indexed & (1u << attribute))) {
        d.order[d.order_count++] = 0;
        return GX_INDEX16;
    }
    if (d.order_count != 0 && d.order[d.order_count - 1] != 0) {
        d.order[d.order_count - 1] = (uint8_t)(d.order[d.order_count - 1] + words);
    } else {
        d.order[d.order_count++] = words;
    }
    return GX_DIRECT;
}

// A lit layout's channels: a lit one's material and ambient the registers', its light n and the
// lighting's extra lights, the signed dot product (or the clamped one), no attenuation; the others
// the vertex's colour
static void lit_channels(void) {
    static const s32 channels[4] = {GX_COLOR0, GX_ALPHA0, GX_COLOR1, GX_ALPHA1};
    unsigned n;

    for (n = 0; n < 4; n++) {
        if (d.layout.lit & (1u << n)) {
            const unsigned lights = (unsigned)(GX_LIGHT0 << n) | (d.lighting.extra[n] & 0xFu) << 4;

            // (skinrest: a channel with a point light attenuated by distance, its other lights by 1)
            const bool sent = d.layout.colors > n / 2u && !(d.layout.colors_register & (1u << (n / 2u)));

            GX_SetChanCtrl(channels[n], GX_ENABLE, GX_SRC_REG,
                           sent && (d.layout.lit_vertex & (1u << (n / 2u))) ? GX_SRC_VTX : GX_SRC_REG, (u8)lights,
                           (d.lighting.clamped & (1u << n)) ? GX_DF_CLAMP : GX_DF_SIGNED,
                           (d.lighting.point & lights) ? GX_AF_SPOT : GX_AF_NONE);
        } else if (n == 1u && (d.layout.alpha_scaled & 1u) && d.layout.colors >= 1 && !(d.layout.colors_register & 1u)) {
            // (the alpha lit with no light: the vertex's, its material, times the ambient register's)
            GX_SetChanCtrl(GX_ALPHA0, GX_ENABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
        } else {
            GX_SetChanCtrl(channels[n], GX_DISABLE, GX_SRC_REG,
                           (d.layout.colors_register & (1u << (n / 2u))) ? GX_SRC_REG : GX_SRC_VTX, GX_LIGHTNULL,
                           GX_DF_NONE, GX_AF_NONE);
        }
    }
}

static void fv_layout_changed(void);
static void gr_arm(bool on);

// skingx: a quantized layout's second format (WlGxDirectLayout.quantized), a list's opcodes carrying it
#define QUANTIZED_FORMAT GX_VTXFMT6
_Static_assert(QUANTIZED_FORMAT == WL_GX_LIST_FORMAT_QUANTIZED, "a display list's opcodes carry the quantized format");

// An attribute's format in the direct format, and in a quantized layout's second the same but for the position and the
// normal: int16, the position's whole numbers, the normal's 1.14 (GX's fixed scale of an int16 normal; its fraction
// field is not read)
static void attr_format(const WlGxDirectLayout *layout, u32 attribute, u32 count, u32 type, u8 frac) {
    GX_SetVtxAttrFmt(DIRECT_FORMAT, attribute, count, type, frac);
    if (layout->quantized) {
        const bool integer = attribute == GX_VA_POS || attribute == GX_VA_NRM;

        GX_SetVtxAttrFmt(QUANTIZED_FORMAT, attribute, count, integer ? GX_S16 : type, integer ? 0 : frac);
    }
}

void wl_gx_direct_layout(const WlGxDirectLayout *layout) {
    unsigned n, texgens = 0, texcoord_inputs;

    if (d.layout_known && memcmp(&d.layout, layout, sizeof d.layout) == 0) {
        return;
    }
    d.layout = *layout;
    d.layout_known = true;
    d.texgen_set = 0;
    d.frame_set = 0;
    d.stats.layouts++;
    d.order_count = 0;
    GX_ClearVtxDesc();
    if (layout->matrix_index) {
        // (the matrix palette's index, first in GX's order: one byte, direct; gx_direct.h. "Providing a matrix index
        // per vertex allows character skinning": the RVL SDK's GXSetVtxDesc page)
        GX_SetVtxDesc(GX_VA_PTNMTXIDX, GX_DIRECT); // (libogc's name of GX_VA_PNMTXIDX)
        for (n = 0; n < 8; n++) {
            if (layout->texcoords_normal_sphere & (1u << n)) {
                // (approxskin: the sphere map's texture matrix, a second byte: GX's order puts it after the first)
                GX_SetVtxDesc((u8)(GX_VA_TEX0MTXIDX + n), GX_DIRECT);
            }
        }
        d.current_lost = true;
    } else if (d.current_lost) {
        // ("If the current vertex descriptor enables GX_VA_PNMTXIDX ..., the matrix ID specified by the
        // GXSetCurrentMtx function will be overwritten when the vertices are rendered": GXSetCurrentMtx's page)
        GX_SetCurrentMtx(GX_PNMTX0);
        d.current_lost = false;
    }
    GX_SetVtxDesc(GX_VA_POS, input_of(layout, WL_GX_DIRECT_ARRAY_POSITION, 3));
    attr_format(layout, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    // (a lit layout's normal and the projected coordinates: the normal's three numbers, or the
    // normal, binormal and tangent's nine, a lit layout's normal first)
    d.projected = layout->lit ? 1u : 0u;
    for (n = 0; n < 8; n++) {
        d.projected += (layout->texcoords_projected >> n) & 1u;
    }
    if (d.projected == 1u && layout->lit) {
        GX_SetVtxDesc(GX_VA_NRM, input_of(layout, WL_GX_DIRECT_ARRAY_NORMAL, 3));
        attr_format(layout, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
    } else if (d.projected == 1u) {
        GX_SetVtxDesc(GX_VA_NRM, input_of(layout, WL_GX_DIRECT_ARRAY_NORMAL, 3));
        attr_format(layout, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
    } else if (d.projected > 1u) {
        // (indexed: one index for the nine, GX_NRM_NBT's, not NBT3's three)
        GX_SetVtxDesc(GX_VA_NBT, input_of(layout, WL_GX_DIRECT_ARRAY_NORMAL, 9));
        attr_format(layout, GX_VA_NBT, GX_NRM_NBT, GX_F32, 0);
    }
    if (layout->colors >= 1 && !(layout->colors_register & 1u)) {
        GX_SetVtxDesc(GX_VA_CLR0, input_of(layout, WL_GX_DIRECT_ARRAY_COLOR0, 1));
        attr_format(layout, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    }
    if (layout->colors >= 2 && !(layout->colors_register & 2u)) {
        GX_SetVtxDesc(GX_VA_CLR1, input_of(layout, WL_GX_DIRECT_ARRAY_COLOR0 + 1, 1));
        attr_format(layout, GX_VA_CLR1, GX_CLR_RGBA, GX_RGBA8, 0);
    }
    if (!d.color1_logged && layout->colors >= 2 && (layout->colors_register & 3u) == 1u && (layout->lit & 0xCu) != 0xCu) {
        // (the transform unit takes a vertex's colours by count, not by name (XF 0x1008, as the texture
        // coordinates): CLR1 without CLR0 is the vertex's colour 0, and channel 1 reads a colour no vertex sends,
        // black (the SDK's GXSetChanCtrl and GXSetVtxDesc pages, the verifier's warning 070). Dolphin files the
        // colours by name and draws it. The NV2A backend sends colour 0 then (colorslotold: not)
        d.color1_logged = true;
        WL_LOG_W("GX", "colour 1 sent without colour 0 (lit %x): channel 1 reads no vertex colour", (unsigned)layout->lit);
    }
    for (n = 0; n < 8; n++) {
        if ((layout->texcoords | layout->texcoords_generated | layout->texcoords_projected |
             layout->texcoords_normal_sphere) &
            (1u << n)) {
            texgens = n + 1;
        }
    }
    // (the coordinates the vertex sends go in the descriptor's first slots, in order, and each
    // generator reads the input its coordinate went in. The transform unit is told how many
    // coordinates a vertex has, not which (XF 0x1008), so a layout of TEX0, TEX2 and TEX3 has GX
    // read TEX2's numbers as its input 1 and TEX3's as input 2, and coordinate 3 an input no vertex
    // sends: the console's GPU stopped for good within the first few draws of such a layout (a10's
    // and a30's benches alike), where Dolphin, which files each coordinate by its name, drew them.
    // The bytes are the same either way. The switch gxtexgap puts the gaps back. An indexed coordinate
    // is then read through its SLOT's array register, not its own: its array goes there before the
    // primitive, send_tex_arrays)
    wl_gx_direct_descriptor(layout, d.bisect.texcoord_gaps, &d.desc);
    texcoord_inputs = 0;
    for (n = 0; n < 8; n++) {
        d.tex_input[n] = (u8)(GX_TG_TEX0 + d.desc.tex_slot[n]);
        texcoord_inputs += (layout->texcoords >> n) & 1u;
    }
    d.tex_arrays_due = 0xFF;
    if (!d.gaps_logged && !d.bisect.texcoord_gaps && layout->texcoords != (1u << texcoord_inputs) - 1u) {
        d.gaps_logged = true;
        WL_LOG_I("GX", "texture coordinates %02x sent as the first %u of the vertex (the first layout with a gap)",
                 (unsigned)layout->texcoords, texcoord_inputs);
    }
    for (n = 0; n < texgens; n++) {
        if (layout->texcoords_projected & (1u << n)) {
            // (from the normal, binormal or tangent that carries it, through a 3x4 identity: GX
            // divides s and t by q at each pixel)
            static const u32 sources[3] = {GX_TG_NRM, GX_TG_BINRM, GX_TG_TANGENT};
            unsigned k, before = layout->lit ? 1u : 0u;

            for (k = 0; k < n; k++) {
                before += (layout->texcoords_projected >> k) & 1u;
            }
            if (layout->texcoords_sphere & (1u << n)) {
                // (a sphere map's: d + (0, 0, 1) normalized, then halved and moved by 1/2: SPHERE_MTX
                // and SPHERE_POST, wl_gx_direct_begin's)
                d.sphere_source[n] = (uint8_t)sources[before < 3u ? before : 2u];
                GX_SetTexCoordGen2((u16)(GX_TEXCOORD0 + n), GX_TG_MTX3x4, sources[before < 3u ? before : 2u],
                                   SPHERE_MTX, GX_TRUE, SPHERE_POST);
                continue;
            }
            GX_SetTexCoordGen((u16)(GX_TEXCOORD0 + n), GX_TG_MTX3x4, sources[before < 3u ? before : 2u], GX_IDENTITY);
            continue;
        }
        if (layout->matrix_index && (layout->texcoords_normal_sphere & (1u << n))) {
            // (approxskin: from the normal sent (the lit one, first) by the matrix each vertex's second byte chooses,
            // GX_TEXMTX4 until then; normalized, then the sphere map's disc: SPHERE_POST)
            GX_SetTexCoordGen2((u16)(GX_TEXCOORD0 + n), GX_TG_MTX3x4, GX_TG_NRM, GX_TEXMTX4, GX_TRUE, SPHERE_POST);
            continue;
        }
        if (!(layout->texcoords & (1u << n))) {
            // (a coordinate no stage reads, below one that is: generated from the position, which
            // every vertex has, rather than from an input the vertex does not send)
            GX_SetTexCoordGen((u16)(GX_TEXCOORD0 + n), GX_TG_MTX2x4, GX_TG_POS, GX_IDENTITY);
            continue;
        }
        GX_SetVtxDesc((u8)(GX_VA_TEX0 + (d.tex_input[n] - GX_TG_TEX0)),
                      input_of(layout, WL_GX_DIRECT_ARRAY_TEXCOORD0 + n, (layout->texcoord_s & (1u << n)) ? 1 : 2));
        attr_format(layout, GX_VA_TEX0 + (d.tex_input[n] - GX_TG_TEX0),
                         (layout->texcoord_s & (1u << n)) ? GX_TEX_S : GX_TEX_ST, GX_F32, 0);
        GX_SetTexCoordGen((u16)(GX_TEXCOORD0 + n), GX_TG_MTX2x4, d.tex_input[n], GX_IDENTITY);
    }
    // (never no channel and no coordinate at once: the console's GPU stops for good on a primitive
    // with neither that follows others in the pipeline, where Dolphin draws it. One channel then,
    // from the registers, which no stage of such a draw reads; wl_gx_direct_layout_outputs)
    wl_gx_direct_layout_outputs(layout, &d.chans, &d.texgens);
    GX_SetNumTexGens((u8)d.texgens);
    GX_SetNumChans((u8)d.chans);
    d.vertex_bytes = wl_gx_shadow_layout_vertex_bytes(layout);
    wl_gx_shadow_fifo(WL_GX_FIFO_LAYOUT, wl_gx_shadow_layout_bytes(d.texgens, d.chans, layout->lit != 0));
    fv_layout_changed(); // (the switch fifoverify: one layout's state in FV_LAYOUT_EVERY read back)
    wl_gx_wii_hang_event('L', layout->indexed | (uint32_t)layout->colors << 16 | (uint32_t)layout->lit << 20 |
                                  (uint32_t)layout->texcoords_projected << 24,
                         layout->texcoords | (uint32_t)layout->texcoords_generated << 8 |
                             (uint32_t)layout->texcoord_s << 16);
    if (!layout->lit) {
        // (a channel the vertex has no colour for, or one whose colour is the register's: its material the
        // register's)
        if ((layout->alpha_scaled & 1u) && layout->colors >= 1 && !(layout->colors_register & 1u)) {
            // (the alpha lit with no light: the vertex's, its material, times the ambient register's)
            GX_SetChanCtrl(GX_COLOR0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
            GX_SetChanCtrl(GX_ALPHA0, GX_ENABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
        } else {
            GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG,
                           layout->colors >= 1 && !(layout->colors_register & 1u) ? GX_SRC_VTX : GX_SRC_REG,
                           GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
        }
        GX_SetChanCtrl(GX_COLOR1A1, GX_DISABLE, GX_SRC_REG,
                       layout->colors >= 2 && !(layout->colors_register & 2u) ? GX_SRC_VTX : GX_SRC_REG,
                       GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    } else {
        lit_channels();
    }
    wl_gx_wii_note_commands();
}

void wl_gx_direct_lighting(const WlGxDirectLighting *lighting) {
    static const GXColor white = {255, 255, 255, 255};
    Mtx normal;
    unsigned n, r;

    bool channels;

    if (d.lighting_known && memcmp(&d.lighting, lighting, sizeof d.lighting) == 0) {
        return;
    }
    // (a lit layout's channels again where the extra lights or the dot products' kind changed)
    channels = d.layout_known && d.layout.lit &&
               (memcmp(d.lighting.extra, lighting->extra, sizeof lighting->extra) != 0 ||
                d.lighting.clamped != lighting->clamped || d.lighting.point != lighting->point);
    d.lighting = *lighting;
    d.lighting_known = true;
    wl_gx_shadow_lighting(lighting); // (its loads counted)
    if (channels) {
        lit_channels();
    }
    for (r = 0; r < 3; r++) {
        normal[r][0] = lighting->normal_matrix[r][0];
        normal[r][1] = lighting->normal_matrix[r][1];
        normal[r][2] = lighting->normal_matrix[r][2];
        normal[r][3] = 0.0f;
    }
    GX_LoadNrmMtxImm(normal, GX_PNMTX0);
    for (n = 0; n < 8; n++) {
        GXLightObj light;
        const float *dir = n < 4 ? lighting->direction[n] : lighting->extra_direction[n - 4];
        const uint8_t *c = n < 4 ? lighting->color[n] : lighting->extra_color[n - 4];
        GXColor color = {c[0], c[1], c[2], c[3]};

        // (an extra light only where a channel adds it)
        if (n >= 4 && !((lighting->extra[0] | lighting->extra[1] | lighting->extra[2] | lighting->extra[3]) &
                        (1u << (n - 4)))) {
            continue;
        }

        if (lighting->point & (1u << n)) {
            // (skinrest: a point light, attenuated by its distance; the angle's attenuation 1)
            const float *p = lighting->position[n], *k = lighting->attenuation[n];

            GX_InitLightPos(&light, p[0], p[1], p[2]);
            GX_InitLightDir(&light, 0.0f, 0.0f, 0.0f);
            GX_InitLightAttn(&light, 1.0f, 0.0f, 0.0f, k[0], k[1], k[2]);
        } else {
            // (a light at infinity: its position far along the direction, as libogc's specular one)
            GX_InitLightPos(&light, dir[0] * 1.0e18f, dir[1] * 1.0e18f, dir[2] * 1.0e18f);
            GX_InitLightDir(&light, 0.0f, 0.0f, 0.0f);
            GX_InitLightAttn(&light, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
        }
        GX_InitLightColor(&light, color);
        GX_LoadLightObj(&light, (u8)(GX_LIGHT0 << n));
    }
    for (n = 0; n < 2; n++) {
        GXColor ambient = {lighting->ambient[n][0], lighting->ambient[n][1], lighting->ambient[n][2],
                           lighting->ambient[n][3]};

        GX_SetChanAmbColor(n == 0 ? GX_COLOR0A0 : GX_COLOR1A1, ambient);
        GX_SetChanMatColor(n == 0 ? GX_COLOR0A0 : GX_COLOR1A1, white);
    }
    d.material_known = 0;
    d.alpha_scale_known = false; // (the ambient register's alpha is the lighting's again)
    wl_gx_wii_note_commands();
}

void wl_gx_direct_alpha_scale(unsigned c, uint8_t alpha) {
    GXColor color = {0, 0, 0, alpha};

    if (c != 0u || (d.alpha_scale_known && d.alpha_scale == alpha)) {
        return;
    }
    d.alpha_scale = alpha;
    d.alpha_scale_known = true;
    GX_SetChanAmbColor(GX_ALPHA0, color); // (the register's alpha alone: its colour stays the lighting's)
    wl_gx_shadow_fifo(WL_GX_FIFO_STATE, WL_GX_FIFO_MATERIAL_BYTES);
    wl_gx_wii_note_commands();
}

void wl_gx_direct_material(unsigned c, uint32_t rgba) {
    GXColor color = {(u8)(rgba >> 24), (u8)(rgba >> 16), (u8)(rgba >> 8), (u8)rgba};

    if (c > 1u || ((d.material_known & (1u << c)) && d.material[c] == rgba)) {
        return;
    }
    d.material[c] = rgba;
    d.material_known |= (uint8_t)(1u << c);
    GX_SetChanMatColor(c == 0 ? GX_COLOR0A0 : GX_COLOR1A1, color);
    wl_gx_shadow_fifo(WL_GX_FIFO_STATE, WL_GX_FIFO_MATERIAL_BYTES);
    wl_gx_wii_note_commands();
}

static void send_tex_arrays(void);

// ---- the FIFO read back (wl_gx_direct_fifo_verify: the switch "fifoverify") --------------------------------
//
// One indexed primitive in `every`: its bytes as its writer meant them (gx_fifo_verify.h) recorded beside the
// pipe's stores; at its end a token sent (GX_Flush: the gather pipe's last bytes out) and waited for here (no
// waiting work, the guest's lock kept), then the ring's bytes from the PI's write pointer before its command
// to the one after the token read through the uncached mirror (what the GPU read: the ring is cached memory
// the processor never writes, a cached read could return a line of a lap before) and compared. Also each of
// its first vertices' position element, read cached and uncached: a line written and not yet flushed (dcbf)
// differs, the GPU having read the old bytes. Off: one branch a primitive and one a call of vertices.
// The commands before the primitive in the window (GX_Begin's state: the CP's descriptor and formats, the XF's
// matrix indices, input counts and coordinate generators, BP's counts) are decoded (gx_fifo_decode.h) and the
// rules checked on what they show and on the primitive drawn with it: matrix indices whose rows pass 63, a
// generator reading an input the vertex does not send, the descriptor's counts against XF's, BP's against XF's.
// Besides one primitive in `every`, the first indexed primitive after one layout change in FV_LAYOUT_EVERY, so
// that each layout's state (sent when it changes) is looked at.
#define FV_PI_REG(off) (*(volatile uint32_t *)(0xCC003000u + (off)))
#define FV_PI_BASE 0x0Cu
#define FV_PI_END 0x10u
#define FV_PI_WRITE 0x14u
#define FV_WINDOW 4096u    // the ring's bytes read from the write pointer before the command
#define FV_WAIT_US 500000u // the token's wait at most
#define FV_LOGGED 4u       // findings logged in full (then counted)
#define FV_ZERO_LOGGED 16u // primitives of no vertices logged in full besides
#define FV_LAYOUT_EVERY 8u // layout changes: the first primitive after one in this many read back too

static struct {
    uint32_t every, countdown;
    bool on; // the primitive under way is being recorded
    uint32_t start, draw;
    uint16_t indexed;
    // the position's array as last set (array_register)
    const void *position;
    uint32_t position_stride;
    uint32_t checked, matched, differed, missing, unknown, skipped, dirty, timeouts, next_summary;
    unsigned logged, dirty_logged;
    // the layout changes counted down to the next read back after one; the rules broken (gx_fifo_decode.h)
    uint32_t layouts, layout_due, rules_broken, rule_count[WL_GX_RULES];
    unsigned rules_logged, zero_logged;
    WlGxFifoRecord rec;
    // every indexed primitive's reach (fv_bounds): each slot's array as last set, the primitive's largest index
    const void *array[12];
    uint32_t array_stride[12];
    uint32_t most, bounds_checked, bounds_broken, bounds_next;
    unsigned bounds_logged;
    uint8_t window[FV_WINDOW] __attribute__((aligned(32)));
} fv;

// The switch fifoverify: every indexed primitive's arrays, each from its base to its largest index's element
// (index * stride + the element's bytes), inside MEM1 or MEM2 below IOS's part (0x933E0000 on: a GPU read there
// is a bus hang), as the CP's base register takes it: GX's physical address, the pointer less its mirror bits
// (GX_SetArray's MEM_VIRTUAL_TO_PHYSICAL; gx_reach.h), from a pointer in a BAT view
static void fv_bounds(void) {
    unsigned slot;

    for (slot = 0; slot < 12u; slot++) {
        uintptr_t base = (uintptr_t)fv.array[slot], last;
        bool in_view;
        uint32_t gx = wl_gx_reach_gx_address((uint32_t)base, &in_view);

        if (d.desc.input[slot] != GX_INDEX16 && d.desc.input[slot] != GX_INDEX8) {
            continue;
        }
        last = base + (uintptr_t)fv.most * fv.array_stride[slot] + 4u * d.desc.words[slot] - 1u;
        fv.bounds_checked++;
        if (base != 0 && last >= base && in_view &&
            (wl_gx_reach_check(wl_gx_reach_map(), gx, (uint64_t)(last - base) + 1u, NULL) & WL_GX_REACH_OUTSIDE) == 0) {
            continue;
        }
        fv.bounds_broken++;
        if (fv.bounds_logged++ < FV_LOGGED) {
            WL_LOG_E("FIFOVERIFY",
                     "draw %u slot %u: index %u * %u + %u bytes from %08x reads to %08x, outside MEM1 and MEM2 below "
                     "IOS's part",
                     (unsigned)d.stats.draws, slot, (unsigned)fv.most, (unsigned)fv.array_stride[slot],
                     4u * d.desc.words[slot], (unsigned)base, (unsigned)last);
        }
    }
    if (fv.bounds_checked >= fv.bounds_next) {
        fv.bounds_next = fv.bounds_next < 100000u ? fv.bounds_next * 10u : fv.bounds_next + 100000u;
        WL_LOG_I("FIFOVERIFY", "%u indexed arrays' reach checked: %u outside MEM1 and MEM2 below IOS's part",
                 (unsigned)fv.bounds_checked, (unsigned)fv.bounds_broken);
    }
}

// (the indices of a primitive, while fifoverify is on: its largest)
static inline void fv_most(const uint32_t *indices, uint32_t base, uint32_t first, uint32_t n) {
    uint32_t v;

    for (v = 0; v < n; v++) {
        uint32_t index = indices != NULL ? indices[first + v] - base : first + v;

        fv.most = index > fv.most ? index : fv.most;
    }
}

void wl_gx_direct_fifo_verify(uint32_t every) {
    fv.every = every;
    fv.countdown = every;
    fv.next_summary = 1;
    fv.bounds_next = 1;
    // (and the reach of every texture, TLUT load and EFB copy: gx_reach.h)
    wl_gx_reach_arm(every != 0);
    gr_arm(every != 0); // (and the GX rules: every command the FIFO carries)
    if (every != 0) {
        WL_LOG_I("FIFOVERIFY", "on: 1 indexed primitive in %u read back from the FIFO and compared", (unsigned)every);
    }
}

void wl_gx_direct_rules(bool on) {
    gr_arm(on);
}

static void fv_hex(const char *what, const uint8_t *bytes, uint32_t from, uint32_t to, uint32_t have) {
    static const char hex[] = "0123456789abcdef";
    char line[3 * 64 + 1];
    uint32_t i, n = 0;

    for (i = from; i < to && i < have && n + 4u < sizeof line; i++) {
        line[n++] = hex[bytes[i] >> 4];
        line[n++] = hex[bytes[i] & 15u];
        if ((i - from) % 4u == 3u) {
            line[n++] = ' ';
        }
    }
    line[n] = '\0';
    WL_LOG_E("FIFOVERIFY", "  %s +%u: %s", what, (unsigned)from, line);
}

// (before GX_Begin's command, the primitive one of those read back: its write pointer and its record begun)
static void fv_arm(uint8_t command, uint32_t count) {
    bool due = --fv.countdown == 0;

    if (!due && !fv.layout_due) {
        return;
    }
    if (due) {
        fv.countdown = fv.every;
    }
    fv.layout_due = false;
    fv.on = true;
    fv.start = FV_PI_REG(FV_PI_WRITE) & 0x03FFFFE0u;
    fv.draw = d.stats.draws;
    fv.indexed = d.layout.indexed;
    wl_gx_fifo_record_begin(&fv.rec, command, (uint16_t)count);
}

// the first vertices' position elements, cached against memory
static void fv_dirty(void) {
    uintptr_t base = (uintptr_t)fv.position;
    uint32_t stride = fv.position_stride < 64u ? fv.position_stride : 64u;
    unsigned v, i;

    if (!(fv.indexed & (1u << WL_GX_DIRECT_ARRAY_POSITION)) || base == 0 || stride == 0) {
        return;
    }
    if (!((base >= 0x80000000u && base < 0x81800000u) || (base >= 0x90000000u && base < 0x94000000u))) {
        if (fv.dirty_logged++ < FV_LOGGED) {
            WL_LOG_E("FIFOVERIFY", "draw %u: the position's array %08x is not in MEM1 or MEM2's cached mirror",
                     (unsigned)fv.draw, (unsigned)base);
        }
        return;
    }
    for (v = 0; v < fv.rec.indices; v++) {
        const uint8_t *cached = (const uint8_t *)(base + (uintptr_t)fv.rec.index[v] * fv.position_stride);
        const volatile uint8_t *memory = (const volatile uint8_t *)(((uintptr_t)cached & 0x1FFFFFFFu) | 0xC0000000u);
        uint8_t c[64], m[64];

        for (i = 0; i < stride; i++) {
            c[i] = cached[i];
            m[i] = memory[i];
        }
        for (i = 0; i < stride && c[i] == m[i]; i++) {
        }
        if (i == stride) {
            continue;
        }
        fv.dirty++;
        if (fv.dirty_logged++ < FV_LOGGED) {
            WL_LOG_E("FIFOVERIFY",
                     "draw %u: index %u's position (%08x, stride %u) is not in memory as the processor has it "
                     "(+%u differs: a line written and not flushed, the GPU read the old bytes)",
                     (unsigned)fv.draw, (unsigned)fv.rec.index[v], (unsigned)(uintptr_t)cached,
                     (unsigned)fv.position_stride, i);
            fv_hex("cached", c, 0, stride, stride);
            fv_hex("memory", m, 0, stride, stride);
        }
        return; // (one a primitive)
    }
}

static void fv_layout_changed(void) {
    if (__builtin_expect(fv.every != 0, 0) && ++fv.layouts % FV_LAYOUT_EVERY == 0) {
        fv.layout_due = true;
    }
}

static uint32_t fv_vertex_bytes(void *user, uint32_t at, unsigned format) {
    (void)user;
    (void)at;
    return format == (unsigned)DIRECT_FORMAT ? d.vertex_bytes : 0u;
}

// (the window's commands from its first command boundary to the primitive's; logged: the CP's, the XF's and BP's
// generation mode, at most 24)
static uint32_t fv_decode(uint32_t start, uint32_t primitive_at, uint32_t bytes, bool log) {
    WlGxDecode s;
    WlGxCmd c;
    uint32_t at, got, rules = 0, shown = 0;
    char text[96];

    wl_gx_fifo_decode_init(&s);
    s.vertex_bytes = fv_vertex_bytes;
    for (at = start; at <= primitive_at && at < bytes; at += got) {
        got = wl_gx_fifo_decode_one(&s, fv.window, bytes, at, &c);
        rules |= c.rules;
        if (log && shown < 24u && c.kind != WL_GX_CMD_NOP && (c.kind != WL_GX_CMD_BP || c.reg == 0x00u)) {
            wl_gx_fifo_cmd_text(&c, text, sizeof text);
            WL_LOG_E("FIFOVERIFY", "  +%u %s", (unsigned)c.at, text);
            shown++;
        }
        if (got == 0) {
            break; // (the primitive cut by the window's end: its rules are in c's)
        }
    }
    return rules;
}

// the commands before the primitive and the primitive, decoded; the rules they break counted, the first few
// logged with the window's commands
static void fv_rules(uint32_t primitive_at, uint32_t bytes) {
    WlGxDecode s;
    uint32_t start, rules, bit;

    wl_gx_fifo_decode_init(&s);
    s.vertex_bytes = fv_vertex_bytes;
    start = wl_gx_fifo_decode_sync(&s, fv.window, primitive_at + 3u <= bytes ? primitive_at + 3u : bytes, 0, NULL);
    rules = fv_decode(start, primitive_at, bytes, false);
    if (rules == 0) {
        return;
    }
    fv.rules_broken++;
    for (bit = 0; bit < WL_GX_RULES; bit++) {
        fv.rule_count[bit] += (rules >> bit) & 1u;
    }
    // (a primitive of no vertices, which no writer sends, logged in full up to FV_ZERO_LOGGED: an error each)
    if (fv.rules_logged++ < FV_LOGGED || ((rules & WL_GX_RULE_ZERO_COUNT) && fv.zero_logged++ < FV_ZERO_LOGGED)) {
        WL_LOG_E("FIFOVERIFY", "draw %u (indexed %04x, its command at +%u of %08x): the state sent with it breaks a "
                               "rule; the commands from +%u:",
                 (unsigned)fv.draw, fv.indexed, (unsigned)primitive_at, (unsigned)fv.start, (unsigned)start);
        (void)fv_decode(start, primitive_at, bytes, true);
    }
}


// (after GX_End: the token, the bytes read back, the verdict)
static void fv_check(void) {
    uint32_t token, base, end, stop, bytes, i, want;
    uint64_t t0;
    WlGxFifoMatch match;

    fv.on = false;
    if (fv.rec.unknown) {
        fv.unknown++;
        return;
    }
    token = wl_gx_wii_mark_token(); // (GX_Flush with it)
    t0 = gettime();
    while ((uint16_t)(GX_GetDrawSync() - (uint16_t)token) >= 0x8000u) {
        if (ticks_to_microsecs(diff_ticks(t0, gettime())) > FV_WAIT_US) {
            fv.timeouts++;
            break;
        }
    }
    base = FV_PI_REG(FV_PI_BASE) & 0x03FFFFE0u;
    end = (FV_PI_REG(FV_PI_END) & 0x03FFFFE0u) + 32u;
    stop = FV_PI_REG(FV_PI_WRITE) & 0x03FFFFE0u;
    if (stop < fv.start || fv.start < base || stop > end || end > 0x01800000u) {
        fv.skipped++; // (the ring began again in between: not looked at)
        return;
    }
    bytes = stop - fv.start < FV_WINDOW ? stop - fv.start : FV_WINDOW;
    for (i = 0; i < bytes; i += 4u) {
        uint32_t w = *(const volatile uint32_t *)(0xC0000000u | (fv.start + i));

        fv.window[i] = (uint8_t)(w >> 24);
        fv.window[i + 1u] = (uint8_t)(w >> 16);
        fv.window[i + 2u] = (uint8_t)(w >> 8);
        fv.window[i + 3u] = (uint8_t)w;
    }
    fv.checked++;
    match = wl_gx_fifo_find(&fv.rec, fv.window, bytes);
    if (match.verdict != WL_GX_FIFO_NOT_FOUND) {
        fv_rules(match.at, bytes);
    }
    if (match.verdict == WL_GX_FIFO_MATCH) {
        fv.matched++;
    } else {
        static const char *const said[] = {"matched", "differs", "has no such command", "ends early"};

        if (match.verdict == WL_GX_FIFO_NOT_FOUND) {
            fv.missing++;
        } else {
            fv.differed++;
        }
        if (fv.logged++ < FV_LOGGED) {
            uint32_t from = match.first_difference > 8u ? (match.first_difference - 8u) & ~3u : 0u;

            want = fv.rec.count < WL_GX_FIFO_VERIFY_BYTES ? fv.rec.count : WL_GX_FIFO_VERIFY_BYTES;
            WL_LOG_E("FIFOVERIFY",
                     "draw %u (primitive %02x, %u vertices, indexed %04x, %u bytes): the FIFO %s at %08x, "
                     "from byte %u (read %08x..%08x)",
                     (unsigned)fv.draw, fv.rec.byte[0], (unsigned)(fv.rec.byte[1] << 8 | fv.rec.byte[2]),
                     fv.indexed, (unsigned)fv.rec.count, said[match.verdict], (unsigned)(fv.start + match.at),
                     (unsigned)match.first_difference, (unsigned)fv.start, (unsigned)(fv.start + bytes));
            if (match.verdict == WL_GX_FIFO_NOT_FOUND) {
                fv_hex("meant", fv.rec.byte, 0, 24, want);
                fv_hex("read ", fv.window, 0, 32, bytes);
            } else {
                fv_hex("meant", fv.rec.byte, from, from + 24u, want);
                fv_hex("read ", fv.window + match.at, from, from + 24u, bytes - match.at);
            }
        }
    }
    fv_dirty();
    if (fv.checked == fv.next_summary) {
        fv.next_summary = fv.next_summary < 100000u ? fv.next_summary * 10u : fv.next_summary + 100000u;
        WL_LOG_I("FIFOVERIFY",
                 "%u read back: %u matched, %u differ, %u not found; %u vertices not in memory; skipped %u (ring "
                 "wrapped) %u (unrecorded vertices); %u token waits timed out; %u broke a rule of the state sent "
                 "(%u layout changes)",
                 (unsigned)fv.checked, (unsigned)fv.matched, (unsigned)fv.differed, (unsigned)fv.missing,
                 (unsigned)fv.dirty, (unsigned)fv.skipped, (unsigned)fv.unknown, (unsigned)fv.timeouts,
                 (unsigned)fv.rules_broken, (unsigned)fv.layouts);
        if (fv.rules_broken != 0) {
            unsigned bit;

            for (bit = 0; bit < WL_GX_RULES; bit++) {
                if (fv.rule_count[bit] != 0) {
                    WL_LOG_E("FIFOVERIFY", "  rule %s broken by %u", wl_gx_fifo_rule_name(bit),
                             (unsigned)fv.rule_count[bit]);
                }
            }
        }
    }
}

// ---- the GX rules (gx_rules.h), armed with fifoverify ---------------------------------------------------------
//
// Every command the FIFO carries, whoever wrote it (this layer, gx_wii.c, the targets, libogc's own state), read
// from the ring behind the PI's write pointer through the cached view (each span invalidated first: the processor
// never stores into the ring, the gather pipe writes memory) and fed to the rules (gx_rules.h), which skip vertex
// data by its size and so read only the commands' lines. The feed starts at a frame's start right after a token
// (its BP 0x47 write found behind the write pointer once the GPU passed it: a command boundary) and starts again
// there after a command it could not read (out of step, or a primitive of a format not yet seen). A primitive's
// end looks at the write pointer (one uncached read) and feeds once GR_PUMP_BYTES are written; a frame's start
// feeds what is left. Logs: a rule's first cases as they come ("[E][GXRULES] <rule>: draw N frame F (FIFO
// <address>): BP|CP|XF|PRIM <register> = <value>; <source>"), a summary every GR_SUMMARY_S seconds.
#define GR_PUMP_BYTES 0x10000u // written since the last feed: fed at a primitive's end
#define GR_FIND 256u           // the bytes behind the write pointer searched for the start's token
#define GR_CARRY 160u          // a command cut by the ring's end and the ring start's bytes, together
#define GR_SUMMARY_S 10u

static struct {
    bool armed, started;
    uint32_t pos, base, end; // the next byte to feed; the ring (GX's addresses)
    uint32_t starts, missed, pumps;
    uint64_t spent, window_spent, next_summary, window_start;
    uint64_t window_commands, window_bytes;
    uint32_t window_primitives, window_frames;
    WlGxRules rules;
    uint8_t carry[GR_CARRY];
} gr;

// The lists of the frame under way, summed at their calls and again as the next frame starts. A list whose bytes
// changed in between was written over while the GPU may still have had it to read.
#define GR_CALLS 16384u
static struct {
    struct {
        uint32_t address, bytes, sum;
    } *call;
    uint32_t n, lost, checked, changed;
} grl;

static uint32_t gr_sum(uint32_t address, uint32_t bytes) {
    const uint32_t *p = (const uint32_t *)(uintptr_t)(0x80000000u | address);
    uint32_t i, sum = 0;

    for (i = 0; i < bytes / 4u; i++) {
        sum = (sum << 5 | sum >> 27) ^ p[i];
    }
    return sum;
}

static void gr_lists_check(void) {
    uint32_t i;

    for (i = 0; i < grl.n; i++) {
        grl.checked++;
        if (gr_sum(grl.call[i].address, grl.call[i].bytes) != grl.call[i].sum && grl.changed++ < 12u) {
            WL_LOG_E("GXRULES", "list-changed: %08x, %u bytes, call %u of %u in its frame",
                     (unsigned)grl.call[i].address, (unsigned)grl.call[i].bytes, (unsigned)i, (unsigned)grl.n);
        }
    }
    grl.n = 0;
}

// a display list where the processor sees it: lists lie in memory the processor wrote through its cache
static const uint8_t *gr_list(uint32_t address, uint32_t bytes) {
    if (address + bytes > 0x01800000u && (address < 0x10000000u || address + bytes > 0x14000000u)) {
        return NULL;
    }
    return (const uint8_t *)(uintptr_t)(0x80000000u | address);
}

static void gr_arm(bool on) {
    if (on && !gr.armed) {
        wl_gx_rules_init(&gr.rules);
        gr.rules.list = gr_list;
        gr.started = false;
        gr.next_summary = 0;
    }
    gr.armed = on;
}

// the ring's bytes [from, to) fed (from <= to, inside the ring)
static uint32_t gr_span(uint32_t from, uint32_t to) {
    uint8_t *p = (uint8_t *)(uintptr_t)(0x80000000u | from);

    if (to <= from) {
        return 0;
    }
    DCInvalidateRange(p, to - from);
    return wl_gx_rules_feed(&gr.rules, p, to - from, from);
}

// after a token the GPU passed: its BP 0x47 write behind the write pointer, the feed's start right after it
static void gr_start(void) {
    uint32_t token, wp, from, at;
    uint64_t t0;
    const uint8_t *p;

    gr.starts++;
    token = wl_gx_wii_mark_token() & 0xFFFFu; // (GX_SetDrawSync: BP 0x48 and 0x47 with it, GX_Flush)
    t0 = gettime();
    while ((uint16_t)(GX_GetDrawSync() - (uint16_t)token) >= 0x8000u) {
        if (ticks_to_microsecs(diff_ticks(t0, gettime())) > FV_WAIT_US) {
            gr.missed++;
            return;
        }
    }
    gr.base = FV_PI_REG(FV_PI_BASE) & 0x03FFFFE0u;
    gr.end = (FV_PI_REG(FV_PI_END) & 0x03FFFFE0u) + 32u;
    wp = FV_PI_REG(FV_PI_WRITE) & 0x03FFFFE0u;
    if (gr.end > 0x01800000u || wp < gr.base || wp > gr.end) {
        gr.missed++; // (a ring outside MEM1: not read)
        return;
    }
    from = wp - gr.base > GR_FIND ? wp - GR_FIND : gr.base;
    p = (const uint8_t *)(uintptr_t)(0x80000000u | from);
    DCInvalidateRange((void *)(uintptr_t)p, wp - from);
    for (at = wp - from; at >= 5u; at--) {
        const uint8_t *q = p + at - 5u;

        if (q[0] == 0x61u && q[1] == 0x47u && q[2] == 0x00u && q[3] == (uint8_t)(token >> 8) &&
            q[4] == (uint8_t)token) {
            gr.pos = from + at;
            gr.started = true;
            wl_gx_rules_restart(&gr.rules);
            return;
        }
    }
    gr.missed++; // (the token's bytes not in the window: the next frame tries again)
}

static void gr_summary(uint64_t now) {
    char text[512];
    uint64_t window = diff_ticks(gr.window_start, now);
    const WlGxRules *r = &gr.rules;

    if (gr.next_summary != 0) {
        uint32_t us = (uint32_t)ticks_to_microsecs(gr.window_spent), frames = r->frames - gr.window_frames;

        WL_LOG_I("GXRULES",
                 "%u s: %u commands, %u primitives, %u frames, %u KB fed (%u feeds); cost %u us (%u.%02u%% of the "
                 "time, %u us a frame); in all %u draws broke a rule, %u out of step, %u of a format not seen, %u "
                 "starts (%u missed), %u display lists followed, %u not",
                 (unsigned)ticks_to_secs(window), (unsigned)(r->commands - gr.window_commands),
                 (unsigned)(r->primitives - gr.window_primitives), (unsigned)frames,
                 (unsigned)((r->bytes - gr.window_bytes) >> 10), (unsigned)gr.pumps, (unsigned)us,
                 (unsigned)(window != 0 ? gr.window_spent * 100u / window : 0u),
                 (unsigned)(window != 0 ? gr.window_spent * 10000u / window % 100u : 0u),
                 (unsigned)(frames != 0 ? us / frames : 0u), (unsigned)r->broken_draws,
                 (unsigned)r->count[WL_GXR_OUT_OF_STEP], (unsigned)r->unknown_size, (unsigned)gr.starts,
                 (unsigned)gr.missed, (unsigned)r->lists, (unsigned)r->calls);
        // (not rules: texture memory's regions as a cache, GX.pdf 8.6.2 p75; the images tmem-alias kept)
        WL_LOG_I("GXRULES", "  TMEM: %u draws read a map whose level 0 is larger than its region (legal, a cache), "
                            "%u images read since the last invalidation, %u not kept (table full)",
                 (unsigned)r->region_short_draws, (unsigned)r->image_count, (unsigned)r->images_lost);
        wl_gx_rules_counts_text(r, text, sizeof text);
        if (wl_gx_rules_broken(r) != 0) {
            WL_LOG_E("GXRULES", "  broken (draws, or commands): %s", text);
        } else {
            WL_LOG_I("GXRULES", "  broken: none");
        }
        WL_LOG_I("GXRULES", "  texture flushes in all: %u imask, %u GXTexModeSync", (unsigned)r->tex_flushes,
                 (unsigned)r->tex_syncs);
        WL_LOG_I("GXRULES", "  lists read again a frame on: %u, %u changed, %u not kept", (unsigned)grl.checked,
                 (unsigned)grl.changed, (unsigned)grl.lost);
    }
    gr.next_summary = now + secs_to_ticks(GR_SUMMARY_S);
    gr.window_start = now;
    gr.window_spent = 0;
    gr.pumps = 0;
    gr.window_commands = r->commands;
    gr.window_bytes = r->bytes;
    gr.window_primitives = r->primitives;
    gr.window_frames = r->frames;
}

// the ring from the feed's position to the write pointer (across its end with the carry), once `least` is written
static void gr_pump(uint32_t least) {
    uint32_t wp = FV_PI_REG(FV_PI_WRITE) & 0x03FFFFE0u, ahead, used, tail, head, took;
    uint64_t t0, t1;

    if (!gr.started || wp < gr.base || wp > gr.end) {
        return;
    }
    ahead = wp >= gr.pos ? wp - gr.pos : (gr.end - gr.pos) + (wp - gr.base);
    if (ahead < least || ahead == 0) {
        return;
    }
    t0 = gettime();
    gr.pumps++;
    if (wp >= gr.pos) {
        gr.pos += gr_span(gr.pos, wp);
    } else {
        used = gr_span(gr.pos, gr.end);
        tail = gr.end - gr.pos - used;
        if (!gr.rules.in_step) {
            gr.pos += used;
        } else if (tail == 0) {
            gr.pos = gr.base + gr_span(gr.base, wp);
        } else if (tail > GR_CARRY / 2u) {
            gr.rules.in_step = false; // (longer than any command: not a command)
        } else {
            head = wp - gr.base < GR_CARRY - tail ? wp - gr.base : GR_CARRY - tail;
            memcpy(gr.carry, (const uint8_t *)(uintptr_t)(0x80000000u | (gr.pos + used)), tail);
            DCInvalidateRange((void *)(uintptr_t)(0x80000000u | gr.base), head);
            memcpy(gr.carry + tail, (const uint8_t *)(uintptr_t)(0x80000000u | gr.base), head);
            took = wl_gx_rules_feed(&gr.rules, gr.carry, tail + head, gr.pos + used);
            if (took < tail) {
                gr.pos += used + took; // (still cut: the write pointer only just past the ring's start)
            } else {
                gr.pos = gr.base + (took - tail);
                if (gr.rules.in_step) {
                    gr.pos += gr_span(gr.pos, wp);
                }
            }
        }
    }
    if (!gr.rules.in_step) {
        gr.started = false; // (the next frame's start begins again after a token)
    }
    t1 = gettime();
    gr.spent += diff_ticks(t0, t1);
    gr.window_spent += diff_ticks(t0, t1);
    if (t1 >= gr.next_summary) {
        gr_summary(t1);
    }
}

void wl_gx_wii_rules_list(const void *list, uint32_t bytes) {
    if (__builtin_expect(!gr.armed || fv.every != 0, 1)) {
        return;
    }
    if (grl.call == NULL) {
        grl.call = malloc(GR_CALLS * sizeof *grl.call);
    }
    if (grl.call != NULL && grl.n < GR_CALLS) {
        const uint32_t address = (uint32_t)(uintptr_t)list & 0x3FFFFFFFu;

        grl.call[grl.n].address = address;
        grl.call[grl.n].bytes = bytes;
        grl.call[grl.n++].sum = gr_sum(address, bytes);
    } else {
        grl.lost++;
    }
    gr_pump(GR_PUMP_BYTES / 16u);
}

void wl_gx_wii_rules_frame(void) {
    if (__builtin_expect(!gr.armed, 1)) {
        return;
    }
    gr_lists_check();
    if (gr.started) {
        gr_pump(1u);
    }
    if (!gr.started) {
        uint64_t t0 = gettime();

        gr_start();
        gr.window_spent += diff_ticks(t0, gettime());
        if (gr.next_summary == 0) {
            gr_summary(gettime());
            WL_LOG_I("GXRULES", "on: every FIFO command checked against GX's rules (gx_rules.h), a summary every %u s",
                     GR_SUMMARY_S);
        }
    }
}

static inline void emit(const WlGxDirectVertex *v) {
    unsigned n;

    if (d.layout.matrix_index) {
        GX_MatrixIndex1x8(v->matrix); // (the matrix palette's: gx_direct.h)
        if (d.layout.texcoords_normal_sphere) {
            GX_MatrixIndex1x8(v->texmatrix); // (approxskin: the sphere map's texture matrix)
        }
    }
    // (an indexed attribute sends its index: the vertex's element 0)
    if (d.layout.indexed & (1u << WL_GX_DIRECT_ARRAY_POSITION)) {
        GX_Position1x16(0);
    } else {
        GX_Position3f32(v->position[0], v->position[1], v->position[2]);
    }
    if ((d.layout.lit || d.layout.texcoords_projected) && (d.layout.indexed & (1u << WL_GX_DIRECT_ARRAY_NORMAL))) {
        // (the normal, or the normal, binormal and tangent, at one index)
        GX_Normal1x16(0);
    } else if (d.layout.lit) {
        GX_Normal3f32(v->normal[0], v->normal[1], v->normal[2]);
    }
    if (d.layout.texcoords_projected && !(d.layout.indexed & (1u << WL_GX_DIRECT_ARRAY_NORMAL))) {
        unsigned sent = d.layout.lit ? 1u : 0u;

        // (the projected coordinates as the normal, or normal, binormal and tangent)
        for (n = 0; n < 8; n++) {
            if (d.layout.texcoords_projected & (1u << n)) {
                GX_Normal3f32(v->texcoord[n][0], v->texcoord[n][1], v->texcoord_q[n]);
                sent++;
            }
        }
        for (; d.projected > 1u && sent < 3u; sent++) {
            GX_Normal3f32(0.0f, 0.0f, 0.0f);
        }
    }
    for (n = 0; n < d.layout.colors && n < 2; n++) {
        if (d.layout.colors_register & (1u << n)) {
            continue;
        }
        if (d.layout.indexed & (1u << (WL_GX_DIRECT_ARRAY_COLOR0 + n))) {
            GX_Color1x16(0);
        } else {
            GX_Color4u8(v->color[n][0], v->color[n][1], v->color[n][2], v->color[n][3]);
        }
    }
    for (n = 0; n < 8; n++) {
        if (!(d.layout.texcoords & (1u << n))) {
            continue;
        }
        if (d.layout.indexed & (1u << (WL_GX_DIRECT_ARRAY_TEXCOORD0 + n))) {
            GX_TexCoord1x16(0);
        } else if (d.layout.texcoord_s & (1u << n)) {
            GX_TexCoord1f32(v->texcoord[n][0]);
        } else {
            GX_TexCoord2f32(v->texcoord[n][0], v->texcoord[n][1]);
        }
    }
}

// dlist: the recording under way (gx_direct_list.h: wl_gx_direct_list_begin to _end; off: the FIFO's)
static WlGxListRec rec;

// The state a primitive is sent after, a primitive's and a display list's call's (dlist): a bisection's leaving out
// (false), a coordinate's array, the event `kind` (a, b) noted, the maps' loads, a token put off, the transform unit's
// flush strip (*flush: sent)
static inline __attribute__((always_inline)) bool primitive_state(char kind, uint32_t a, uint32_t b, bool *flush) {
    uint32_t i;

    if (d.bisect_on && d.bisect.max_draws != 0 && d.frame_draws++ >= d.bisect.max_draws) {
        return false; // (left out: its vertices go nowhere)
    }
    if (d.bisect_on && d.bisect.vtx_inval) {
        GX_InvVtxCache();
    }
    if (d.tex_arrays_due != 0) {
        send_tex_arrays(); // (wl_gx_direct_array's)
    }
    // (noted before its commands: a fence's token put off, the flush, the state GX_Begin sends, the primitive)
    wl_gx_wii_hang_event(kind, a, b);
    wl_tev_maps_follow(); // (the stages read the maps their textures went to: gx_shadow.h)
    tex_flush_before_primitive(); // (the maps' loads since the last primitive in effect for this one)
    wl_gx_wii_token_due();
#ifdef WL_GX_CHECK
    check_draw();
#endif
    if (wl_gx_flush_wii_safe() && wl_gx_shadow_raster_written()) {
        wl_gx_direct_flush_after(); // (raster state since the last primitive: the flush's safe mode, gx_direct.h)
    }
    *flush = wl_gx_flush_wii_take();
    if (*flush) {
        GX_Begin(GX_TRIANGLESTRIP, DIRECT_FORMAT, XF_FLUSH_VERTICES);
        if (d.vertex_bytes != 0u && d.vertex_bytes < 256u) {
            // (zeros, a word at a time and then bytes, as gx_flush_wii.c's: all one point, which draws nothing.
            // A vertex's bytes are the layout's, the FIFO's model and fifoverify's; emit() asks the layout a
            // dozen questions for each of the eight vertices, at every state change of a few hundred a frame)
            for (i = d.vertex_bytes * XF_FLUSH_VERTICES; i >= 4u; i -= 4u) {
                wgPipe->U32 = 0u;
            }
            for (; i != 0u; i--) {
                wgPipe->U8 = 0u;
            }
        } else {
            static const WlGxDirectVertex zero;

            for (i = 0; i < XF_FLUSH_VERTICES; i++) {
                emit(&zero);
            }
        }
        GX_End();
        wl_gx_flush_wii_count();
        wl_gx_wii_hang_event('X', 0, 0);
    }
    return true;
}

void wl_gx_direct_primitive_begin(WlGxDirectPrim prim, uint32_t count) {
    static const u8 prims[] = {GX_POINTS,    GX_LINES,         GX_LINESTRIP, GX_TRIANGLES,
                               GX_TRIANGLESTRIP, GX_TRIANGLEFAN, GX_QUADS};
    bool flush;

    if (__builtin_expect(rec.on, 0)) {
        wl_gx_list_rec_primitive(&rec, prim, count); // (dlist: into the list, nothing sent)
        return;
    }
    d.in_primitive = false;
    if (count == 0 || count > 65535u || (unsigned)prim >= sizeof prims || !d.layout_known) {
        wl_gx_fb(WL_GX_FB_DIRECT_DRAW_REFUSED); // (gx_fallback.h)
        return;
    }
    if (!primitive_state('P', (d.vertex_bytes < 256u ? d.vertex_bytes : 0u) << 24 | (uint32_t)prim << 16 | count,
                         d.stats.draws, &flush)) {
        return;
    }
    if (__builtin_expect(fv.every != 0, 0) && d.layout.indexed != 0) {
        fv_arm((uint8_t)(prims[prim] | DIRECT_FORMAT), count); // (the switch fifoverify)
        fv.most = 0;
    }
    GX_Begin(prims[prim], DIRECT_FORMAT, (u16)count);
    // (the flush's strip counted with the primitive: of its state, in its batch)
    wl_gx_shadow_fifo(WL_GX_FIFO_VERTEX, 3u + count * d.vertex_bytes +
                                             (flush ? 3u + XF_FLUSH_VERTICES * d.vertex_bytes : 0u));
    d.in_primitive = true;
    d.stats.draws++;
    d.stats.vertices += count;
}

void wl_gx_direct_vertex(const WlGxDirectVertex *vertex) {
    rec.failed |= rec.on; // (dlist: a list takes indexed vertices alone)
    if (d.in_primitive) {
        fv.rec.unknown |= fv.on; // (not recorded: the primitive not compared)
        emit(vertex);
    }
}

void wl_gx_direct_vertex_words(const uint32_t *words, uint32_t count) {
    rec.failed |= rec.on; // (dlist: a list takes indexed vertices alone)
    if (d.in_primitive) {
        if (__builtin_expect(fv.on, 0)) {
            wl_gx_fifo_record_words(&fv.rec, words, count);
        }
        if (__builtin_expect(d.layout.matrix_index, 0)) {
            // (the matrix palette's index a byte first: gx_direct.h; approxskin: a texture matrix's second)
            if (d.layout.texcoords_normal_sphere) {
                if (d.bisect.pipe32) {
                    wl_gx_pipe_vertices_matrix2(wgPipe, &words, 1, count);
                } else {
                    wl_gx_pipe_vertices_matrix2_64(wgPipe, &words, 1, count);
                }
            } else if (d.bisect.pipe32) {
                wl_gx_pipe_vertices_matrix(wgPipe, &words, 1, count);
            } else {
                wl_gx_pipe_vertices_matrix64(wgPipe, &words, 1, count);
            }
        } else if (d.bisect.pipe32) {
            wl_gx_pipe_words(wgPipe, words, count);
        } else {
            wl_gx_pipe_words64_local(wgPipe, words, count);
        }
    }
}

void wl_gx_direct_vertices_words(const uint32_t *const *vertices, uint32_t n, uint32_t count) {
    rec.failed |= rec.on; // (dlist: a list takes indexed vertices alone)
    if (d.in_primitive) {
        if (__builtin_expect(fv.on, 0)) {
            for (uint32_t v = 0; v < n; v++) {
                wl_gx_fifo_record_words(&fv.rec, vertices[v], count);
            }
        }
        if (__builtin_expect(d.layout.matrix_index, 0)) {
            // (the matrix palette's index a byte first: gx_direct.h; approxskin: a texture matrix's second)
            if (d.layout.texcoords_normal_sphere) {
                if (d.bisect.pipe32) {
                    wl_gx_pipe_vertices_matrix2(wgPipe, vertices, n, count);
                } else {
                    wl_gx_pipe_vertices_matrix2_64(wgPipe, vertices, n, count);
                }
            } else if (d.bisect.pipe32) {
                wl_gx_pipe_vertices_matrix(wgPipe, vertices, n, count);
            } else {
                wl_gx_pipe_vertices_matrix64(wgPipe, vertices, n, count);
            }
        } else if (d.bisect.pipe32) {
            wl_gx_pipe_vertices(wgPipe, vertices, n, count);
        } else {
            wl_gx_pipe_vertices64(wgPipe, vertices, n, count);
        }
    }
}

void wl_gx_direct_vertices_refs(const uint32_t *words, const uint32_t *refs, uint32_t base, uint32_t n,
                                uint32_t count) {
    rec.failed |= rec.on; // (dlist: a list takes indexed vertices alone)
    if (d.in_primitive) {
        if (__builtin_expect(fv.on, 0)) {
            for (uint32_t v = 0; v < n; v++) {
                wl_gx_fifo_record_words(&fv.rec, words + (size_t)(refs[v] - base) * count, count);
            }
        }
        if (__builtin_expect(!d.bisect.refs_old, 1)) {
            // (refs: two vertices an iteration, the pipe's address made in the loop: gx_pipe_words.h)
            if (__builtin_expect(d.layout.matrix_index, 0)) {
                if (d.layout.texcoords_normal_sphere) {
                    if (d.bisect.pipe32) {
                        wl_gx_pipe_refs2_matrix2(wgPipe, words, refs, base, n, count);
                    } else if (!wl_gx_shadow_gxmat_old) {
                        wl_gx_pipe_refs3_matrix2_64(wgPipe, words, refs, base, n, count); // (gxmat: to 24 words)
                    } else {
                        wl_gx_pipe_refs2_matrix2_64(wgPipe, words, refs, base, n, count);
                    }
                } else if (d.bisect.pipe32) {
                    wl_gx_pipe_refs2_matrix(wgPipe, words, refs, base, n, count);
                } else if (!wl_gx_shadow_gxmat_old) {
                    wl_gx_pipe_refs3_matrix64(wgPipe, words, refs, base, n, count); // (gxmat: to 24 words)
                } else {
                    wl_gx_pipe_refs2_matrix64(wgPipe, words, refs, base, n, count);
                }
            } else if (d.bisect.pipe32) {
                wl_gx_pipe_refs2(wgPipe, words, refs, base, n, count);
            } else if (!wl_gx_shadow_gxmat_old) {
                wl_gx_pipe_refs3_64(wgPipe, words, refs, base, n, count); // (gxmat: to 24 words)
            } else {
                wl_gx_pipe_refs2_64(wgPipe, words, refs, base, n, count);
            }
        } else if (__builtin_expect(d.layout.matrix_index, 0)) {
            // (wl_gx_direct_vertices_words's, by reference)
            if (d.layout.texcoords_normal_sphere) {
                if (d.bisect.pipe32) {
                    wl_gx_pipe_refs_matrix2(wgPipe, words, refs, base, n, count);
                } else {
                    wl_gx_pipe_refs_matrix2_64(wgPipe, words, refs, base, n, count);
                }
            } else if (d.bisect.pipe32) {
                wl_gx_pipe_refs_matrix(wgPipe, words, refs, base, n, count);
            } else {
                wl_gx_pipe_refs_matrix64(wgPipe, words, refs, base, n, count);
            }
        } else if (d.bisect.pipe32) {
            wl_gx_pipe_refs(wgPipe, words, refs, base, n, count);
        } else {
            wl_gx_pipe_refs64(wgPipe, words, refs, base, n, count);
        }
    }
}

// a slot's array register (wl_gx_direct_array_slot's numbering)
static void array_register(unsigned slot, const void *data, uint32_t stride) {
    u32 gx_attribute = slot == WL_GX_DIRECT_ARRAY_POSITION ? (u32)GX_VA_POS
                       : slot == WL_GX_DIRECT_ARRAY_NORMAL ? (u32)GX_VA_NRM
                       : slot < WL_GX_DIRECT_ARRAY_TEXCOORD0
                           ? (u32)(GX_VA_CLR0 + slot - WL_GX_DIRECT_ARRAY_COLOR0)
                           : (u32)(GX_VA_TEX0 + slot - WL_GX_DIRECT_ARRAY_TEXCOORD0);

    if (slot == WL_GX_DIRECT_ARRAY_POSITION) {
        fv.position = data; // (the switch fifoverify's look at the vertices)
        fv.position_stride = stride;
    }
    if (slot < 12u) {
        fv.array[slot] = data; // (and its reach: fv_bounds)
        fv.array_stride[slot] = stride;
    }
    if (!wl_gx_shadow_array(slot, data, stride, d.bisect.arrays_always)) {
        return; // (or GX holds it: GX_SetArray's two CP writes sent at every call before; gxarrayall)
    }
    GX_SetArray(gx_attribute, (void *)data, (u8)stride);
    wl_gx_wii_hang_event('A', (uint32_t)(uintptr_t)data, gx_attribute << 8 | stride);
    wl_gx_wii_note_commands();
}

// the indexed coordinates' arrays into their slots' registers, where the coordinate or the layout
// changed (a coordinate the layout does not read by index: kept for one that does)
static void send_tex_arrays(void) {
    unsigned n, due = d.tex_arrays_due;

    d.tex_arrays_due = 0;
    for (n = 0; due != 0 && n < 8u; n++, due >>= 1) {
        unsigned attribute = WL_GX_DIRECT_ARRAY_TEXCOORD0 + n;

        if ((due & 1u) && d.tex_arrays[n].data != NULL && (d.layout.texcoords & (1u << n)) &&
            !(d.layout.texcoords_projected & (1u << n)) && (d.layout.indexed & (1u << attribute))) {
            array_register(wl_gx_direct_array_slot(&d.desc, attribute), d.tex_arrays[n].data, d.tex_arrays[n].stride);
        }
    }
}

void wl_gx_direct_array(unsigned attribute, const void *data, uint32_t stride) {
    if (attribute > WL_GX_DIRECT_ARRAY_NORMAL) {
        return;
    }
    if (attribute >= WL_GX_DIRECT_ARRAY_TEXCOORD0 && attribute < WL_GX_DIRECT_ARRAY_NORMAL) {
        // (a coordinate's slot is the layout's: its register set before the primitive, send_tex_arrays)
        unsigned n = attribute - WL_GX_DIRECT_ARRAY_TEXCOORD0;

        d.tex_arrays[n].data = data;
        d.tex_arrays[n].stride = stride;
        d.tex_arrays_due |= (uint8_t)(1u << n);
        return;
    }
    array_register(attribute, data, stride);
}

void wl_gx_direct_array_words(unsigned attribute, const void *data, uint32_t stride) {
    // (the processor's words are GX's bytes: big-endian)
    wl_gx_direct_array(attribute, data, stride);
}

void wl_gx_direct_vertex_index(uint16_t index, const uint32_t *words, uint32_t count) {
    unsigned i, n;

    rec.failed |= rec.on; // (dlist: a list takes the batches' calls alone)
    if (!d.in_primitive) {
        return;
    }
    if (__builtin_expect(fv.every != 0, 0)) {
        const uint32_t one = index;

        fv_most(&one, 0, 0, 1);
        if (fv.on) {
            wl_gx_fifo_record_vertices_index(&fv.rec, d.order, d.order_count, &one, 0, 1, words, count);
        }
    }
    for (i = 0; i < d.order_count; i++) {
        if (d.order[i] == 0) {
            wgPipe->U16 = index;
            continue;
        }
        for (n = 0; n < d.order[i] && count != 0; n++, count--) {
            wgPipe->U32 = *words++;
        }
    }
}

void wl_gx_direct_vertices_index(const uint32_t *indices, uint32_t base, uint32_t n, const uint32_t *words,
                                 uint32_t count) {
    if (__builtin_expect(rec.on, 0)) {
        wl_gx_list_rec_index(&rec, d.order, d.order_count, indices, base, n, words, count); // (dlist: into the list)
        return;
    }
    if (d.in_primitive) {
        wl_gpu_buffer_sync(); // (a batch's slots made inside the primitive: paid before their indices, platform.h)
        if (__builtin_expect(fv.every != 0, 0)) {
            fv_most(indices, base, 0, n);
            if (fv.on) {
                wl_gx_fifo_record_vertices_index(&fv.rec, d.order, d.order_count, indices, base, n, words, count);
            }
        }
        if (d.bisect.pipe32) {
            wl_gx_pipe_vertices_index(wgPipe, d.order, d.order_count, indices, base, n, words, count);
        } else {
            wl_gx_pipe_vertices_index64(wgPipe, d.order, d.order_count, indices, base, n, words, count);
        }
    }
}

void wl_gx_direct_vertices_matrix_index(const uint8_t *matrix, const uint32_t *indices, uint32_t base, uint32_t n,
                                        const uint32_t *words, uint32_t count) {
    if (__builtin_expect(rec.on, 0)) {
        // (dlist: into the list, as the loops below write them)
        wl_gx_list_rec_matrix_index(&rec, d.layout.texcoords_normal_sphere ? 2u : 1u, matrix, d.order, d.order_count,
                                    indices, base, n, words, count);
        return;
    }
    if (!d.in_primitive) {
        return;
    }
    wl_gpu_buffer_sync(); // (as wl_gx_direct_vertices_index's)
    if (__builtin_expect(fv.every != 0, 0)) {
        fv_most(indices, base, 0, n);
        fv.rec.unknown |= fv.on; // (the matrix bytes not recorded: the primitive not compared)
    }
    // (skinarrays: each vertex's matrix byte, or two, then its indices and words: gx_direct.h)
    if (d.layout.texcoords_normal_sphere) {
        wl_gx_pipe_vertices_matrix2_index(wgPipe, matrix, d.order, d.order_count, indices, base, n, words, count);
    } else {
        wl_gx_pipe_vertices_matrix_index(wgPipe, matrix, d.order, d.order_count, indices, base, n, words, count);
    }
}

void wl_gx_direct_vertices_position_index(const uint32_t *indices, uint32_t base, uint32_t first, uint32_t n,
                                          const uint32_t *const *vertices, uint32_t skip, uint32_t count) {
    uint32_t v;

    rec.failed |= rec.on; // (dlist: a list takes indexed vertices alone)
    if (!d.in_primitive) {
        return;
    }
    wl_gpu_buffer_sync(); // (the arrays read by these indices: as wl_gx_direct_vertices_index's)
    if (__builtin_expect(fv.every != 0, 0)) {
        fv_most(indices, base, first, n);
        if (fv.on) {
            wl_gx_fifo_record_position_index(&fv.rec, indices, base, first, n, vertices, skip, count);
        }
    }
    for (v = 0; v < n; v++) {
        wgPipe->U16 = (u16)(indices != NULL ? indices[first + v] - base : first + v);
        if (d.bisect.pipe32) {
            wl_gx_pipe_words(wgPipe, vertices[v] + skip, count);
        } else {
            wl_gx_pipe_words64(wgPipe, vertices[v] + skip, count);
        }
    }
}

void wl_gx_direct_arrays_changed(void) {
    GX_InvVtxCache();
}

bool wl_gx_wii_in_primitive(void) {
    return d.in_primitive;
}

// the switch gxdrawsync: GX waited for after the primitive just ended (gx_direct.h, wl_gx_direct_draw_sync)
static void draw_sync(void) {
    d.stats.draw_syncs++;
    if (!wl_gx_wii_draw_sync()) {
        d.stats.draw_sync_timeouts++;
    }
}

void wl_gx_direct_draw_sync(bool on) {
    d.draw_sync = on;
}

void wl_gx_direct_primitive_end(void) {
    if (__builtin_expect(rec.on, 0)) {
        wl_gx_list_rec_close(&rec); // (dlist)
        return;
    }
    if (d.in_primitive) {
        GX_End();
        d.in_primitive = false;
        wl_gx_wii_primitive_ended();
        wl_gx_wii_note_commands();
        if (__builtin_expect(fv.every != 0, 0) && d.layout.indexed != 0) {
            fv_bounds(); // (the switch fifoverify)
        }
        if (__builtin_expect(fv.on, 0)) {
            fv_check(); // (the switch fifoverify)
        }
        if (__builtin_expect(gr.started, 0)) {
            gr_pump(GR_PUMP_BYTES); // (and its GX rules)
        }
        if (__builtin_expect(wl_gx_wii_record_on, 0)) {
            wl_gx_wii_record_pump(); // (the GX recording, when armed: gx_record.h)
        }
        if (__builtin_expect(d.draw_sync, 0)) {
            draw_sync(); // (the switch gxdrawsync)
        }
    }
}

void wl_gx_direct_draw(WlGxDirectPrim prim, const WlGxDirectVertex *vertices, uint32_t count) {
    uint32_t i;

    if (rec.on) {
        rec.failed = true; // (dlist: a list takes indexed vertices alone)
        return;
    }
    wl_gx_direct_primitive_begin(prim, count);
    if (!d.in_primitive) {
        return;
    }
    for (i = 0; i < count; i++) {
        emit(&vertices[i]);
    }
    wl_gx_direct_primitive_end();
}

// gxmat (gx_shadow.h): a matrix kept a word at a time (no call of memcpy); the switch d3d8gxmatold: by memcpy
#define MAT_KEEP(dst, src, bytes) \
    (wl_gx_shadow_gxmat_old ? (void)memcpy((dst), (src), (bytes)) : wl_gx_shadow_copy((dst), (src), (bytes)))
// ... and compared without memcmp (the switch: memcmp)
#define MAT_SAME(a, b, bytes) (wl_gx_shadow_gxmat_old ? memcmp((a), (b), (bytes)) == 0 : wl_gx_shadow_same((a), (b), (bytes)))

void wl_gx_direct_position_matrix(const float m[3][4]) {
    Mtx matrix;
    float (*load)[4] = matrix; // (the shadow's copy where it holds m: the same words, one copy fewer)

    if (m == NULL) {
        if (d.position_identity) {
            return;
        }
        guMtxIdentity(matrix);
        d.position_identity = true;
    } else {
        if (!d.position_identity && wl_gx_shadow_same(d.position, m, sizeof d.position)) {
            return;
        }
        if (wl_gx_shadow_compare_old) {
            memcpy(matrix, m, sizeof matrix);
        } else {
            load = d.position;
        }
        MAT_KEEP(d.position, m, sizeof d.position);
        d.position_identity = false;
    }
    GX_LoadPosMtxImm(load, GX_PNMTX0);
    wl_gx_shadow_fifo(WL_GX_FIFO_MATRIX, WL_GX_FIFO_POSITION_BYTES);
    wl_gx_wii_note_commands();
}

void wl_gx_direct_position_matrices(const float (*m)[3][4], unsigned count) {
    unsigned k;
    bool sent = false;

    if (m == NULL || count == 0) {
        return;
    }
    wl_gx_direct_position_matrix(m[0]);
    for (k = 1; k < count && k < WL_GX_DIRECT_MATRICES; k++) {
        if ((d.palette_set & (1u << k)) && wl_gx_shadow_same(d.palette[k], m[k], sizeof d.palette[k])) {
            continue;
        }
        MAT_KEEP(d.palette[k], m[k], sizeof d.palette[k]);
        d.palette_set |= (uint16_t)(1u << k);
        d.sphere_set &= (uint16_t)~(1u << (5u + 9u - k)); // (approxskin: a sphere matrix's rows there, if any)
        GX_LoadPosMtxImm(d.palette[k], GX_PNMTX0 + 3u * k);
        wl_gx_shadow_fifo(WL_GX_FIFO_MATRIX, WL_GX_FIFO_POSITION_BYTES);
        sent = true;
    }
    if (sent) {
        wl_gx_wii_note_commands();
    }
}

// approxskin: matrix k's row: GX_TEXMTX4 + 3 k for the first five, then GX_PNMTX9 downward
static unsigned sphere_row(unsigned k) {
    return k < 5u ? (unsigned)GX_TEXMTX4 + 3u * k : (unsigned)GX_PNMTX0 + 3u * (9u - (k - 5u));
}

bool wl_gx_direct_sphere_matrices(const float (*m)[3][4], unsigned count, unsigned palette, uint8_t *rows) {
    unsigned k;
    bool sent = false;

    palette = palette == 0 ? 1u : palette;
    if (m == NULL || palette > WL_GX_DIRECT_MATRICES || count > WL_GX_DIRECT_SPHERE_ROWS - palette) {
        return false;
    }
    for (k = 0; k < count; k++) {
        const unsigned row = sphere_row(k);
        Mtx matrix;

        rows[k] = (uint8_t)row;
        if ((d.sphere_set & (1u << k)) && wl_gx_shadow_same(d.sphere[k], m[k], sizeof d.sphere[k])) {
            continue;
        }
        MAT_KEEP(d.sphere[k], m[k], sizeof d.sphere[k]);
        d.sphere_set |= (uint16_t)(1u << k);
        if (k >= 5u) {
            d.palette_set &= (uint16_t)~(1u << (row / 3u)); // (the palette's position matrix there loaded again)
        }
        if (wl_gx_shadow_gxmat_old) {
            memcpy(matrix, m[k], sizeof matrix);
            GX_LoadTexMtxImm(matrix, row, GX_MTX3x4);
        } else {
            GX_LoadTexMtxImm(d.sphere[k], row, GX_MTX3x4); // (gxmat: the copy kept, the same words)
        }
        wl_gx_shadow_fifo(WL_GX_FIFO_MATRIX, WL_GX_FIFO_POSITION_BYTES);
        sent = true;
    }
    if (sent) {
        wl_gx_wii_note_commands();
    }
    return true;
}

void wl_gx_direct_normal_matrices(const float (*m)[3][3], unsigned count) {
    unsigned k, r;
    bool sent = false;

    if (m == NULL) {
        return;
    }
    // (matrix 0's the lighting's: loaded where it differs, and the lighting's from then on, so that a lighting with
    // another matrix 0 is loaded again)
    if (count != 0 && (!d.lighting_known || !MAT_SAME(d.lighting.normal_matrix, m[0], sizeof d.lighting.normal_matrix))) {
        Mtx normal;

        MAT_KEEP(d.lighting.normal_matrix, m[0], sizeof d.lighting.normal_matrix);
        for (r = 0; r < 3; r++) {
            normal[r][0] = m[0][r][0];
            normal[r][1] = m[0][r][1];
            normal[r][2] = m[0][r][2];
            normal[r][3] = 0.0f;
        }
        GX_LoadNrmMtxImm(normal, GX_PNMTX0);
        wl_gx_shadow_fifo(WL_GX_FIFO_MATRIX, WL_GX_FIFO_NORMAL_BYTES);
        sent = true;
    }
    for (k = 1; k < count && k < WL_GX_DIRECT_MATRICES; k++) {
        Mtx normal;

        if ((d.normals_set & (1u << k)) && MAT_SAME(d.normals[k], m[k], sizeof d.normals[k])) {
            continue;
        }
        MAT_KEEP(d.normals[k], m[k], sizeof d.normals[k]);
        d.normals_set |= (uint16_t)(1u << k);
        for (r = 0; r < 3; r++) {
            normal[r][0] = m[k][r][0];
            normal[r][1] = m[k][r][1];
            normal[r][2] = m[k][r][2];
            normal[r][3] = 0.0f;
        }
        GX_LoadNrmMtxImm(normal, GX_PNMTX0 + 3u * k);
        wl_gx_shadow_fifo(WL_GX_FIFO_MATRIX, WL_GX_FIFO_NORMAL_BYTES);
        sent = true;
    }
    if (sent) {
        wl_gx_wii_note_commands();
    }
}

void wl_gx_direct_palette_matrix(unsigned k, const float m[3][4], const float n[3][3]) {
    Mtx normal;
    unsigned r;

    if (k == 0 || k >= WL_GX_DIRECT_MATRICES) {
        return;
    }
    MAT_KEEP(d.palette[k], m, sizeof d.palette[k]);
    d.palette_set |= (uint16_t)(1u << k);
    d.sphere_set &= (uint16_t)~(1u << (5u + 9u - k)); // (approxskin: a sphere matrix's rows there, if any)
    GX_LoadPosMtxImm(d.palette[k], GX_PNMTX0 + 3u * k);
    MAT_KEEP(d.normals[k], n, sizeof d.normals[k]);
    d.normals_set |= (uint16_t)(1u << k);
    for (r = 0; r < 3; r++) {
        normal[r][0] = n[r][0];
        normal[r][1] = n[r][1];
        normal[r][2] = n[r][2];
        normal[r][3] = 0.0f;
    }
    GX_LoadNrmMtxImm(normal, GX_PNMTX0 + 3u * k);
    wl_gx_shadow_fifo(WL_GX_FIFO_MATRIX, WL_GX_FIFO_POSITION_BYTES);
    wl_gx_shadow_fifo(WL_GX_FIFO_MATRIX, WL_GX_FIFO_NORMAL_BYTES);
    wl_gx_wii_note_commands();
}

void wl_gx_direct_texgen(unsigned n, WlGxDirectTexSource source, const float m[2][4]) {
    Mtx matrix;

    if (n >= 8) {
        return;
    }
    if (m == NULL) {
        if (!(d.texgen_set & (1u << n)) || (d.layout.texcoords_normal_sphere & (1u << n))) {
            return;
        }
        d.texgen_set &= (uint8_t)~(1u << n);
        GX_SetTexCoordGen((u16)(GX_TEXCOORD0 + n), GX_TG_MTX2x4,
                          (d.layout.texcoords & (1u << n)) ? (u32)d.tex_input[n] : (u32)GX_TG_POS, GX_IDENTITY);
        wl_gx_shadow_fifo(WL_GX_FIFO_MATRIX, WL_GX_FIFO_TEXGEN_BYTES);
        wl_gx_wii_note_commands();
        return;
    }
    if ((d.texgen_set & (1u << n)) && d.texgen_source[n] == (uint8_t)source &&
        wl_gx_shadow_same(d.texgen[n], m, sizeof d.texgen[n])) {
        return;
    }
    d.texgen_set |= (uint8_t)(1u << n);
    d.sphere_set &= n >= 4u ? (uint16_t)~(1u << (n - 4u)) : (uint16_t)0xFFFFu; // (approxskin: GX_TEXMTX4.. its too)
    d.frame_set &= (uint8_t)~(1u << n); // (spheremap: GX_TEXMTX0 + 3 n its too)
    d.texgen_source[n] = (uint8_t)source;
    memcpy(d.texgen[n], m, sizeof d.texgen[n]);
    memset(matrix, 0, sizeof matrix);
    memcpy(matrix, m, sizeof d.texgen[n]);
    GX_LoadTexMtxImm(matrix, (u32)(GX_TEXMTX0 + 3u * n), GX_MTX2x4);
    GX_SetTexCoordGen((u16)(GX_TEXCOORD0 + n), GX_TG_MTX2x4,
                      source == WL_GX_DIRECT_TG_POSITION ? (u32)GX_TG_POS
                      : source == WL_GX_DIRECT_TG_NORMAL ? (u32)GX_TG_NRM
                      : source >= WL_GX_DIRECT_TG_INPUT0 && source < WL_GX_DIRECT_TG_INPUT0 + 8u
                          ? (u32)d.tex_input[source - WL_GX_DIRECT_TG_INPUT0]
                          : (u32)d.tex_input[n],
                      (u32)(GX_TEXMTX0 + 3u * n));
    wl_gx_shadow_fifo(WL_GX_FIFO_MATRIX, WL_GX_FIFO_TEXMTX_BYTES + WL_GX_FIFO_TEXGEN_BYTES);
    wl_gx_wii_note_commands();
}

void wl_gx_direct_sphere_frame(unsigned n, const float m[3][4]) {
    Mtx matrix;

    if (n >= 8 || !(d.layout.texcoords_sphere & d.layout.texcoords_projected & (1u << n))) {
        return;
    }
    if (m == NULL) {
        if (!(d.frame_set & (1u << n))) {
            return;
        }
        d.frame_set &= (uint8_t)~(1u << n);
        GX_SetTexCoordGen2((u16)(GX_TEXCOORD0 + n), GX_TG_MTX3x4, d.sphere_source[n], SPHERE_MTX, GX_TRUE, SPHERE_POST);
        wl_gx_shadow_fifo(WL_GX_FIFO_MATRIX, WL_GX_FIFO_TEXGEN_BYTES);
        wl_gx_wii_note_commands();
        return;
    }
    if ((d.frame_set & (1u << n)) && wl_gx_shadow_same(d.frame[n], m, sizeof d.frame[n])) {
        return;
    }
    // (GX_TEXMTX0 + 3 n: wl_gx_direct_texgen's for coordinate n, which a sphere map's does not use; approxskin's
    // sphere rows from GX_TEXMTX4 on loaded again when asked)
    d.frame_set |= (uint8_t)(1u << n);
    d.texgen_set &= (uint8_t)~(1u << n);
    d.sphere_set &= n >= 4u ? (uint16_t)~(1u << (n - 4u)) : (uint16_t)0xFFFFu;
    MAT_KEEP(d.frame[n], m, sizeof d.frame[n]);
    if (wl_gx_shadow_gxmat_old) {
        memcpy(matrix, m, sizeof matrix);
        GX_LoadTexMtxImm(matrix, (u32)(GX_TEXMTX0 + 3u * n), GX_MTX3x4);
    } else {
        GX_LoadTexMtxImm(d.frame[n], (u32)(GX_TEXMTX0 + 3u * n), GX_MTX3x4); // (gxmat: the copy kept)
    }
    GX_SetTexCoordGen2((u16)(GX_TEXCOORD0 + n), GX_TG_MTX3x4, d.sphere_source[n], (u32)(GX_TEXMTX0 + 3u * n), GX_TRUE,
                       SPHERE_POST);
    wl_gx_shadow_fifo(WL_GX_FIFO_MATRIX, WL_GX_FIFO_POSITION_BYTES + WL_GX_FIFO_TEXGEN_BYTES);
    wl_gx_wii_note_commands();
}

void wl_gx_direct_projection(const float m[4][4], bool orthographic) {
    Mtx44 matrix;
    float value[17];

    if (!wl_gx_shadow_gxmat_old) {
        // (gxmat: compared where m is, loaded from m: libogc's load reads the six terms it sends and writes nothing)
        if (wl_gx_shadow_projection_differs(m, orthographic)) {
            GX_LoadProjectionMtx((float (*)[4])m, orthographic ? GX_ORTHOGRAPHIC : GX_PERSPECTIVE);
        }
        return;
    }
    memcpy(value, m, 16 * sizeof(float));
    value[16] = orthographic ? 1.0f : 0.0f;

    if (!wl_gx_shadow_differs(WL_GX_SHADOW_PROJECTION, value, sizeof value)) {
        return;
    }
    memcpy(matrix, m, sizeof matrix);
    GX_LoadProjectionMtx(matrix, orthographic ? GX_ORTHOGRAPHIC : GX_PERSPECTIVE);
}

void wl_gx_direct_viewport(float x, float y, float w, float h) {
    const float value[4] = {x, y, w, h};

    if (!wl_gx_shadow_differs(WL_GX_SHADOW_VIEWPORT, value, sizeof value)) {
        return;
    }
    GX_SetViewport(x, y, w, h, 0.0f, 1.0f);
}

void wl_gx_direct_scissor(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    const uint32_t value[4] = {x, y, w, h};

    if (!wl_gx_shadow_differs(WL_GX_SHADOW_SCISSOR, value, sizeof value)) {
        return;
    }
    GX_SetScissor(x, y, w, h);
}

void wl_gx_direct_blend_ex(WlGxBlendMode mode, WlGxBlendFactor source, WlGxBlendFactor destination, WlGxLogicOp op) {
    const uint8_t value[4] = {(uint8_t)mode, (uint8_t)source, (uint8_t)destination, (uint8_t)op};

    if (!wl_gx_shadow_differs(WL_GX_SHADOW_BLEND, value, sizeof value)) {
        return;
    }
    GX_SetBlendMode((u8)mode, (u8)source, (u8)destination, (u8)op);
}

void wl_gx_direct_blend(WlGxBlendMode mode, WlGxBlendFactor source, WlGxBlendFactor destination) {
    wl_gx_direct_blend_ex(mode, source, destination, WL_GX_LO_CLEAR);
}

void wl_gx_direct_zmode(bool test, WlGxCompare func, bool write) {
    const uint8_t value[3] = {test, (uint8_t)func, write};

    if (!wl_gx_shadow_differs(WL_GX_SHADOW_ZMODE, value, sizeof value)) {
        return;
    }
    GX_SetZMode(test ? GX_TRUE : GX_FALSE, (u8)func, write ? GX_TRUE : GX_FALSE);
}

void wl_gx_direct_zcompare_early(bool early) {
    early = early && !(d.bisect_on && d.bisect.late_z);
    const uint8_t value = early;

    if (!wl_gx_shadow_differs(WL_GX_SHADOW_ZEARLY, &value, sizeof value)) {
        return;
    }
    GX_SetZCompLoc(early ? GX_TRUE : GX_FALSE);
}

void wl_gx_direct_alpha_compare_ex(WlGxCompare comp0, uint8_t ref0, WlGxAlphaOp op, WlGxCompare comp1, uint8_t ref1) {
    const uint8_t value[5] = {(uint8_t)comp0, ref0, (uint8_t)op, (uint8_t)comp1, ref1};

    if (!wl_gx_shadow_differs(WL_GX_SHADOW_ALPHA_COMPARE, value, sizeof value)) {
        return;
    }
    GX_SetAlphaCompare((u8)comp0, ref0, (u8)op, (u8)comp1, ref1);
}

void wl_gx_direct_alpha_compare(WlGxCompare func, uint8_t ref) {
    wl_gx_direct_alpha_compare_ex(func, ref, WL_GX_AOP_AND, WL_GX_ALWAYS, 0);
}

_Static_assert(WL_GX_LO_CLEAR == GX_LO_CLEAR && WL_GX_LO_AND == GX_LO_AND && WL_GX_LO_REVAND == GX_LO_REVAND &&
                   WL_GX_LO_COPY == GX_LO_COPY && WL_GX_LO_INVAND == GX_LO_INVAND && WL_GX_LO_NOOP == GX_LO_NOOP &&
                   WL_GX_LO_XOR == GX_LO_XOR && WL_GX_LO_OR == GX_LO_OR && WL_GX_LO_NOR == GX_LO_NOR &&
                   WL_GX_LO_EQUIV == GX_LO_EQUIV && WL_GX_LO_INV == GX_LO_INV && WL_GX_LO_REVOR == GX_LO_REVOR &&
                   WL_GX_LO_INVCOPY == GX_LO_INVCOPY && WL_GX_LO_INVOR == GX_LO_INVOR && WL_GX_LO_NAND == GX_LO_NAND &&
                   WL_GX_LO_SET == GX_LO_SET && WL_GX_AOP_AND == GX_AOP_AND && WL_GX_AOP_OR == GX_AOP_OR &&
                   WL_GX_AOP_XOR == GX_AOP_XOR && WL_GX_AOP_XNOR == GX_AOP_XNOR,
               "logic and alpha ops are GX's");
_Static_assert(WL_GX_FOG_NONE == GX_FOG_NONE && WL_GX_FOG_PERSP_LIN == GX_FOG_PERSP_LIN &&
                   WL_GX_FOG_PERSP_EXP == GX_FOG_PERSP_EXP && WL_GX_FOG_PERSP_EXP2 == GX_FOG_PERSP_EXP2 &&
                   WL_GX_FOG_PERSP_REVEXP == GX_FOG_PERSP_REVEXP && WL_GX_FOG_PERSP_REVEXP2 == GX_FOG_PERSP_REVEXP2 &&
                   WL_GX_FOG_ORTHO_LIN == GX_FOG_ORTHO_LIN && WL_GX_FOG_ORTHO_EXP == GX_FOG_ORTHO_EXP &&
                   WL_GX_FOG_ORTHO_EXP2 == GX_FOG_ORTHO_EXP2 && WL_GX_FOG_ORTHO_REVEXP == GX_FOG_ORTHO_REVEXP &&
                   WL_GX_FOG_ORTHO_REVEXP2 == GX_FOG_ORTHO_REVEXP2,
               "fog types are GX's");

void wl_gx_direct_dither(bool on) {
    GX_SetDither(on ? GX_ENABLE : GX_DISABLE);
}

void wl_gx_direct_dst_alpha(bool on, uint8_t alpha) {
    GX_SetDstAlpha(on ? GX_ENABLE : GX_DISABLE, alpha);
}

void wl_gx_direct_fog(const WlGxDirectFog *fog) {
    static GXFogAdjTbl table __attribute__((aligned(32)));
    GXColor c = {0, 0, 0, 0};

    if (fog == NULL || fog->type == WL_GX_FOG_NONE) {
        // (GXInit's: man GXInit)
        GX_SetFog(GX_FOG_NONE, 0.0f, 1.0f, 0.1f, 1.0f, c);
        GX_SetFogRangeAdj(GX_DISABLE, 0, NULL);
        return;
    }
    c.r = (u8)(fog->rgba >> 24);
    c.g = (u8)(fog->rgba >> 16);
    c.b = (u8)(fog->rgba >> 8);
    c.a = (u8)fog->rgba;
    GX_SetFog(fog->type, fog->start, fog->end, fog->near, fog->far, c);
    if (fog->range_adjust) {
        f32 m[4][4];

        memcpy(m, fog->range_projection, sizeof m);
        GX_InitFogAdjTable(&table, fog->range_width, m);
        GX_SetFogRangeAdj(GX_ENABLE, fog->range_center, &table);
    } else {
        GX_SetFogRangeAdj(GX_DISABLE, 0, NULL);
    }
}

void wl_gx_direct_color_update(bool color, bool alpha) {
    const uint8_t value[2] = {color, alpha};

    if (!wl_gx_shadow_differs(WL_GX_SHADOW_COLOR_UPDATE, value, sizeof value)) {
        return;
    }
    GX_SetColorUpdate(color ? GX_TRUE : GX_FALSE);
    GX_SetAlphaUpdate(alpha ? GX_TRUE : GX_FALSE);
}

void wl_gx_direct_cull(WlGxCull cull) {
    const uint8_t value = (uint8_t)cull;

    if (!wl_gx_shadow_differs(WL_GX_SHADOW_CULL, &value, sizeof value)) {
        return;
    }
    GX_SetCullMode((u8)cull);
}

void wl_gx_direct_texture(uint32_t map, const WlGxTexObj *tex, const WlGxSampler *sampler, const WlGxTlut *tlut) {
    static const u8 wrap_map[] = {GX_CLAMP, GX_REPEAT, GX_MIRROR};
    const WlGxSampler *s = sampler != NULL ? sampler : &tex->sampler;
    GXTexObj obj;
    u8 minf = s->min_filter, wrap_s = s->wrap_s, wrap_t = s->wrap_t;
    bool pow2 = (tex->width & (tex->width - 1u)) == 0 && (tex->height & (tex->height - 1u)) == 0, held;
    bool reload = false;

    if (map >= GX_MAX_TEXMAP) {
        return;
    }
    if (d.bisect_on && (d.bisect.no_textures ||
                        (d.bisect.no_tlut && (tex->format == WL_GX_TEX_C4 || tex->format == WL_GX_TEX_C8)))) {
        d.stats.textures++;
        obj = d.fixed;
        map = map_for((u8)map, &obj, &held);
        if (held) {
            wl_gx_shadow_texture_kept();
        } else if (load_texture(&obj, (u8)(GX_TEXMAP0 + map), false)) {
            wl_gx_wii_hang_event('T', (uint32_t)(uintptr_t)fixed_texels,
                                 map << 28 | (uint32_t)WL_GX_TEX_RGBA8 << 22 | 4u << 11 | 4u);
            d.maps_loaded |= (uint8_t)(1u << map);
            wl_gx_wii_note_commands();
        }
        return;
    }
    if (tlut != NULL && (tex->format == WL_GX_TEX_C4 || tex->format == WL_GX_TEX_C8) &&
        (wl_gx_shadow_tlut_differs_key(tex->tlut, tlut->key, tlut->entries, (uint32_t)tlut->count * 2u, tlut->format) ||
         d.bisect.tlut_always)) {
        // (loaded only when its slot holds other bytes: a TLUT load waits for GX's texture unit twice)
        GXTlutObj table;
        const void *table_at = tlut->entries;

        if (d.bisect_on && d.bisect.tlut_mem1 && tlut_copies != NULL) {
            table_at = tlut_from_mem1(tlut, &table);
        } else if (d.tlut_source_old || (table_at = tlut_pooled(tlut, &table)) == NULL) {
            table_at = tlut->entries;
            memcpy(&table, tlut->opaque, sizeof table);
            d.stats.tlut_from_caller++;
        }
        wl_gpu_buffer_sync(); // (the load reads the entries now: the sync a NoSync commit owes, platform.h)
        GX_LoadTlut(&table, tex->tlut);
        reload = !d.tlut_reload_old;
        wl_gx_wii_hang_event('U', (uint32_t)(uintptr_t)tlut->entries, (uint32_t)tex->tlut << 16 | tlut->count);
        // (the switch fifoverify: the load reads its region's entries from the table, 256 or 1K: gx_reach.h)
        (void)wl_gx_reach_note_if(WL_GX_REACH_TLUT, table_at,
                                  wl_gx_reach_tlut_bytes(tex->tlut >= 16u && (d.tlut512 || d.bisect.regions_libogc)
                                                             ? 1024u
                                                             : 256u),
                                  d.stats.draws, (uint32_t)tex->tlut << 16 | tlut->count);
        {
            // (wl_gx_tlut_load's slots sharing its memory hold other bytes now)
            uint32_t sharing = wl_gx_shadow_tlut_sharing(tex->tlut), k;

            for (k = 0; sharing != 0; k++, sharing >>= 1) {
                if (sharing & 1u) {
                    wl_gx_wii_tlut_forget(k);
                }
            }
        }
    }
    if (!pow2) {
        wl_gx_fb_n(WL_GX_FB_DIRECT_WRAP_NPOT, wrap_s != WL_GX_WRAP_CLAMP || wrap_t != WL_GX_WRAP_CLAMP);
        wrap_s = wrap_t = WL_GX_WRAP_CLAMP;
    }
    // (no mip filter without mip levels; no blend between levels for a colour-indexed one: platform.h)
    minf = wl_gx_min_filter_legal(minf, tex->format, tex->mips);
    wl_gx_fb_n(WL_GX_FB_MIN_FILTER_LEGAL, minf != s->min_filter);
    memcpy(&obj, tex->opaque, sizeof obj);
    GX_InitTexObjWrapMode(&obj, wrap_map[wrap_s <= 2 ? wrap_s : 0], wrap_map[wrap_t <= 2 ? wrap_t : 0]);
    GX_InitTexObjFilterMode(&obj, minf, s->mag_filter);
    if (tex->mips > 1u) {
        GX_InitTexObjLODBias(&obj, s->lod_bias);
    }
    d.stats.textures++;
    // (the map that holds it already, else the one it goes to; the TEV's stages follow: gx_shadow.h)
    map = map_for((u8)map, &obj, &held);
    if (held && reload) {
        // (its TLUT loaded again: the object loaded after it whole, though the map holds it. Man GXLoadTlut: "If
        // the TLUT portion of the CI texture is updated with the GXLoadTlut function, the texel data portion must
        // be reloaded with the GXLoadTexObj" (restriction 2); the switch tlutreloadold: not, as before)
        d.stats.tlut_reloads++;
    } else if (held) {
        wl_gx_shadow_texture_kept();
        d.stats.textures_kept++;
        return;
    } else if (reload) {
        d.stats.tlut_reloads++; // (a map that did not hold it: loaded below anyway, whole)
    }
    if (!load_texture(&obj, (u8)(GX_TEXMAP0 + map), reload)) {
        // (the map holds it: its registers as they would be written; GX's texture cache is
        // wl_gx_direct_texture_invalidate's)
        d.stats.textures_kept++;
        return;
    }
    wl_gx_wii_hang_event('T', (uint32_t)(uintptr_t)GX_GetTexObjData(&obj),
                         map << 28 | (uint32_t)(tex->format & 63u) << 22 | (tex->width & 2047u) << 11 |
                             (tex->height & 2047u));
    // (the switch fifoverify: its image and mip levels inside RAM and the memory named for it, by GX's own
    // address: GX_GetTexObjData's is physical, gx_reach.h; its bytes found only while it is armed: combine3's note)
    if (__builtin_expect(wl_gx_reach_armed, 0)) {
        (void)wl_gx_reach_note_gx(WL_GX_REACH_TEXTURE, (uint32_t)(uintptr_t)GX_GetTexObjData(&obj),
                                  wl_gx_reach_texture_bytes((WlGxTexFormat)tex->format, tex->width, tex->height,
                                                            tex->mips),
                                  d.stats.draws,
                                  map << 28 | (uint32_t)(tex->format & 63u) << 22 | (tex->width & 2047u) << 11 |
                                      (tex->height & 2047u));
    }
    d.maps_loaded |= (uint8_t)(1u << map);
    wl_gx_wii_note_commands();
}

void wl_gx_direct_texture_invalidate(void) {
    wl_gx_shadow_texture_invalidate(); // (counted)
    GX_InvalidateTexAll();
    wl_gx_wii_note_tex_invalidate();
}

void wl_gx_direct_texture_invalidate_sync(void) {
    wl_gx_direct_texture_invalidate();
    d.tex_sync_forced = true; // (GX_TexModeSync at the next primitive: tex_flush_before_primitive)
    d.stats.tex_invalidate_syncs++;
}

void wl_gx_direct_tlut_reload_old(bool old) {
    d.tlut_reload_old = old;
}

void wl_gx_direct_tlut_source_old(bool old) {
    d.tlut_source_old = old;
}

void wl_gx_direct_stats(WlGxDirectStats *out) {
    *out = d.stats;
    out->flushes = wl_gx_direct_flushes();
    wl_gx_shadow_stats(out);
}

// ---- dlist (wave fps11): display lists (gx_direct.h) ----------------------------------------------------------------

// (a diagnostic that reads every primitive's own bytes in the FIFO: fifoverify, a bisection's
// counts, the GX state ledger, whose GX_CallDispList wrapper forgets every slot: no list made or called)
static bool lists_refused(void) {
    return d.bisect_on || fv.every != 0 || wl_gx_ledger_active;
}

// the stores of the layout's vertex (input_of's order; a matrix_index layout's bytes first, two with approxskin's
// texture matrix as the loops send them: gx_pipe_words.h)
static uint64_t shape_now(void) {
    const unsigned sphere = d.layout.texcoords_normal_sphere;

    if (!d.layout_known || (d.layout.matrix_index && (sphere & (sphere - 1u)) != 0)) {
        return 0;
    }
    return wl_gx_list_shape_of(d.layout.matrix_index ? (sphere != 0 ? 2u : 1u) : 0u, d.order, d.order_count);
}

uint64_t wl_gx_direct_list_shape(void) {
    return shape_now();
}

bool wl_gx_direct_list_begin(void *memory, uint32_t capacity) {
    if (rec.on || d.in_primitive || lists_refused() || shape_now() == 0) {
        return false;
    }
    return wl_gx_list_rec_begin(&rec, memory, capacity);
}

bool wl_gx_direct_list_end(WlGxDirectList *out) {
    uint8_t *start = rec.start;
    const uint32_t primitives = rec.primitives, vertices = rec.vertices;
    const bool was = rec.on;
    uint32_t bytes;

    memset(out, 0, sizeof *out);
    if (!was) {
        return false;
    }
    bytes = wl_gx_list_rec_end(&rec);
    if (bytes == 0) {
        d.stats.lists_failed++;
        return false;
    }
    // (written back from the data cache before GX reads it: GX.pdf 4.6.1.2 p30, "the array must be flushed from the
    // CPU's data cache before the Graphics Processor can call it"; DCFlushRangeNoSync, its sync paid at the call)
    wl_gpu_buffer_commit_nosync(start, bytes);
    out->data = start;
    out->bytes = bytes;
    out->primitives = primitives;
    out->vertices = vertices;
    out->shape = shape_now();
    d.stats.lists_made++;
    return true;
}

// (the stride GX holds for the position's array and the pair's other one: wl_gx_direct_arrays_pair's last)
static uint32_t pair_stride, pair_slot = ~0u;

void wl_gx_direct_arrays_pair(const void *places, unsigned second_slot, const void *second, uint32_t stride) {
    pair_stride = stride;
    pair_slot = second_slot;
    fv.position = places; // (the switch fifoverify's look at the vertices, as array_register keeps it)
    fv.position_stride = stride;
    fv.array[WL_GX_DIRECT_ARRAY_POSITION] = places;
    fv.array_stride[WL_GX_DIRECT_ARRAY_POSITION] = stride;
    if (second_slot < 12u) {
        fv.array[second_slot] = second;
        fv.array_stride[second_slot] = stride;
    }
    // (the shadow told what GX holds now; always sent: the arrays are new memory at every call)
    (void)wl_gx_shadow_array(WL_GX_DIRECT_ARRAY_POSITION, places, stride, true);
    (void)wl_gx_shadow_array(second_slot, second, stride, true);
    GX_SetArray(GX_VA_POS, (void *)places, (u8)stride);
    GX_SetArray(second_slot == WL_GX_DIRECT_ARRAY_NORMAL ? (u32)GX_VA_NRM : (u32)(GX_VA_CLR0 + second_slot - WL_GX_DIRECT_ARRAY_COLOR0),
                (void *)second, (u8)stride);
    GX_InvVtxCache();
    wl_gx_wii_note_commands();
}

bool wl_gx_direct_part_again(const WlGxDirectList *list, const void *places, unsigned second_slot, const void *second, uint32_t stride,
                             uint32_t bytes) {
    if (rec.on || d.in_primitive || lists_refused() || d.tex_arrays_due != 0) {
        return false;
    }
    if (places != NULL) {
        // (from the line the array starts in: an array that does not start on a line's start, as a list room's at any
        // offset, had the line its last bytes lie in left in the data cache, those vertices read by GX as memory had
        // them before)
        const uint8_t *line = (const uint8_t *)((uintptr_t)places & ~(uintptr_t)31u), *const end = (const uint8_t *)places + bytes;

        if (second_slot != pair_slot || second_slot >= 12u) {
            return false;
        }
        fv.position = places;
        fv.array[WL_GX_DIRECT_ARRAY_POSITION] = places;
        fv.array[second_slot] = second;
        // (written back from the data cache before GX reads them: DCFlushRangeNoSync's lines and the sync, in place)
        for (; line < end; line += 32) {
            __asm__ volatile("dcbf 0,%0" : : "r"(line));
        }
        __asm__ volatile("sync");
        // GX_SetArray's base for each (libogc: 0x08, the register 0xA0 + the attribute less the position's, the
        // address less its top two bits; the stride's register holds what it was given last), GX_InvVtxCache's 0x48
        wgPipe->U8 = 0x08;
        wgPipe->U8 = 0xA0;
        wgPipe->U32 = (u32)(uintptr_t)places & 0x3FFFFFFFu;
        wgPipe->U8 = 0x08;
        wgPipe->U8 = (u8)(0xA0u + (second_slot == WL_GX_DIRECT_ARRAY_NORMAL ? (u32)GX_VA_NRM : (u32)(GX_VA_CLR0 + second_slot - WL_GX_DIRECT_ARRAY_COLOR0)) -
                          (u32)GX_VA_POS);
        wgPipe->U32 = (u32)(uintptr_t)second & 0x3FFFFFFFu;
        if (stride != pair_stride) {
            // (skingx: arrays of another stride, a part's int16 records after the floats skinned for another: GX_SetArray's
            // stride registers too, 0xB0 + the attribute less the position's)
            wgPipe->U8 = 0x08;
            wgPipe->U8 = 0xB0;
            wgPipe->U32 = stride;
            wgPipe->U8 = 0x08;
            wgPipe->U8 = (u8)(0xB0u + (second_slot == WL_GX_DIRECT_ARRAY_NORMAL ? (u32)GX_VA_NRM : (u32)(GX_VA_CLR0 + second_slot - WL_GX_DIRECT_ARRAY_COLOR0)) -
                              (u32)GX_VA_POS);
            wgPipe->U32 = stride;
            pair_stride = stride;
            fv.position_stride = stride;
            fv.array_stride[WL_GX_DIRECT_ARRAY_POSITION] = stride;
            fv.array_stride[second_slot] = stride;
        }
        wgPipe->U8 = 0x48;
    } else {
        wl_gpu_buffer_sync();
    }
    // GX_CallDispList's bytes (see wl_gx_direct_list_call: nothing of libogc's lazy state is owed after the call
    // that set this shape, and only arrays have been set since)
    wgPipe->U8 = 0x40;
    wgPipe->U32 = (u32)(uintptr_t)list->data & 0x3FFFFFFFu;
    wgPipe->U32 = list->bytes;
    if (__builtin_expect(gr.armed, 0)) {
        wl_gx_wii_rules_list(list->data, list->bytes);
    }
    wl_gx_shadow_part(places, second_slot, second, stride);
    d.stats.draws += list->primitives;
    d.stats.vertices += list->vertices;
    d.stats.list_calls++;
    d.stats.list_bytes += list->bytes;
    wl_gx_wii_primitive_ended();
    wl_gx_wii_note_commands();
    return true;
}

bool wl_gx_direct_list_call_again(const WlGxDirectList *list) {
    if (rec.on || d.in_primitive || lists_refused() || d.tex_arrays_due != 0) {
        return false;
    }
    wl_gpu_buffer_sync(); // (the arrays' write-back, owed since they were committed)
    GX_CallDispList((void *)(uintptr_t)list->data, list->bytes);
    wl_gx_wii_rules_list(list->data, list->bytes);
    wl_gx_shadow_fifo(WL_GX_FIFO_VERTEX, 9u);
    d.stats.draws += list->primitives;
    d.stats.vertices += list->vertices;
    d.stats.list_calls++;
    d.stats.list_bytes += list->bytes;
    wl_gx_wii_primitive_ended();
    wl_gx_wii_note_commands();
    return true;
}

bool wl_gx_direct_list_call(const WlGxDirectList *list) {
    bool flush;

    if (list == NULL || list->data == NULL || list->bytes == 0 || (list->bytes & 31u) != 0 ||
        ((uintptr_t)list->data & 31u) != 0 || rec.on || d.in_primitive || lists_refused() || list->shape == 0 ||
        list->shape != shape_now()) {
        return false;
    }
    if (!primitive_state('D', (uint32_t)(uintptr_t)list->data, list->bytes, &flush)) {
        return true; // (left out by a bisection: refused above, never here)
    }
    wl_gpu_buffer_sync(); // (the list's write-back, owed since its end: paid before GX may read it)
    // libogc's GX_CallDispList (libogc.a's gx.o, disassembled): __GX_SetDirtyState when its lazy state is dirty, as
    // GX_Begin does (the vertex descriptor and formats wl_gx_direct_layout set, the generator mode: GX.pdf 4.6.3
    // p30-31), then 0x40, the address less its top two bits (MEM_VIRTUAL_TO_PHYSICAL) and the bytes. Its own flush
    // primitive (__GX_SendFlushPrim, in format 0) goes first only while its vertex descriptor word (__gxregs + 16)
    // is 0, which GX_ClearVtxDesc sets non-zero (| 0x200: the position direct) and nothing but GX_Init writes again:
    // wl_gx_direct_layout's GX_ClearVtxDesc runs before any layout is known, so it is never sent here.
    GX_CallDispList((void *)(uintptr_t)list->data, list->bytes);
    wl_gx_wii_rules_list(list->data, list->bytes);
    // (the FIFO's bytes, a model: the call's nine and the flush's strip; GX reads the list's by DMA)
    wl_gx_shadow_fifo(WL_GX_FIFO_VERTEX, 9u + (flush ? 3u + XF_FLUSH_VERTICES * d.vertex_bytes : 0u));
    d.stats.draws += list->primitives;
    d.stats.vertices += list->vertices;
    d.stats.list_calls++;
    d.stats.list_bytes += list->bytes;
    // (after it, as after a primitive's GX_End: wl_gx_direct_primitive_end's)
    wl_gx_wii_primitive_ended();
    wl_gx_wii_note_commands();
    if (__builtin_expect(wl_gx_wii_record_on, 0)) {
        wl_gx_wii_record_pump(); // (the GX recording: its shadow reads the list's bytes from memory, gx_record.h)
    }
    if (__builtin_expect(d.draw_sync, 0)) {
        draw_sync(); // (the switch gxdrawsync)
    }
    return true;
}
