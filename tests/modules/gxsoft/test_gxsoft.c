// SPDX-License-Identifier: MIT
// wl/gxsoft: the software GX drawing what wl/platform's host GX layer is asked, pixel by pixel. The
// fill rule at GX's sample point, culling by the screen's winding, the perspective projection's
// clipping at the near plane, the depth test and its place against the alpha test, blending and the
// EFB's formats, texture sampling (nearest, bilinear, repeat, CMPR, levels, one map read at two
// coordinates), copies out of the EFB and the parked back buffer put back, the display copy (a narrow
// one's columns alone, shown and cleared), the display copy into the XFB (its filter, Y scale, gamma,
// placement and black bars: the TV's picture), and the state GX takes as it is flagged.
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "greatest.h"
#include "wl/codec/gx_tex.h"
#include "wl/gxsoft/gxsoft.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/gx_target.h"
#include "wl/platform/host/gx_direct_host.h"
#include "wl/platform/host/gx_host.h"
#include "wl/platform/platform.h"
#include "wl/platform/tev.h"
#include "wl/platform/xfb.h"

static uint8_t *g_frame;
static uint32_t g_frame_w, g_frame_h, g_frames;
static WlGxSoftDraw g_last;
// the TV's picture (WlGxSoftConfig.tv), when begin asks for it
static bool g_want_tv;
static uint8_t *g_tv;
static uint32_t g_tv_w, g_tv_lines, g_tvs;

static void on_tv(void *user, const uint8_t *yuyv, uint32_t w, uint32_t lines) {
    (void)user;
    free(g_tv);
    g_tv = malloc((size_t)w * 2u * lines);
    memcpy(g_tv, yuyv, (size_t)w * 2u * lines);
    g_tv_w = w;
    g_tv_lines = lines;
    g_tvs++;
}

static void on_frame(void *user, const uint8_t *rgba, uint32_t w, uint32_t h) {
    (void)user;
    free(g_frame);
    g_frame = malloc((size_t)w * h * 4u);
    memcpy(g_frame, rgba, (size_t)w * h * 4u);
    g_frame_w = w;
    g_frame_h = h;
    g_frames++;
}

static void on_draw(void *user, const WlGxSoftDraw *d) {
    (void)user;
    g_last = *d;
}

// GX up with the software GX, a frame begun over `clear`, the state a draw needs: an orthographic
// projection over the 640 x 480 pixels, no blending, no depth test, culling off, vertex colours
static void begin(uint32_t clear, bool efb_alpha) {
    WlGxSoftConfig cfg;
    WlTevProgram tev;
    float m[4][4];

    memset(&cfg, 0, sizeof cfg);
    cfg.frame = on_frame;
    cfg.draw = on_draw;
    cfg.tv = g_want_tv ? on_tv : NULL;
    g_frames = 0;
    g_tvs = 0;
    wl_gx_init();
    // (the EFB's own alpha in the peeks, GXPokeAlphaRead(GX_READ_NONE): these tests read what was written)
    wl_gx_peek_alpha(WL_GX_PEEK_ALPHA_EFB);
    wl_host_gx_direct_reset();
    wl_gxsoft_attach(&cfg);
    wl_gx_set_efb_alpha(efb_alpha);
    wl_gx_begin_frame(clear);
    wl_gx_direct_begin();
    memset(m, 0, sizeof m);
    m[0][0] = 2.0f / 640.0f;
    m[0][3] = -1.0f;
    m[1][1] = -2.0f / 480.0f;
    m[1][3] = 1.0f;
    m[2][2] = 1.0f;
    m[3][3] = 1.0f;
    wl_gx_direct_projection((const float (*)[4])m, true);
    wl_gx_direct_viewport(0, 0, 640, 480);
    wl_gx_direct_scissor(0, 0, 640, 480);
    wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    wl_gx_direct_zmode(false, WL_GX_ALWAYS, false);
    wl_gx_direct_zcompare_early(true);
    wl_gx_direct_alpha_compare(WL_GX_ALWAYS, 0);
    wl_gx_direct_color_update(true, true);
    wl_gx_direct_cull(WL_GX_CULL_NONE);
    wl_tev_recipe(&tev, WL_GX_RECIPE_VERTEX_COLOR);
    wl_tev_apply_unchecked(&tev);
}

static void end(void) {
    wl_gxsoft_detach();
    wl_gx_shutdown();
    free(g_frame);
    g_frame = NULL;
    free(g_tv);
    g_tv = NULL;
}

static void layout(uint8_t colors, uint8_t texcoords) {
    WlGxDirectLayout l = {colors, texcoords, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    wl_gx_direct_layout(&l);
}

static WlGxDirectVertex vtx(float x, float y, float z, uint32_t rgba, float s, float t) {
    WlGxDirectVertex v;

    memset(&v, 0, sizeof v);
    v.position[0] = x;
    v.position[1] = y;
    v.position[2] = z;
    v.color[0][0] = (uint8_t)(rgba >> 24);
    v.color[0][1] = (uint8_t)(rgba >> 16);
    v.color[0][2] = (uint8_t)(rgba >> 8);
    v.color[0][3] = (uint8_t)rgba;
    v.texcoord[0][0] = s;
    v.texcoord[0][1] = t;
    v.texcoord[1][0] = s * 0.5f;
    v.texcoord[1][1] = t;
    return v;
}

// a quad (x0, y0)-(x1, y1), clockwise on the screen, at depth z (0..1), one colour, the texture's
// coordinates 0..su by 0..sv
static void quad(float x0, float y0, float x1, float y1, float z, uint32_t rgba, float su, float sv) {
    WlGxDirectVertex v[4];

    v[0] = vtx(x0, y0, z - 1.0f, rgba, 0, 0);
    v[1] = vtx(x1, y0, z - 1.0f, rgba, su, 0);
    v[2] = vtx(x1, y1, z - 1.0f, rgba, su, sv);
    v[3] = vtx(x0, y1, z - 1.0f, rgba, 0, sv);
    wl_gx_direct_draw(WL_GX_DIRECT_QUADS, v, 4);
}

static int near_rgba(uint32_t got, uint32_t want, int slack) {
    int shift;

    for (shift = 0; shift < 32; shift += 8) {
        int d = (int)((got >> shift) & 0xFFu) - (int)((want >> shift) & 0xFFu);

        if (d > slack || d < -slack) {
            return 0;
        }
    }
    return 1;
}

static uint32_t px(int x, int y) {
    return wl_gx_peek_rgba(x, y);
}

// a texture of `w` x `h` RGBA8 pixels (rows of 0xRRGGBBAA) in `fmt`, with `mips` levels whose
// pixels `level_rgba` gives (NULL: only level 0)
static void *texture(WlGxTexObj *tex, WlGxTexFormat fmt, uint32_t w, uint32_t h, const uint32_t *rgba,
                     const uint32_t *level1, uint8_t wrap, uint8_t min, uint8_t mag) {
    size_t bytes0 = wl_gxc_tex_bytes((WlGxcFormat)fmt, w, h), bytes1 = level1 ? wl_gxc_tex_bytes((WlGxcFormat)fmt, w / 2, h / 2) : 0;
    uint8_t *image = aligned_alloc(32, (bytes0 + bytes1 + 31u) & ~(size_t)31u);
    uint8_t *pixels = malloc((size_t)w * h * 4u);
    WlGxTexDesc d;
    uint32_t i;

    for (i = 0; i < w * h; i++) {
        pixels[i * 4] = (uint8_t)(rgba[i] >> 24);
        pixels[i * 4 + 1] = (uint8_t)(rgba[i] >> 16);
        pixels[i * 4 + 2] = (uint8_t)(rgba[i] >> 8);
        pixels[i * 4 + 3] = (uint8_t)rgba[i];
    }
    wl_gxc_encode((WlGxcFormat)fmt, pixels, w, h, image, bytes0);
    if (level1 != NULL) {
        for (i = 0; i < (w / 2) * (h / 2); i++) {
            pixels[i * 4] = (uint8_t)(level1[i] >> 24);
            pixels[i * 4 + 1] = (uint8_t)(level1[i] >> 16);
            pixels[i * 4 + 2] = (uint8_t)(level1[i] >> 8);
            pixels[i * 4 + 3] = (uint8_t)level1[i];
        }
        wl_gxc_encode((WlGxcFormat)fmt, pixels, w / 2, h / 2, image + bytes0, bytes1);
    }
    free(pixels);
    memset(&d, 0, sizeof d);
    d.image = image;
    d.width = (uint16_t)w;
    d.height = (uint16_t)h;
    d.format = (uint8_t)fmt;
    d.mips = level1 != NULL ? 2u : 1u;
    d.sampler.wrap_s = d.sampler.wrap_t = wrap;
    d.sampler.min_filter = min;
    d.sampler.mag_filter = mag;
    wl_gx_tex_init_ex(tex, &d);
    return image;
}

static void texture_replace(void) {
    WlTevProgram tev;

    wl_tev_recipe(&tev, WL_GX_RECIPE_TEX_REPLACE);
    wl_tev_apply_unchecked(&tev);
}

TEST the_fill_rule_at_gx_sample_point(void) {
    int x, y, n = 0;

    begin(0x000000FFu, false);
    layout(1, 0);
    quad(10, 10, 20, 20, 0.5f, 0xFF0000FFu, 0, 0);
    for (y = 0; y < 40; y++) {
        for (x = 0; x < 40; x++) {
            n += px(x, y) == 0xFF0000FFu;
        }
    }
    // pixels 10..19 each way: a pixel is sampled at its centre (the corners snapped to twelfths)
    ASSERT_EQ(100, n);
    ASSERT_EQ(0xFF0000FFu, px(10, 10));
    ASSERT_EQ(0xFF0000FFu, px(19, 19));
    ASSERT_EQ(0x000000FFu, px(20, 15));
    ASSERT_EQ(0x000000FFu, px(9, 15));
    ASSERT_EQ(100u, g_last.written);
    // two quads sharing an edge cover every pixel once
    quad(20, 10, 30, 20, 0.5f, 0x00FF00FFu, 0, 0);
    ASSERT_EQ(100u, g_last.written);
    ASSERT_EQ(0xFF0000FFu, px(19, 12));
    ASSERT_EQ(0x00FF00FFu, px(20, 12));
    end();
    PASS();
}

TEST culling_by_the_screen_winding(void) {
    WlGxDirectVertex v[3];

    begin(0x000000FFu, false);
    layout(1, 0);
    // clockwise on the screen: GX's front face, which GX_CULL_FRONT discards
    wl_gx_direct_cull(WL_GX_CULL_FRONT);
    quad(0, 0, 16, 16, 0.5f, 0xFFFFFFFFu, 0, 0);
    ASSERT_EQ(0x000000FFu, px(4, 4));
    ASSERT_EQ(2u, g_last.culled);
    wl_gx_direct_cull(WL_GX_CULL_BACK);
    quad(0, 0, 16, 16, 0.5f, 0xFFFFFFFFu, 0, 0);
    ASSERT_EQ(0xFFFFFFFFu, px(4, 4));
    // counter-clockwise: the back face
    v[0] = vtx(40, 0, -0.5f, 0x00FF00FFu, 0, 0);
    v[1] = vtx(40, 16, -0.5f, 0x00FF00FFu, 0, 0);
    v[2] = vtx(56, 0, -0.5f, 0x00FF00FFu, 0, 0);
    wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, v, 3);
    ASSERT_EQ(0x000000FFu, px(42, 2));
    wl_gx_direct_cull(WL_GX_CULL_FRONT);
    wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, v, 3);
    ASSERT_EQ(0x00FF00FFu, px(42, 2));
    // a strip's every other triangle is reversed, so all of its triangles face one way
    {
        WlGxDirectVertex s[4] = {vtx(100, 0, -0.5f, 0x0000FFFFu, 0, 0), vtx(100, 16, -0.5f, 0x0000FFFFu, 0, 0),
                                 vtx(116, 0, -0.5f, 0x0000FFFFu, 0, 0), vtx(116, 16, -0.5f, 0x0000FFFFu, 0, 0)};

        wl_gx_direct_cull(WL_GX_CULL_BACK);
        wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLE_STRIP, s, 4);
        ASSERT_EQ(2u, g_last.culled);
        wl_gx_direct_cull(WL_GX_CULL_FRONT);
        wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLE_STRIP, s, 4);
        ASSERT_EQ(0u, g_last.culled);
        ASSERT_EQ(0x0000FFFFu, px(102, 2));
        ASSERT_EQ(0x0000FFFFu, px(114, 14));
    }
    end();
    PASS();
}

// a perspective projection as GX keeps it: x' = 2/W X + Z, y' = -2/H Y - Z, z' = (1 - a) Z + b,
// w' = -Z; vertices (X, Y, Z) = (x w, y w, -w) for pixel (x, y) at distance w: depth a + b / w
static void perspective(float a, float b) {
    float m[4][4];

    memset(m, 0, sizeof m);
    m[0][0] = 2.0f / 640.0f;
    m[0][2] = 1.0f;
    m[1][1] = -2.0f / 480.0f;
    m[1][2] = -1.0f;
    m[2][2] = 1.0f - a;
    m[2][3] = b;
    m[3][2] = -1.0f;
    wl_gx_direct_projection((const float (*)[4])m, false);
}

TEST the_near_plane_clips(void) {
    WlGxDirectVertex v[3];

    begin(0x000000FFu, false);
    layout(1, 0);
    // depth 1 - 1/w: w 1 at the near plane, beyond it farther
    perspective(1.0f, -1.0f);
    v[0] = vtx(100 * 2, 100 * 2, -2, 0xFFFFFFFFu, 0, 0);
    v[1] = vtx(300 * 2, 100 * 2, -2, 0xFFFFFFFFu, 0, 0);
    v[2] = vtx(200 * 2, 300 * 2, -2, 0xFFFFFFFFu, 0, 0);
    wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, v, 3);
    ASSERT_EQ(0xFFFFFFFFu, px(200, 150));
    ASSERT_EQ(0u, g_last.clipped);
    // the same triangle with one corner nearer than the near plane (w 0.5): cut where it crosses
    v[2] = vtx(200 * 0.5f, 300 * 0.5f, -0.5f, 0xFF0000FFu, 0, 0);
    wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, v, 3);
    ASSERT_EQ(0u, g_last.clipped);
    ASSERT(g_last.written > 0u);
    ASSERT(g_last.y1 < 300.0f);
    // all of it behind the eye: nothing
    v[0].position[2] = v[1].position[2] = v[2].position[2] = 2.0f;
    wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, v, 3);
    ASSERT_EQ(1u, g_last.clipped);
    ASSERT_EQ(0u, g_last.written);
    end();
    PASS();
}

// HW2 errata 1.2 (wl_gxsoft_clip_model): a triangle across w = 0 whose colours differ is counted in either
// model; the console's (screen-space colours, the clip point's extrapolated and held) draws it otherwise
TEST colours_across_w0_as_the_console_draws_them(void) {
    WlGxDirectVertex v[3];
    static uint8_t first[640 * 528 * 4];
    unsigned model, differ = 0, bright = 0, i;

    for (model = 0; model < 2; model++) {
        begin(0x000000FFu, false);
        if (model == 1) {
            wl_gxsoft_clip_model(WL_GXSOFT_CLIP_HARDWARE);
        }
        layout(1, 0);
        perspective(1.0f, -1.0f);
        v[0] = vtx(100 * 4, 100 * 4, -4, 0x808080FFu, 0, 0);
        v[1] = vtx(300 * 4, 100 * 4, -4, 0x808080FFu, 0, 0);
        // (behind the eye, w -2: its colour darker)
        v[2] = vtx(200 * -2.0f, 300 * -2.0f, 2, 0x404040FFu, 0, 0);
        wl_gx_direct_draw(WL_GX_DIRECT_TRIANGLES, v, 3);
        ASSERT_EQ(1u, g_last.straddling);
        ASSERT(g_last.written > 0u);
        if (model == 0) {
            memcpy(first, wl_gxsoft_efb(), sizeof first);
        } else {
            const uint8_t *e = wl_gxsoft_efb();

            for (i = 0; i < 640u * 528u; i++) {
                differ += memcmp(&first[i * 4u], &e[i * 4u], 3) != 0 ? 1u : 0u;
                bright += e[i * 4u] > 0x90u ? 1u : 0u;
            }
        }
        end();
    }
    // (extrapolated past the front's 0x80 away from the dark corner: brighter than any vertex)
    ASSERT(differ > 0u);
    ASSERT(bright > 0u);
    PASS();
}

// the depth quad() stores for its z (z/w = z - 1 in [-1, -1/2]): the console's, ceil(2^24 (1 + z/w)) a step up
// (gxsoft's vertex_depth), or Z z rounded (WL_GXSOFT_DEPTHOLD)
static uint32_t quad_depth(float z) {
    if (getenv("WL_GXSOFT_DEPTHOLD") != NULL) {
        return (uint32_t)((double)z * 16777215.0 + 0.5);
    }
    return (uint32_t)ceil(ldexp(1.0 + (double)(z - 1.0f), 24)) + 1u;
}

TEST the_depth_test_and_its_place(void) {
    WlTevProgram tev;
    uint32_t texels[16], z3;
    WlGxTexObj tex;
    void *image;
    unsigned i;

    begin(0x000000FFu, false);
    layout(1, 0);
    wl_gx_direct_zmode(true, WL_GX_LEQUAL, true);
    quad(0, 0, 32, 32, 0.3f, 0xFF0000FFu, 0, 0);
    quad(16, 16, 48, 48, 0.7f, 0x00FF00FFu, 0, 0);
    ASSERT_EQ(0xFF0000FFu, px(20, 20));
    ASSERT_EQ(0x00FF00FFu, px(40, 40));
    ASSERT_EQ(256u, g_last.z_failed);
    z3 = quad_depth(0.3f);
    ASSERT_EQ(z3, wl_gxsoft_depth(10, 10));
    // without the test, no update either
    wl_gx_direct_zmode(false, WL_GX_ALWAYS, true);
    quad(0, 0, 8, 8, 0.9f, 0x0000FFFFu, 0, 0);
    ASSERT_EQ(z3, wl_gxsoft_depth(4, 4));
    // a texel the alpha test discards: depth written before texturing, not after
    for (i = 0; i < 16; i++) {
        texels[i] = 0xFFFFFF00u;
    }
    image = texture(&tex, WL_GX_TEX_RGBA8, 4, 4, texels, NULL, WL_GX_WRAP_CLAMP, WL_GX_FILTER_NEAREST,
                    WL_GX_FILTER_NEAREST);
    wl_gx_direct_texture(0, &tex, NULL, NULL);
    layout(1, 1);
    wl_tev_recipe(&tev, WL_GX_RECIPE_TEX_MODULATE);
    wl_tev_apply_unchecked(&tev);
    wl_gx_direct_alpha_compare(WL_GX_GREATER, 0);
    wl_gx_direct_zmode(true, WL_GX_ALWAYS, true);
    wl_gx_direct_zcompare_early(false);
    quad(100, 0, 110, 10, 0.1f, 0xFFFFFFFFu, 1, 1);
    ASSERT_EQ(100u, g_last.alpha_failed);
    ASSERT_EQ(0x00FFFFFFu, wl_gxsoft_depth(105, 5));
    wl_gx_direct_zcompare_early(true);
    quad(100, 0, 110, 10, 0.1f, 0xFFFFFFFFu, 1, 1);
    ASSERT_EQ(quad_depth(0.1f), wl_gxsoft_depth(105, 5));
    ASSERT_EQ(0x000000FFu, px(105, 5));
    free(image);
    end();
    PASS();
}

TEST blending_and_the_efb_formats(void) {
    begin(0x000000FFu, true);
    layout(1, 0);
    // RGBA6: six bits a channel, widened as a copy widens them; dithered (GXInit's: GX.pdf 11.4 Equation 11-7,
    // ((c - (c >> 6)) << 2 + B[y & 3][x & 3]) >> 4 for a colour channel, the alpha truncated), and without the dither
    // truncated
    quad(0, 0, 16, 16, 0.5f, 0x80402010u, 0, 0);
    ASSERT_EQ_FMT(0x7D3C2010u, px(4, 4), "%08x"); // (B 0: 31, 15, 8)
    ASSERT_EQ_FMT(0x7D412010u, px(5, 5), "%08x"); // (B 4 at (1, 1): 31, 16, 8)
    ASSERT_EQ_FMT(0x82412010u, px(4, 7), "%08x"); // (B 15 at (0, 3): 32, 16, 8)
    wl_gx_direct_dither(false);
    quad(0, 0, 16, 16, 0.5f, 0x80402010u, 0, 0);
    ASSERT_EQ_FMT(0x82412010u, px(4, 4), "%08x");
    wl_gx_direct_dither(true);
    // half-transparent blue over red: src alpha, 1 - src alpha
    quad(0, 0, 16, 16, 0.5f, 0xFF0000FFu, 0, 0);
    wl_gx_direct_blend(WL_GX_BM_BLEND, WL_GX_BL_SRCALPHA, WL_GX_BL_INVSRCALPHA);
    quad(0, 0, 16, 16, 0.5f, 0x0000FF80u, 0, 0);
    ASSERT(near_rgba(px(4, 4), 0x7F0080BFu, 4));
    // additive: one, one
    wl_gx_direct_blend(WL_GX_BM_BLEND, WL_GX_BL_ONE, WL_GX_BL_ONE);
    quad(0, 0, 16, 16, 0.5f, 0x00400000u, 0, 0);
    ASSERT(near_rgba(px(4, 4), 0x7F4080BFu, 4));
    // destination minus source
    wl_gx_direct_blend(WL_GX_BM_SUBTRACT, WL_GX_BL_ONE, WL_GX_BL_ONE);
    quad(0, 0, 16, 16, 0.5f, 0x40000000u, 0, 0);
    ASSERT(near_rgba(px(4, 4), 0x3F4080BFu, 4));
    // the colour updates: alpha only
    wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    wl_gx_direct_color_update(false, true);
    quad(0, 0, 16, 16, 0.5f, 0xFFFFFF00u, 0, 0);
    ASSERT(near_rgba(px(4, 4), 0x3F408000u, 4));
    end();
    // RGB8: eight bits, the alpha reads 255
    begin(0x000000FFu, false);
    layout(1, 0);
    quad(0, 0, 16, 16, 0.5f, 0x80402010u, 0, 0);
    ASSERT_EQ(0x804020FFu, px(4, 4));
    end();
    PASS();
}

// the EFB's format chosen before the software GX attaches (as the play harness's screenshots attach
// it mid-run): kept, so a destination alpha reads what was written, not 255 (a light added by
// DSTALPHA came out at full strength, the a10 tunnel washed out under the flashlight)
TEST the_efb_format_set_before_attaching_is_kept(void) {
    WlGxSoftConfig cfg;

    wl_gxsoft_detach();
    wl_gx_set_efb_alpha(true);
    memset(&cfg, 0, sizeof cfg);
    cfg.frame = on_frame;
    cfg.draw = on_draw;
    wl_gx_init();
    wl_gx_peek_alpha(WL_GX_PEEK_ALPHA_EFB);
    wl_host_gx_direct_reset();
    ASSERT_EQ(WL_OK, wl_gxsoft_attach(&cfg));
    wl_gx_begin_frame(0x00000000u);
    // (the clear's alpha 0 kept by RGBA6; RGB8 would read 255)
    ASSERT_EQ(0u, px(4, 4) & 0xFFu);
    wl_gx_end_frame();
    wl_gxsoft_detach();
    wl_gx_set_efb_alpha(false);
    wl_gx_shutdown();
    PASS();
}

// the decoded images kept by what they are, not where: the same texture at two addresses decoded
// once (so a host run decodes the same whatever the heap's layout), and a texture changed in place
// decoded again once the texture cache is emptied
TEST decoded_textures_kept_by_their_bytes(void) {
    static const uint32_t a[4] = {0xFF0000FFu, 0x00FF00FFu, 0x0000FFFFu, 0xFFFFFFFFu};
    WlGxTexObj first, second;
    WlGxSoftStats stats;
    void *one, *two;
    uint32_t decoded;

    begin(0x000000FFu, false);
    layout(1, 1);
    texture_replace();
    one = texture(&first, WL_GX_TEX_RGBA8, 2, 2, a, NULL, WL_GX_WRAP_CLAMP, WL_GX_FILTER_NEAREST,
                  WL_GX_FILTER_NEAREST);
    two = texture(&second, WL_GX_TEX_RGBA8, 2, 2, a, NULL, WL_GX_WRAP_CLAMP, WL_GX_FILTER_NEAREST,
                  WL_GX_FILTER_NEAREST);
    wl_gxsoft_stats(&stats);
    decoded = stats.textures_decoded;
    wl_gx_direct_texture(0, &first, NULL, NULL);
    quad(0, 0, 16, 16, 0.5f, 0xFFFFFFFFu, 1, 1);
    wl_gx_direct_texture(0, &second, NULL, NULL);
    quad(16, 0, 32, 16, 0.5f, 0xFFFFFFFFu, 1, 1);
    wl_gxsoft_stats(&stats);
    ASSERT_EQ(decoded + 1u, stats.textures_decoded);
    ASSERT_EQ(px(2, 2), px(18, 2));
    // (the second's bytes changed in place: decoded again after the cache is emptied)
    memset(two, 0, 16);
    wl_gx_tex_invalidate();
    wl_gx_direct_texture(0, &second, NULL, NULL);
    quad(32, 0, 48, 16, 0.5f, 0xFFFFFFFFu, 1, 1);
    wl_gxsoft_stats(&stats);
    ASSERT_EQ(decoded + 2u, stats.textures_decoded);
    ASSERT_EQ(0x00000000u, px(34, 2) & 0xFFFFFF00u);
    free(one);
    free(two);
    end();
    PASS();
}

TEST texture_sampling(void) {
    static const uint32_t checker[16] = {
        0xFF0000FFu, 0x00FF00FFu, 0x0000FFFFu, 0xFFFFFFFFu, 0x000000FFu, 0x808080FFu, 0xFF00FFFFu, 0x00FFFFFFu,
        0x400000FFu, 0x004000FFu, 0x000040FFu, 0x404040FFu, 0x800000FFu, 0x008000FFu, 0x000080FFu, 0x202020FFu};
    static const uint32_t level1[4] = {0x102030FFu, 0x102030FFu, 0x102030FFu, 0x102030FFu};
    WlGxTexObj tex;
    void *image;

    begin(0x000000FFu, false);
    layout(1, 1);
    texture_replace();
    // nearest: a 4 x 4 texture over 64 x 64 pixels, 16 pixels a texel
    image = texture(&tex, WL_GX_TEX_RGBA8, 4, 4, checker, NULL, WL_GX_WRAP_CLAMP, WL_GX_FILTER_NEAREST,
                    WL_GX_FILTER_NEAREST);
    wl_gx_direct_texture(0, &tex, NULL, NULL);
    quad(0, 0, 64, 64, 0.5f, 0xFFFFFFFFu, 1, 1);
    ASSERT_EQ(0xFF0000FFu, px(2, 2));
    ASSERT_EQ(0x00FF00FFu, px(20, 2));
    ASSERT_EQ(0x202020FFu, px(60, 60));
    // repeat: twice over
    free(image);
    image = texture(&tex, WL_GX_TEX_RGBA8, 4, 4, checker, NULL, WL_GX_WRAP_REPEAT, WL_GX_FILTER_NEAREST,
                    WL_GX_FILTER_NEAREST);
    wl_gx_direct_texture(0, &tex, NULL, NULL);
    quad(100, 0, 164, 64, 0.5f, 0xFFFFFFFFu, 2, 2);
    ASSERT_EQ(0xFF0000FFu, px(132 + 1, 1));
    // bilinear: halfway between two texels' centres
    free(image);
    image = texture(&tex, WL_GX_TEX_RGBA8, 4, 4, checker, NULL, WL_GX_WRAP_CLAMP, WL_GX_FILTER_LINEAR,
                    WL_GX_FILTER_LINEAR);
    wl_gx_direct_texture(0, &tex, NULL, NULL);
    {
        // one pixel whose sample point is at s = 1/4 (between texels 0 and 1 of row 0's centre)
        WlGxDirectVertex v[4];
        float s0 = 0.25f - 0.5f / 640.0f; // (the pixel's centre: GX's sample point, the console's gxconf)
        // (the right corners a 24th past 840: snapped to 840 whether x/w comes a little short, as the console's
        // does, or not: gxsoft's to_screen; at 840 exactly they would land a twelfth in)
        float right = 840.0f + 1.0f / 24.0f;

        v[0] = vtx(200, 200, -0.5f, 0xFFFFFFFFu, s0, 0.125f);
        v[1] = vtx(right, 200, -0.5f, 0xFFFFFFFFu, s0 + 1.0f, 0.125f);
        v[2] = vtx(right, 201, -0.5f, 0xFFFFFFFFu, s0 + 1.0f, 0.125f);
        v[3] = vtx(200, 201, -0.5f, 0xFFFFFFFFu, s0, 0.125f);
        wl_gx_direct_draw(WL_GX_DIRECT_QUADS, v, 4);
        // (an exact coordinate on GX's 1/64-texel grid samples a step under it: gxtex's lin_frac_t; 62/128 of
        // the way, not half; WL_GXSOFT_TEXOLD: half)
        ASSERT(near_rgba(px(200, 200), getenv("WL_GXSOFT_TEXOLD") != NULL ? 0x808000FFu : 0x837B00FFu, 2));
    }
    // levels: shrunk to a quarter, the second level (LINEAR_MIP_NEAREST)
    free(image);
    image = texture(&tex, WL_GX_TEX_RGBA8, 4, 4, checker, level1, WL_GX_WRAP_CLAMP, WL_GX_FILTER_NEAREST_MIP_NEAREST,
                    WL_GX_FILTER_NEAREST);
    wl_gx_direct_texture(0, &tex, NULL, NULL);
    quad(300, 0, 302, 2, 0.5f, 0xFFFFFFFFu, 1, 1);
    ASSERT_EQ(0x102030FFu, px(300, 0));
    // ...and magnified, the first
    quad(300, 100, 364, 164, 0.5f, 0xFFFFFFFFu, 1, 1);
    ASSERT_EQ(0xFF0000FFu, px(301, 101));
    free(image);
    end();
    PASS();
}

TEST cmpr_and_one_map_at_two_coordinates(void) {
    uint32_t texels[64];
    WlGxTexObj tex;
    WlTevProgram tev;
    WlTevStage *s;
    void *image;
    unsigned i;

    begin(0x000000FFu, false);
    // an 8 x 8 CMPR texture: left half red, right half blue (each sub-block one colour: exact)
    for (i = 0; i < 64; i++) {
        texels[i] = (i % 8u) < 4u ? 0xFF0000FFu : 0x0000FFFFu;
    }
    image = texture(&tex, WL_GX_TEX_CMPR, 8, 8, texels, NULL, WL_GX_WRAP_CLAMP, WL_GX_FILTER_NEAREST,
                    WL_GX_FILTER_NEAREST);
    wl_gx_direct_texture(0, &tex, NULL, NULL);
    layout(1, 3);
    // stage 0 reads map 0 at coordinate 0 into REG0, stage 1 the same map at coordinate 1 (s halved),
    // the result their sum
    wl_tev_program_init(&tev);
    s = wl_tev_add_stage(&tev);
    wl_tev_stage_order(s, 0, 0, WL_TEV_NONE);
    wl_tev_stage_color(s, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_TEXC, WL_TEV_ADD, 0, 0, true,
                       WL_TEV_REG0);
    s = wl_tev_add_stage(&tev);
    wl_tev_stage_order(s, 1, 0, WL_TEV_NONE);
    wl_tev_stage_color(s, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_TEXC, WL_TEV_ADD, 0, 0, true,
                       WL_TEV_PREV);
    s = wl_tev_add_stage(&tev);
    wl_tev_stage_color(s, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_ZERO, WL_TEV_CC_CPREV, WL_TEV_ADD, 0, 0, true,
                       WL_TEV_PREV);
    s->color.in[1] = WL_TEV_CC_C0;
    s->color.in[2] = WL_TEV_CC_ONE;
    wl_tev_stage_alpha(s, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_ZERO, WL_TEV_CA_KONST, WL_TEV_ADD, 0, 0, true,
                       WL_TEV_PREV);
    wl_tev_apply_unchecked(&tev);
    quad(0, 0, 64, 64, 0.5f, 0xFFFFFFFFu, 1, 1);
    // on the right: coordinate 0 reads blue, coordinate 1 (s halved) red: their sum
    ASSERT_EQ_FMT(0xFF00FFFFu, px(56, 8), "%08x");
    // on the left both read red
    ASSERT_EQ(0xFF0000FFu, px(8, 8));
    // coordinate 1 not sent but generated from coordinate 0's input (s, t as they are): both read
    // the same texel, blue on the right (its own numbers, s 1, would read blue at the left too)
    {
        static const float same[2][4] = {{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}};
        WlGxDirectLayout l = {1, 1, 0, 2, 0, 0, 0, 0, 0, 0, 0};
        WlGxDirectVertex v[4];
        unsigned n;

        wl_gx_direct_layout(&l);
        wl_gx_direct_texgen(1, WL_GX_DIRECT_TG_INPUT0, same);
        v[0] = vtx(100, 0, -0.5f, 0xFFFFFFFFu, 0, 0);
        v[1] = vtx(164, 0, -0.5f, 0xFFFFFFFFu, 1, 0);
        v[2] = vtx(164, 64, -0.5f, 0xFFFFFFFFu, 1, 1);
        v[3] = vtx(100, 64, -0.5f, 0xFFFFFFFFu, 0, 1);
        for (n = 0; n < 4; n++) {
            v[n].texcoord[1][0] = 1.0f;
        }
        wl_gx_direct_draw(WL_GX_DIRECT_QUADS, v, 4);
        ASSERT_EQ_FMT(0x0000FFFFu, px(156, 8), "%08x");
        ASSERT_EQ_FMT(0xFF0000FFu, px(108, 8), "%08x");
    }
    free(image);
    end();
    PASS();
}

TEST render_target_copies_and_the_back_buffer_put_back(void) {
    WlGxTarget target;
    WlGxTexObj tex;
    WlGxTexDesc d;
    void *memory = aligned_alloc(32, wl_gx_tex_bytes(WL_GX_TEX_RGBA8, 64, 64));

    begin(0x000000FFu, false);
    layout(1, 0);
    // the back buffer drawn: green at its corner
    wl_gx_target_drawn();
    quad(0, 0, 100, 100, 0.5f, 0x00FF00FFu, 0, 0);
    // a target of 64 x 64 takes the EFB: red over part of it
    memset(&target, 0, sizeof target);
    target.id = &target;
    target.memory = memory;
    target.width = target.height = 64;
    target.format = WL_GX_TEX_RGBA8;
    wl_gx_target_use(&target);
    wl_gx_target_clear(true, true, 0x000000FFu, 1.0f, 0, 0, 64, 64);
    wl_gx_direct_begin();
    layout(1, 0);
    wl_gx_direct_viewport(0, 0, 640, 480);
    wl_gx_direct_blend(WL_GX_BM_NONE, WL_GX_BL_ONE, WL_GX_BL_ZERO);
    wl_gx_direct_zmode(false, WL_GX_ALWAYS, false);
    wl_gx_direct_alpha_compare(WL_GX_ALWAYS, 0);
    wl_gx_direct_color_update(true, true);
    {
        WlTevProgram tev;

        wl_tev_recipe(&tev, WL_GX_RECIPE_VERTEX_COLOR);
        wl_tev_apply_unchecked(&tev);
    }
    quad(0, 0, 32, 64, 0.5f, 0xFF0000FFu, 0, 0);
    ASSERT_EQ(0xFF0000FFu, px(10, 10));
    // the back buffer comes back: green again, the target resolved into its memory
    ASSERT(wl_gx_target_use(NULL) != NULL);
    ASSERT_EQ(0x00FF00FFu, px(10, 10));
    ASSERT_EQ(0x00FF00FFu, px(90, 90));
    // the target's image as a texture over the back buffer's middle
    memset(&d, 0, sizeof d);
    d.image = memory;
    d.width = d.height = 64;
    d.format = WL_GX_TEX_RGBA8;
    d.mips = 1;
    wl_gx_tex_init_ex(&tex, &d);
    wl_gx_direct_texture(0, &tex, NULL, NULL);
    layout(1, 1);
    texture_replace();
    quad(200, 200, 264, 264, 0.5f, 0xFFFFFFFFu, 1, 1);
    ASSERT_EQ(0xFF0000FFu, px(210, 230));
    ASSERT_EQ(0x000000FFu, px(250, 230));
    // the display copy
    wl_gx_end_frame();
    ASSERT_EQ(1u, g_frames);
    ASSERT_EQ(640u, g_frame_w);
    ASSERT_EQ(0xFFu, g_frame[(230u * 640u + 210u) * 4u]);
    free(memory);
    end();
    PASS();
}

TEST what_gx_takes_as_it_is_is_flagged(void) {
    WlTevProgram tev;

    begin(0x000000FFu, false);
    // a stage reading colour 1 and texture map 3 at coordinate 2, with one colour sent, no
    // coordinates and nothing in map 3
    layout(1, 0);
    wl_tev_recipe(&tev, WL_GX_RECIPE_TEX_MODULATE);
    tev.stages[0].channel = WL_TEV_CH_COLOR1A1;
    tev.stages[0].texcoord = 2;
    tev.stages[0].texmap = 3;
    wl_tev_apply_unchecked(&tev);
    quad(0, 0, 8, 8, 0.5f, 0xFFFFFFFFu, 0, 0);
    ASSERT(g_last.issues & WL_GXSOFT_ISSUE_NO_CHANNEL);
    ASSERT(g_last.issues & WL_GXSOFT_ISSUE_NO_TEXCOORD);
    ASSERT(g_last.issues & WL_GXSOFT_ISSUE_NO_TEXTURE);
    // ...which read 0 (the alpha 255: RGB8 has none)
    ASSERT_EQ_FMT(0x000000FFu, px(4, 4), "%08x");
    end();
    PASS();
}

// a pixel of the last frame shown, 0xRRGGBBAA
static uint32_t shown(uint32_t x, uint32_t y) {
    const uint8_t *p = g_frame + ((size_t)y * g_frame_w + x) * 4u;

    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

// a 16:9 picture drawn narrow (wl_gx_draw_narrow): the display copy takes the EFB's columns 160..640
// alone into the screen's 80..560, black beside them, and the frame's clear is of those columns alone
// once the rectangle is as it was at the frame before (the first frame after a change clears all of
// the EFB, as the copy before it did); off again, the display copy whole
TEST a_narrow_display_copy_shows_and_clears_its_columns_alone(void) {
    begin(0x000000FFu, false);
    wl_host_gx_set_widescreen(true);
    ASSERT(wl_gx_draw_narrow(true));
    layout(1, 0);
    quad(0, 0, 640, 480, 0.5f, 0x00FF00FFu, 0, 0);
    (void)wl_gx_end_frame();
    ASSERT_EQ(1u, g_frames);
    ASSERT_EQ(640u, g_frame_w);
    ASSERT_EQ_FMT(0x000000FFu, shown(79, 100), "%08x");
    ASSERT_EQ_FMT(0x00FF00FFu, shown(80, 100), "%08x");
    ASSERT_EQ_FMT(0x00FF00FFu, shown(559, 100), "%08x");
    ASSERT_EQ_FMT(0x000000FFu, shown(560, 100), "%08x");
    // (the frame after the change: all of it cleared)
    wl_gx_begin_frame(0x0000FFFFu);
    ASSERT_EQ_FMT(0x0000FFFFu, px(100, 100), "%08x");
    ASSERT_EQ_FMT(0x0000FFFFu, px(400, 100), "%08x");
    quad(0, 0, 640, 480, 0.5f, 0x00FF00FFu, 0, 0);
    ASSERT_EQ_FMT(0x00FF00FFu, px(0, 100), "%08x");
    (void)wl_gx_end_frame();
    // (the next: the display copy's columns alone; the first 160, never shown, kept)
    wl_gx_begin_frame(0x0000FFFFu);
    ASSERT_EQ_FMT(0x00FF00FFu, px(0, 100), "%08x");
    ASSERT_EQ_FMT(0x00FF00FFu, px(159, 479), "%08x");
    ASSERT_EQ_FMT(0x0000FFFFu, px(160, 0), "%08x");
    ASSERT_EQ_FMT(0x0000FFFFu, px(639, 479), "%08x");
    (void)wl_gx_end_frame();
    ASSERT_EQ_FMT(0x0000FFFFu, shown(80, 0), "%08x");
    ASSERT_EQ_FMT(0x000000FFu, shown(60, 0), "%08x");
    // off (a 4:3 screen): the display copy whole, and its clear all of the EFB at once
    wl_host_gx_set_widescreen(false);
    ASSERT(!wl_gx_draw_narrow(false));
    wl_gx_begin_frame(0xFF0000FFu);
    ASSERT_EQ_FMT(0xFF0000FFu, px(0, 100), "%08x");
    ASSERT_EQ_FMT(0xFF0000FFu, px(400, 100), "%08x");
    (void)wl_gx_end_frame();
    ASSERT_EQ_FMT(0xFF0000FFu, shown(0, 0), "%08x");
    ASSERT_EQ_FMT(0xFF0000FFu, shown(639, 479), "%08x");
    end();
    PASS();
}

// a 4-pixel line of one grey, encoded as the copy encodes it
static void grey_line(uint8_t v, uint8_t out[8]) {
    uint8_t line[16];
    for (unsigned i = 0; i < 16u; i++) {
        line[i] = (i & 3u) == 3u ? 255u : v;
    }
    wl_xfb_encode_line(line, 4, out);
}

// The display copy into the XFB (wl_gxsoft_display_copy): the identity filter (the console's) leaves each line
// as encoded; a deflicker filter weighs the lines above and below; a narrow copy is placed with black bars;
// a Y scale repeats lines; gamma raises; odd columns refused. And attached, the TV's picture of a frame.
TEST the_display_copy_into_the_xfb(void) {
    // a 4 x 4 source in an 8-pixel-wide EFB at column 2: lines 0-1 white, 2-3 black
    uint8_t efb[8 * 4 * 4], xfb[8 * 2 * 8], want[8];
    WlGxSoftDisplayCopy c;
    memset(efb, 0x55, sizeof efb);
    for (uint32_t y = 0; y < 4u; y++) {
        for (uint32_t x = 2; x < 6u; x++) {
            uint8_t v = y < 2u ? 255u : 0u;
            efb[(y * 8u + x) * 4u] = efb[(y * 8u + x) * 4u + 1u] = efb[(y * 8u + x) * 4u + 2u] = v;
        }
    }
    wl_gxsoft_display_copy_default(&c);
    ASSERT_EQ(21, c.vfilter[2]);
    ASSERT_EQ(10u, c.gamma10);
    ASSERT_EQ(4u, wl_gxsoft_display_copy_lines(&c, 4));
    // narrow: the source's 4 columns at XFB column 2 of 8, the bars black
    ASSERT_EQ(WL_OK, wl_gxsoft_display_copy(efb, 8, 2, 4, 4, 2, 8, &c, xfb));
    for (uint32_t y = 0; y < 4u; y++) {
        const uint8_t *l = xfb + y * 16u;
        grey_line(y < 2u ? 255u : 0u, want);
        ASSERT_MEM_EQ(want, l + 4, 8);
        ASSERT_EQ_FMT(WL_XFB_BLACK, (uint32_t)l[0] << 24 | (uint32_t)l[1] << 16 | (uint32_t)l[2] << 8 | l[3], "%08x");
        ASSERT_EQ_FMT(WL_XFB_BLACK, (uint32_t)l[12] << 24 | (uint32_t)l[13] << 16 | (uint32_t)l[14] << 8 | l[15], "%08x");
    }
    // a deflicker filter (8,8,10,12,10,8,8: a quarter above, a half the line, a quarter below), clamped at the edges
    static const uint8_t soft[7] = {8, 8, 10, 12, 10, 8, 8};
    memcpy(c.vfilter, soft, sizeof soft);
    ASSERT_EQ(WL_OK, wl_gxsoft_display_copy(efb, 8, 2, 4, 4, 0, 4, &c, xfb));
    grey_line(255, want); // (line 0: its "above" itself, white)
    ASSERT_MEM_EQ(want, xfb, 8);
    grey_line((255 * 48 + 32) >> 6, want); // (line 1: a quarter of black below)
    ASSERT_MEM_EQ(want, xfb + 8, 8);
    grey_line((255 * 16 + 32) >> 6, want); // (line 2: a quarter of white above)
    ASSERT_MEM_EQ(want, xfb + 16, 8);
    grey_line(0, want);
    ASSERT_MEM_EQ(want, xfb + 24, 8);
    // a Y scale to 8 lines: each source line twice
    wl_gxsoft_display_copy_default(&c);
    c.lines = 8;
    ASSERT_EQ(8u, wl_gxsoft_display_copy_lines(&c, 4));
    ASSERT_EQ(WL_OK, wl_gxsoft_display_copy(efb, 8, 2, 4, 4, 0, 4, &c, xfb));
    ASSERT_MEM_EQ(xfb + 16, xfb + 24, 8);
    grey_line(0, want);
    ASSERT_MEM_EQ(want, xfb + 32, 8);
    grey_line(255, want);
    ASSERT_MEM_EQ(want, xfb + 24, 8);
    // gamma 2.2 brightens a grey (255 * (128 / 255)^(1 / 2.2) = 186)
    uint8_t mid[4 * 4 * 2], one[8];
    memset(mid, 128, sizeof mid);
    wl_gxsoft_display_copy_default(&c);
    c.gamma10 = 22;
    ASSERT_EQ(WL_OK, wl_gxsoft_display_copy(mid, 4, 0, 4, 2, 0, 4, &c, one));
    grey_line(186, want);
    ASSERT_MEM_EQ(want, one, 8);
    // refused: an odd column, a copy past the XFB's width
    ASSERT_EQ(WL_ERR_ARG, wl_gxsoft_display_copy(efb, 8, 1, 4, 4, 0, 8, &c, xfb));
    ASSERT_EQ(WL_ERR_ARG, wl_gxsoft_display_copy(efb, 8, 2, 4, 4, 6, 8, &c, xfb));
    // attached: a frame's TV picture, drawn narrow as the console's, the picture's columns 80..559 between black bars
    g_want_tv = true;
    begin(0x000000FFu, false);
    g_want_tv = false;
    wl_host_gx_set_widescreen(true);
    ASSERT(wl_gx_draw_narrow(true));
    layout(1, 0);
    quad(0, 0, 640, 480, 0.5f, 0xFFFFFFFFu, 0, 0);
    (void)wl_gx_end_frame();
    ASSERT_EQ(1u, g_tvs);
    ASSERT_EQ(640u, g_tv_w);
    ASSERT_EQ(480u, g_tv_lines);
    const uint8_t *l = g_tv + 100u * 640u * 2u;
    ASSERT_EQ(16, l[78 * 2]);   // (a bar's luma)
    ASSERT_EQ(235, l[80 * 2]);  // (the picture's first column, white)
    ASSERT_EQ(235, l[559 * 2]); // (its last)
    ASSERT_EQ(16, l[560 * 2]);
    uint8_t rgb[640 * 3];
    wl_xfb_decode_line(l, 640, rgb, 3, false);
    ASSERT_EQ(255, rgb[300 * 3]);
    ASSERT_EQ(0, rgb[10 * 3]);
    wl_host_gx_set_widescreen(false);
    (void)wl_gx_draw_narrow(false);
    end();
    PASS();
}

// skinarrays: a skinned strip on GX's matrix palette (each vertex its matrix's byte), lit through each matrix's
// normal matrix, its positions and normals read from an array of the processor's words at each vertex's index beside
// its matrix byte and colour word (wl_gx_direct_vertices_matrix_index): the EFB to the byte the strip's of the same
// vertices sent whole
TEST a_palette_strip_from_arrays_as_sent_whole(void) {
    static uint8_t first[640 * 528 * 4];
    static uint32_t rows[8][6];
    static uint8_t matrix[8];
    static const uint32_t seq[8] = {0, 1, 2, 3, 4, 5, 6, 7};
    const float m[2][3][4] = {{{1, 0, 0, 100}, {0, 1, 0, 100}, {0, 0, 1, -0.5f}},
                              {{0.8f, -0.6f, 0, 200}, {0.6f, 0.8f, 0, 120}, {0, 0, 1, -0.5f}}};
    const float nm[2][3][3] = {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, {{0.8f, -0.6f, 0}, {0.6f, 0.8f, 0}, {0, 0, 1}}};
    const uint32_t color = 0xFFFFFF80u;
    uint32_t words[8][8], v, run, differ = 0, lit = 0, i;
    WlGxDirectLayout l;
    WlGxDirectLighting light;
    WlTevProgram tev;

    for (v = 0; v < 8; v++) {
        // (a strip of four quads, its last four vertices on matrix 1: a bent joint)
        const float f[6] = {40.0f * (float)(v / 2u), 80.0f * (float)(v & 1u), 0.0f, 0.0f, v & 1u ? 0.6f : 0.0f,
                            v & 1u ? 0.8f : 1.0f};

        memcpy(rows[v], f, sizeof f);
        matrix[v] = v >= 4u ? 3u : 0u;
        words[v][0] = matrix[v];
        memcpy(&words[v][1], f, sizeof f);
        words[v][7] = color;
    }
    for (run = 0; run < 2u; run++) {
        begin(0x000000FFu, false);
        memset(&l, 0, sizeof l);
        l.colors = 1;
        l.lit = 1;
        l.matrix_index = 1;
        l.indexed = run == 1u ? (uint16_t)(1u << WL_GX_DIRECT_ARRAY_POSITION | 1u << WL_GX_DIRECT_ARRAY_NORMAL) : 0u;
        wl_gx_direct_layout(&l);
        memset(&light, 0, sizeof light);
        light.normal_matrix[0][0] = light.normal_matrix[1][1] = light.normal_matrix[2][2] = 1.0f;
        light.direction[0][1] = 1.0f;
        light.color[0][0] = light.color[0][1] = light.color[0][2] = 220;
        light.ambient[0][0] = light.ambient[0][1] = light.ambient[0][2] = 20;
        light.clamped = 1;
        wl_gx_direct_lighting(&light);
        wl_gx_direct_position_matrices(m, 2);
        wl_gx_direct_normal_matrices(nm, 2);
        wl_tev_recipe(&tev, WL_GX_RECIPE_VERTEX_COLOR);
        wl_tev_apply_unchecked(&tev);
        wl_gx_direct_primitive_begin(WL_GX_DIRECT_TRIANGLE_STRIP, 8);
        if (run == 1u) {
            wl_gx_direct_array_words(WL_GX_DIRECT_ARRAY_POSITION, rows[0], sizeof rows[0]);
            wl_gx_direct_array_words(WL_GX_DIRECT_ARRAY_NORMAL, &rows[0][3], sizeof rows[0]);
            wl_gx_direct_vertices_matrix_index(matrix, seq, 0, 8, &color, 1);
        } else {
            for (v = 0; v < 8; v++) {
                wl_gx_direct_vertex_words(words[v], 8);
            }
        }
        wl_gx_direct_primitive_end();
        ASSERT(g_last.written > 0u);
        if (run == 0u) {
            memcpy(first, wl_gxsoft_efb(), sizeof first);
            for (i = 0; i < 640u * 528u; i++) {
                lit += first[i * 4u] > 0x10u ? 1u : 0u;
            }
        } else {
            differ = (uint32_t)(memcmp(first, wl_gxsoft_efb(), sizeof first) != 0);
        }
        end();
    }
    ASSERT(lit > 1000u);
    ASSERT_EQ(0u, differ);
    PASS();
}

SUITE(gxsoft_suite) {
    RUN_TEST(the_fill_rule_at_gx_sample_point);
    RUN_TEST(culling_by_the_screen_winding);
    RUN_TEST(the_near_plane_clips);
    RUN_TEST(colours_across_w0_as_the_console_draws_them);
    RUN_TEST(the_depth_test_and_its_place);
    RUN_TEST(blending_and_the_efb_formats);
    RUN_TEST(the_efb_format_set_before_attaching_is_kept);
    RUN_TEST(texture_sampling);
    RUN_TEST(decoded_textures_kept_by_their_bytes);
    RUN_TEST(cmpr_and_one_map_at_two_coordinates);
    RUN_TEST(render_target_copies_and_the_back_buffer_put_back);
    RUN_TEST(what_gx_takes_as_it_is_is_flagged);
    RUN_TEST(a_narrow_display_copy_shows_and_clears_its_columns_alone);
    RUN_TEST(the_display_copy_into_the_xfb);
    RUN_TEST(a_palette_strip_from_arrays_as_sent_whole);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(gxsoft_suite);
    GREATEST_MAIN_END();
}
