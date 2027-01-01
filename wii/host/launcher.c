// SPDX-License-Identifier: MIT
// The launcher's screen and its file: see launcher.h.
#include "host/launcher.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wl/platform/overlay.h"
#include "wl/platform/platform.h"
#include "wl/platform/xfb.h"

#define TAG "launcher"

// ---- the choices' file ---------------------------------------------------------------------------------------------

static const struct {
    const char *key;
    size_t offset;
} kKeys[] = {
    {"sound", offsetof(WlPs2LauncherChoices, sound)},
    {"every_frame", offsetof(WlPs2LauncherChoices, every_frame)},
    {"diagnostics", offsetof(WlPs2LauncherChoices, diagnostics)},
};
#define KEY_COUNT (sizeof kKeys / sizeof kKeys[0])
#define FILE_MAX 1024u

void wl_ps2_launcher_defaults(WlPs2LauncherChoices *c) {
    memset(c, 0, sizeof *c);
    c->sound = true;
}

static bool is_space(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r';
}

bool wl_ps2_launcher_parse(const char *text, size_t size, WlPs2LauncherChoices *c) {
    WlPs2LauncherChoices got;
    wl_ps2_launcher_defaults(&got);
    wl_ps2_launcher_defaults(c);
    size_t at = 0;
    while (at < size) {
        size_t end = at;
        while (end < size && text[end] != '\n') {
            end++;
        }
        size_t a = at, b = end;
        at = end + 1;
        while (a < b && is_space(text[a])) {
            a++;
        }
        while (b > a && is_space(text[b - 1])) {
            b--;
        }
        if (a == b || text[a] == '#') {
            continue;
        }
        size_t eq = a;
        while (eq < b && text[eq] != '=') {
            eq++;
        }
        if (eq == b || eq == a) {
            return false; // not key=value
        }
        size_t key_end = eq, v = eq + 1;
        while (key_end > a && is_space(text[key_end - 1])) {
            key_end--;
        }
        while (v < b && is_space(text[v])) {
            v++;
        }
        if (b - v != 1 || (text[v] != '0' && text[v] != '1')) {
            return false; // a value other than 0 or 1
        }
        for (size_t k = 0; k < KEY_COUNT; k++) {
            if (strlen(kKeys[k].key) == key_end - a && memcmp(kKeys[k].key, text + a, key_end - a) == 0) {
                *(bool *)((char *)&got + kKeys[k].offset) = text[v] == '1';
            }
        }
    }
    *c = got;
    return true;
}

size_t wl_ps2_launcher_format(const WlPs2LauncherChoices *c, char *out, size_t size) {
    int n = snprintf(out, size, "# The launcher's choices (wii/host/launcher.h): 1 on, 0 off\n");
    for (size_t k = 0; k < KEY_COUNT && n >= 0 && (size_t)n < size; k++) {
        const int more = snprintf(out + n, size - (size_t)n, "%s=%d\n", kKeys[k].key, *(const bool *)((const char *)c + kKeys[k].offset) ? 1 : 0);
        n = more < 0 ? -1 : n + more;
    }
    return n < 0 || (size_t)n >= size ? 0u : (size_t)n;
}

// The file's state as read: 0 read, 1 missing, 2 damaged
static int load(const char *path, WlPs2LauncherChoices *c) {
    char text[FILE_MAX];
    WlPlatformFile *f = NULL;
    wl_ps2_launcher_defaults(c);
    if (wl_platform_fs_open(path, WL_FILE_READ, &f) != WL_OK) {
        return 1;
    }
    const uint64_t size = wl_platform_fs_size(f);
    const bool read = size <= FILE_MAX && wl_platform_fs_read_at(f, 0, text, (uint32_t)size) == WL_OK;
    wl_platform_fs_close(f);
    return read && wl_ps2_launcher_parse(text, (size_t)size, c) ? 0 : 2;
}

static WlResult save(const char *path, const WlPs2LauncherChoices *c) {
    char text[256];
    const size_t n = wl_ps2_launcher_format(c, text, sizeof text);
    WlPlatformFile *f = NULL;
    WlResult r = n == 0 ? WL_ERR_LIMIT : wl_platform_fs_open(path, WL_FILE_WRITE_NEW, &f);
    if (r != WL_OK) {
        return r;
    }
    r = wl_platform_fs_write(f, text, (uint32_t)n);
    if (r == WL_OK) {
        r = wl_platform_fs_flush(f);
    }
    wl_platform_fs_close(f);
    return r;
}

// ---- the controllers ------------------------------------------------------------------------------------------------

enum { NAV_UP = 1, NAV_DOWN = 2, NAV_LEFT = 4, NAV_RIGHT = 8, NAV_A = 16, NAV_B = 32, NAV_START = 64, NAV_HOME = 128 };
#define NAV_DIRS (NAV_UP | NAV_DOWN | NAV_LEFT | NAV_RIGHT)
#define REPEAT_FIRST 22 // frames before a held direction repeats
#define REPEAT_NEXT 6
#define STICK 50        // of 127: a stick pushed this far is its direction
#define PRESS_FRAMES 4  // a --launcher-press is held this long

static const struct {
    const char *name;
    unsigned bit;
} kButtons[] = {
    {"up", NAV_UP}, {"down", NAV_DOWN}, {"left", NAV_LEFT}, {"right", NAV_RIGHT},
    {"a", NAV_A},   {"b", NAV_B},       {"start", NAV_START}, {"home", NAV_HOME},
};

// "<frame>:<button>[+<button>...]": its frame and buttons, or false
static bool parse_press(const char *word, uint32_t *frame, unsigned *bits) {
    char *end = NULL;
    const unsigned long n = word != NULL ? strtoul(word, &end, 10) : 0;
    if (word == NULL || end == word || *end != ':') {
        return false;
    }
    *frame = (uint32_t)n;
    *bits = 0;
    const char *p = end + 1;
    while (*p != '\0') {
        size_t len = strcspn(p, "+");
        bool known = false;
        for (size_t i = 0; i < sizeof kButtons / sizeof kButtons[0]; i++) {
            if (strlen(kButtons[i].name) == len && strncmp(kButtons[i].name, p, len) == 0) {
                *bits |= kButtons[i].bit;
                known = true;
            }
        }
        if (!known) {
            return false;
        }
        p += len;
        if (*p == '+') {
            p++;
        }
    }
    return *bits != 0;
}

bool wl_ps2_launcher_press_valid(const char *word) {
    uint32_t frame;
    unsigned bits;
    return parse_press(word, &frame, &bits);
}

static unsigned stick_dirs(int x, int y) {
    return (y > STICK ? NAV_UP : 0u) | (y < -STICK ? NAV_DOWN : 0u) | (x < -STICK ? NAV_LEFT : 0u) | (x > STICK ? NAV_RIGHT : 0u);
}

// What is held on every controller, as the menu's buttons. A Wii Remote alone is held sideways (its D-pad turned a
// quarter: its RIGHT is up), 2 or A choose, 1 or B go back; with a Nunchuk it is upright (the D-pad as it is, the
// stick too). A Classic Controller: its D-pad and left stick, a, b, +. A GameCube controller: its D-pad and stick,
// A, B, START.
static unsigned nav_held(const WlRawInput *in) {
    unsigned held = 0;
    for (uint32_t i = 0; i < WL_INPUT_MAX_PADS; i++) {
        const WlRawPad *p = &in->pads[i];
        if (!p->connected) {
            continue;
        }
        held |= (p->buttons & WL_PAD_UP ? NAV_UP : 0u) | (p->buttons & WL_PAD_DOWN ? NAV_DOWN : 0u) |
                (p->buttons & WL_PAD_LEFT ? NAV_LEFT : 0u) | (p->buttons & WL_PAD_RIGHT ? NAV_RIGHT : 0u) |
                (p->buttons & WL_PAD_A ? NAV_A : 0u) | (p->buttons & WL_PAD_B ? NAV_B : 0u) |
                (p->buttons & WL_PAD_START ? NAV_START : 0u) | stick_dirs(p->stick[0][0], p->stick[0][1]);
    }
    for (uint32_t i = 0; i < WL_INPUT_MAX_REMOTES; i++) {
        const WlRawRemote *r = &in->remotes[i];
        if (!r->connected) {
            continue;
        }
        const uint32_t b = r->buttons;
        held |= (b & WL_WM_HOME ? NAV_HOME : 0u) | (b & WL_WM_PLUS ? NAV_START : 0u);
        if (r->extension == WL_EXT_CLASSIC) {
            held |= (b & WL_CC_UP ? NAV_UP : 0u) | (b & WL_CC_DOWN ? NAV_DOWN : 0u) | (b & WL_CC_LEFT ? NAV_LEFT : 0u) |
                    (b & WL_CC_RIGHT ? NAV_RIGHT : 0u) | (b & WL_CC_A ? NAV_A : 0u) | (b & WL_CC_B ? NAV_B : 0u) |
                    (b & WL_CC_PLUS ? NAV_START : 0u) | (b & WL_CC_HOME ? NAV_HOME : 0u) |
                    stick_dirs(r->stick[0][0], r->stick[0][1]);
        } else if (r->extension == WL_EXT_NUNCHUK) {
            held |= (b & WL_WM_UP ? NAV_UP : 0u) | (b & WL_WM_DOWN ? NAV_DOWN : 0u) | (b & WL_WM_LEFT ? NAV_LEFT : 0u) |
                    (b & WL_WM_RIGHT ? NAV_RIGHT : 0u) | (b & WL_WM_A ? NAV_A : 0u) | (b & WL_WM_B ? NAV_B : 0u) |
                    stick_dirs(r->stick[0][0], r->stick[0][1]);
        } else {
            held |= (b & WL_WM_RIGHT ? NAV_UP : 0u) | (b & WL_WM_LEFT ? NAV_DOWN : 0u) | (b & WL_WM_UP ? NAV_LEFT : 0u) |
                    (b & WL_WM_DOWN ? NAV_RIGHT : 0u) | (b & (WL_WM_2 | WL_WM_A) ? NAV_A : 0u) |
                    (b & (WL_WM_1 | WL_WM_B) ? NAV_B : 0u);
        }
    }
    return held;
}

// ---- drawing --------------------------------------------------------------------------------------------------------
// A frame is a list of shapes (rectangles, rounded or not, and lines of text) over a gradient, drawn into a line of
// RGB at a time and that line into the XFB: no picture of the whole screen is held anywhere but the XFB itself.

#define WIDTH 640
#define HEIGHT 480
#define MAX_FB_WIDTH 720
#define MAX_SHAPES 80
#define POOL_BYTES 2048

// The look: the frame of melee-wii's and Nookery-Wii's launchers in Tekken's colours
#define BG_TOP 0x160C12u
#define BG_BOTTOM 0x2C1420u
#define PANEL 0x3A2230u
#define ACCENT 0xC8323Cu
#define AMBER 0xF0B848u
#define GREEN 0x2ECC71u
#define WHITE 0xF2F4F8u
#define GREY 0xAE9EA8u
#define DARK 0x0A0608u

typedef struct {
    int16_t x, y, w, h;
    uint8_t text, radius, alpha, scale;
    uint32_t rgb;
    const char *chars; // text: in the pool
} Shape;

typedef struct {
    Shape shapes[MAX_SHAPES];
    int count;
    char pool[POOL_BYTES];
    size_t used;
    uint32_t line[WIDTH];
    uint8_t rgba[MAX_FB_WIDTH * 4];
    uint8_t yuyv[MAX_FB_WIDTH * 2];
} Canvas;

static void shape_rect(Canvas *c, int x, int y, int w, int h, int radius, uint32_t rgb, int alpha) {
    if (c->count == MAX_SHAPES) {
        return;
    }
    Shape *s = &c->shapes[c->count++];
    memset(s, 0, sizeof *s);
    s->x = (int16_t)x, s->y = (int16_t)y, s->w = (int16_t)w, s->h = (int16_t)h;
    s->radius = (uint8_t)radius;
    s->alpha = (uint8_t)alpha;
    s->rgb = rgb;
}

// Text at x, y (its top), `scale` pixels to the font's pixel (the font's cell is 6 by 9, a glyph 5 by 7); returns its
// width
static int shape_text(Canvas *c, int x, int y, int scale, uint32_t rgb, const char *text) {
    const size_t len = strlen(text);
    if (c->count == MAX_SHAPES || c->used + len + 1 > POOL_BYTES) {
        return 0;
    }
    char *chars = c->pool + c->used;
    memcpy(chars, text, len + 1);
    c->used += len + 1;
    Shape *s = &c->shapes[c->count++];
    memset(s, 0, sizeof *s);
    s->text = 1;
    s->x = (int16_t)x, s->y = (int16_t)y, s->h = (int16_t)(7 * scale), s->w = (int16_t)wl_overlay_text_width(scale, text);
    s->scale = (uint8_t)scale;
    s->rgb = rgb;
    s->chars = chars;
    return s->w;
}

static int text_width(int scale, const char *text) {
    return wl_overlay_text_width(scale, text);
}

static void shape_text_right(Canvas *c, int right, int y, int scale, uint32_t rgb, const char *text) {
    (void)shape_text(c, right - text_width(scale, text), y, scale, rgb, text);
}

// Text wrapped at spaces to `width` pixels, lines `pitch` apart, at most `lines` of them
static void shape_wrapped(Canvas *c, int x, int y, int width, int pitch, int lines, int scale, uint32_t rgb, const char *text) {
    const size_t per_line = (size_t)(width / (6 * scale));
    char line[96];
    while (*text != '\0' && lines-- > 0) {
        size_t n = strlen(text);
        if (n > per_line) {
            n = per_line;
            while (n > 0 && text[n] != ' ') {
                n--;
            }
            if (n == 0) {
                n = per_line;
            }
        }
        if (n >= sizeof line) {
            n = sizeof line - 1;
        }
        memcpy(line, text, n);
        line[n] = '\0';
        (void)shape_text(c, x, y, scale, rgb, line);
        y += pitch;
        text += n;
        while (*text == ' ') {
            text++;
        }
    }
}

static inline uint32_t blend(uint32_t dst, uint32_t src, int alpha) {
    if (alpha >= 255) {
        return src;
    }
    const uint32_t rb = (((src & 0xFF00FFu) * (uint32_t)alpha) + ((dst & 0xFF00FFu) * (uint32_t)(255 - alpha))) >> 8;
    const uint32_t g = (((src & 0x00FF00u) * (uint32_t)alpha) + ((dst & 0x00FF00u) * (uint32_t)(255 - alpha))) >> 8;
    return (rb & 0xFF00FFu) | (g & 0x00FF00u);
}

// The canvas's line y, into c->line
static void draw_line(Canvas *c, int y) {
    const uint32_t bg = blend(BG_TOP, BG_BOTTOM, y * 255 / (HEIGHT - 1));
    for (int x = 0; x < WIDTH; x++) {
        c->line[x] = bg;
    }
    for (int i = 0; i < c->count; i++) {
        const Shape *s = &c->shapes[i];
        if (y < s->y || y >= s->y + s->h) {
            continue;
        }
        const int yy = y - s->y;
        if (s->text) {
            const int row = yy / s->scale, pitch = 6 * s->scale;
            int pen = s->x;
            for (const char *p = s->chars; *p != '\0'; p++, pen += pitch) {
                const uint8_t bits = wl_overlay_glyph(*p)[row];
                for (int col = 0; col < 5; col++) {
                    if ((bits & (0x10u >> col)) == 0) {
                        continue;
                    }
                    for (int k = 0, px = pen + col * s->scale; k < s->scale; k++, px++) {
                        if (px >= 0 && px < WIDTH) {
                            c->line[px] = s->rgb;
                        }
                    }
                }
            }
            continue;
        }
        // a rectangle, its corners rounded to `radius` with their edges smoothed over a pixel (Nookery-Wii's gfx.c)
        const int r = s->radius * 2 > s->h ? s->h / 2 : s->radius;
        const int cy = yy < r ? r - 1 - yy : yy >= s->h - r ? yy - (s->h - r) : -1;
        for (int xx = 0; xx < s->w; xx++) {
            const int px = s->x + xx;
            if (px < 0 || px >= WIDTH) {
                continue;
            }
            int cover = 255;
            const int cx = xx < r ? r - 1 - xx : xx >= s->w - r ? xx - (s->w - r) : -1;
            if (cx >= 0 && cy >= 0) {
                const int dx = cx * 16 + 8, dy = cy * 16 + 8, d2 = dx * dx + dy * dy, rr = r * 16;
                if (d2 >= (rr + 8) * (rr + 8)) {
                    continue;
                }
                if (d2 > (rr - 8) * (rr - 8)) {
                    int d = 0;
                    while ((d + 1) * (d + 1) <= d2) {
                        d++;
                    }
                    cover = (rr + 8 - d) * 255 / 16;
                    cover = cover < 0 ? 0 : cover > 255 ? 255 : cover;
                }
            }
            c->line[px] = blend(c->line[px], s->rgb, cover * s->alpha / 255);
        }
    }
}

// The shapes into the back XFB, which is then shown at the next retrace. The canvas's 480 lines fill the XFB's lines
// (576 at 50 Hz: some lines twice), and its 640 columns the picture's (narrower on a 16:9 television with the
// picture kept 4:3: wl_platform_video_info's picture_x and picture_width, black beside it).
static void present(Canvas *c) {
    WlVideoInfo vi;
    wl_platform_video_info(&vi);
    // (the frame before on the screen first: the back buffer is then free at once, and the display's wait counts
    // nothing the game's report would show)
    (void)wl_platform_video_wait_shown();
    uint32_t *const fb = (uint32_t *)wl_platform_video_back_buffer();
    const uint32_t width = vi.fb_width > MAX_FB_WIDTH ? MAX_FB_WIDTH : vi.fb_width;
    if (fb == NULL || width == 0) {
        return;
    }
    const uint32_t pic_x = vi.picture_width != 0 && vi.picture_x + vi.picture_width <= width ? vi.picture_x : 0;
    const uint32_t pic_w = vi.picture_width != 0 && vi.picture_x + vi.picture_width <= width ? vi.picture_width : width;
    int drawn = -1;
    memset(c->rgba, 0, sizeof c->rgba);
    for (uint32_t ly = 0; ly < vi.xfb_height; ly++) {
        const int y = (int)(ly * HEIGHT / vi.xfb_height);
        if (y != drawn) {
            draw_line(c, y);
            drawn = y;
            for (uint32_t px = 0; px < pic_w; px++) {
                const uint32_t rgb = c->line[px * WIDTH / pic_w];
                uint8_t *const o = c->rgba + (pic_x + px) * 4u;
                o[0] = (uint8_t)(rgb >> 16), o[1] = (uint8_t)(rgb >> 8), o[2] = (uint8_t)rgb, o[3] = 0xFF;
            }
            wl_xfb_encode_line(c->rgba, width, c->yuyv);
        }
        // (the XFB is the uncached mirror: written a word at a time)
        uint32_t *const out = fb + ly * (vi.fb_width / 2u);
        for (uint32_t k = 0; k < width / 2u; k++) {
            const uint8_t *const q = c->yuyv + k * 4u;
            out[k] = ((uint32_t)q[0] << 24) | ((uint32_t)q[1] << 16) | ((uint32_t)q[2] << 8) | q[3];
        }
    }
    (void)wl_platform_video_present();
}

// ---- the screen -----------------------------------------------------------------------------------------------------

enum { ROW_START, ROW_SOUND, ROW_FRAMES, ROW_DIAGNOSTICS, ROW_EXIT, ROW_COUNT };

#define LEFT 40
#define RIGHT 600
#define ROWS_TOP 110
#define ROW_PITCH 41
#define ROW_HEIGHT 35

typedef struct {
    const WlPs2LauncherInfo *info;
    WlPs2LauncherChoices *choices;
    char title[48];  // the game's name as shown
    char path[96];   // launcher.txt's
    int focus;
} Screen;

static void frame_top(Canvas *c, const Screen *s, const char *heading) {
    c->count = 0;
    c->used = 0;
    (void)shape_text(c, LEFT, 26, 5, WHITE, s->title);
    (void)shape_text(c, LEFT + 2, 72, 2, GREY, "A PS2 GAME RECOMPILED FOR THE WII");
    if (heading != NULL) {
        shape_text_right(c, RIGHT, 40, 2, ACCENT, heading);
    }
    shape_rect(c, LEFT, 96, RIGHT - LEFT, 2, 0, ACCENT, 220);
}

static void footer(Canvas *c, const char *hints) {
    shape_rect(c, 0, 444, WIDTH, 36, 0, DARK, 180);
    (void)shape_text(c, LEFT, 455, 2, GREY, hints);
}

static const char *row_help(const Screen *s, int row) {
    switch (row) {
    case ROW_START:
        return "PLAY WITH THESE CHOICES. THEY ARE KEPT FOR NEXT TIME IN LAUNCHER.TXT, IN THE GAME'S FOLDER.";
    case ROW_SOUND:
        return s->info->sound_given ? "CONFIG.TXT OR THE LOADER'S ARGUMENTS SAY --SOUND: THAT WINS OVER THIS CHOICE."
                                    : "THE GAME'S MUSIC AND SOUND. OFF, THE SOUND CHIP IS NOT MIXED AT ALL: A LITTLE FASTER.";
    case ROW_FRAMES:
        return s->info->draw_every_given >= 0 ? "CONFIG.TXT OR THE LOADER'S ARGUMENTS SAY --DRAW-EVERY: THAT WINS OVER THIS CHOICE."
                                              : "AUTO SKIP: A FRAME AFTER A LATE ONE IS NOT DRAWN, SO THE GAME KEEPS ITS SPEED. EVERY FRAME: ALL "
                                                "ARE DRAWN, THE GAME SLOWER.";
    case ROW_DIAGNOSTICS:
        return "FOR DEVELOPERS: A REPORT EVERY SECOND IN THE LOG ON THE SD CARD, WITH THE HEAP'S CENSUS AND THE "
               "HARDWARE COUNTERS.";
    default:
        return "BACK TO THE HOMEBREW CHANNEL.";
    }
}

static void draw_menu(Canvas *c, const Screen *s) {
    static const char *const kLabels[ROW_COUNT] = {"START", "SOUND", "FRAMES", "DIAGNOSTICS", "EXIT TO THE HOMEBREW CHANNEL"};
    const WlPs2LauncherChoices *ch = s->choices;
    char value[48];
    frame_top(c, s, "LAUNCHER");
    for (int i = 0; i < ROW_COUNT; i++) {
        const int y = ROWS_TOP + i * ROW_PITCH, text_y = y + (ROW_HEIGHT - 14) / 2;
        const bool on = i == s->focus;
        shape_rect(c, LEFT, y, RIGHT - LEFT, ROW_HEIGHT, 10, on ? ACCENT : PANEL, on ? 255 : 235);
        if (on) {
            shape_rect(c, LEFT, y, 6, ROW_HEIGHT, 3, AMBER, 255);
        }
        (void)shape_text(c, LEFT + 22, text_y, 2, WHITE, kLabels[i]);
        const uint32_t value_rgb = on ? WHITE : AMBER;
        value[0] = '\0';
        switch (i) {
        case ROW_START:
            shape_text_right(c, RIGHT - 16, text_y, 2, on ? WHITE : GREY, s->title);
            break;
        case ROW_SOUND:
            if (s->info->sound_given) {
                snprintf(value, sizeof value, "ON (CONFIG.TXT)");
            } else {
                snprintf(value, sizeof value, "< %s >", ch->sound ? "ON" : "OFF");
            }
            break;
        case ROW_FRAMES:
            if (s->info->draw_every_given == 0) {
                snprintf(value, sizeof value, "AUTO SKIP (CONFIG.TXT)");
            } else if (s->info->draw_every_given == 1) {
                snprintf(value, sizeof value, "EVERY FRAME (CONFIG.TXT)");
            } else if (s->info->draw_every_given > 1) {
                snprintf(value, sizeof value, "1 IN %d (CONFIG.TXT)", s->info->draw_every_given);
            } else {
                snprintf(value, sizeof value, "< %s >", ch->every_frame ? "EVERY FRAME" : "AUTO SKIP");
            }
            break;
        case ROW_DIAGNOSTICS: {
            // the tick box
            const int bx = RIGHT - 16 - 22, by = y + (ROW_HEIGHT - 22) / 2;
            shape_rect(c, bx, by, 22, 22, 0, on ? WHITE : GREY, 255);
            shape_rect(c, bx + 2, by + 2, 18, 18, 0, on ? ACCENT : PANEL, 255);
            if (ch->diagnostics) {
                shape_rect(c, bx + 5, by + 5, 12, 12, 0, on ? WHITE : GREEN, 255);
            }
            break;
        }
        default:
            break;
        }
        if (value[0] != '\0') {
            const bool given = (i == ROW_SOUND && s->info->sound_given) || (i == ROW_FRAMES && s->info->draw_every_given >= 0);
            shape_text_right(c, RIGHT - 16, text_y, 2, given ? (on ? WHITE : GREY) : value_rgb, value);
        }
    }
    // the chosen row's help
    const int help_y = ROWS_TOP + ROW_COUNT * ROW_PITCH + 2;
    shape_rect(c, LEFT, help_y, RIGHT - LEFT, 66, 10, PANEL, 160);
    shape_wrapped(c, LEFT + 14, help_y + 10, RIGHT - LEFT - 28, 18, 3, 2, WHITE, row_help(s, s->focus));
    // what was found
    char line[128];
    shape_rect(c, LEFT + 2, 396, 10, 10, 5, s->info->disc != NULL ? GREEN : AMBER, 255);
    (void)shape_text(c, LEFT + 20, 394, 2, GREY, "DISC");
    snprintf(line, sizeof line, "%s", s->info->disc != NULL ? s->info->disc : "-");
    (void)shape_text(c, LEFT + 130, 394, 2, WHITE, line);
    shape_rect(c, LEFT + 2, 416, 10, 10, 5, GREEN, 255);
    (void)shape_text(c, LEFT + 20, 414, 2, GREY, "CHOICES");
    (void)shape_text(c, LEFT + 130, 414, 2, WHITE, s->path);
    footer(c, "A: CHOOSE    < >: CHANGE    HOME: EXIT");
}

static void draw_starting(Canvas *c, const Screen *s) {
    char line[80];
    frame_top(c, s, NULL);
    snprintf(line, sizeof line, "STARTING %s ...", s->title);
    (void)shape_text(c, (WIDTH - text_width(3, line)) / 2, 230, 3, WHITE, line);
    footer(c, "");
}

static const char *row_name(int row) {
    static const char *const kNames[ROW_COUNT] = {"Start", "Sound", "Frames", "Diagnostics", "Exit"};
    return row >= 0 && row < ROW_COUNT ? kNames[row] : "?";
}

static void describe(const WlPs2LauncherChoices *c, char *out, size_t size) {
    snprintf(out, size, "sound %s, frames %s, diagnostics %s", c->sound ? "on" : "off", c->every_frame ? "every one" : "auto",
             c->diagnostics ? "on" : "off");
}

// The choices to the file when they changed since it was read (or it was missing or damaged)
static void keep(const Screen *s, const WlPs2LauncherChoices *read, int state) {
    if (state == 0 && memcmp(read, s->choices, sizeof *read) == 0) {
        return;
    }
    const WlResult r = save(s->path, s->choices);
    WL_LOG_I(TAG, "%s: %s", s->path, r == WL_OK ? "written" : wl_result_name(r));
}

void wl_ps2_launcher_run(const WlPs2LauncherInfo *info, WlPs2LauncherChoices *choices) {
    static const char *const kState[] = {"read", "missing: the defaults", "damaged: the defaults"};
    Screen s;
    memset(&s, 0, sizeof s);
    s.info = info;
    s.choices = choices;
    snprintf(s.path, sizeof s.path, "%s/%s", info->folder != NULL ? info->folder : "sd:", WL_PS2_LAUNCHER_FILE);
    snprintf(s.title, sizeof s.title, "%s", info->title != NULL && info->title[0] != '\0' ? info->title : "PS2");
    const int state = load(s.path, choices);
    const WlPs2LauncherChoices read = *choices;
    char said[96];
    describe(choices, said, sizeof said);
    WL_LOG_I(TAG, "%s: %s (%s)", s.path, kState[state], said);

    if (wl_platform_video_init() != WL_OK || wl_platform_video_back_buffer() == NULL) {
        WL_LOG_W(TAG, "no video: the screen is not shown");
        return;
    }
    // the test's presses
    uint32_t press_frame[16];
    unsigned press_bits[16];
    uint32_t presses = 0;
    for (uint32_t i = 0; i < info->press_count && presses < 16u; i++) {
        if (parse_press(info->presses[i], &press_frame[presses], &press_bits[presses])) {
            presses++;
        }
    }

    Canvas c;
    WlRawInput raw;
    wl_platform_input_poll(&raw);
    // (a button held as the program starts, the loader's A, does nothing until it is let go)
    unsigned held_before = nav_held(&raw);
    int repeat = 0;
    bool dirty = true;
    char change[64] = "shown";
    for (uint32_t frame = 0;; frame++) {
        const uint32_t retrace = wl_platform_video_retrace_count();
        if (dirty) {
            draw_menu(&c, &s);
            present(&c);
            dirty = false;
            describe(choices, said, sizeof said);
            // (after the picture: a test that waits for this line finds it on the screen)
            WL_LOG_I(TAG, "%s: %s; the cursor on %s", change, said, row_name(s.focus));
        }
        wl_platform_input_poll(&raw);
        unsigned held = nav_held(&raw), scripted = 0;
        for (uint32_t i = 0; i < presses; i++) {
            if (frame >= press_frame[i] && frame < press_frame[i] + PRESS_FRAMES) {
                scripted |= press_bits[i];
            }
        }
        held |= scripted;
        unsigned pressed = held & ~held_before;
        const unsigned dirs = held & NAV_DIRS;
        if (dirs != 0 && (held & held_before & dirs) != 0) {
            if (++repeat >= REPEAT_FIRST) {
                pressed |= dirs;
                repeat = REPEAT_FIRST - REPEAT_NEXT;
            }
        } else {
            repeat = 0;
        }
        held_before = held;

        if ((pressed & NAV_HOME) || ((pressed & NAV_A) && s.focus == ROW_EXIT)) {
            keep(&s, &read, state);
            WL_LOG_I(TAG, "%s: back to the loader", (pressed & NAV_HOME) ? "HOME" : "Exit");
            wl_platform_exit(WL_EXIT_LOADER);
        }
        if ((pressed & NAV_START) || ((pressed & NAV_A) && s.focus == ROW_START)) {
            break;
        }
        if (pressed & (NAV_UP | NAV_DOWN)) {
            s.focus = (s.focus + ((pressed & NAV_UP) ? ROW_COUNT - 1 : 1)) % ROW_COUNT;
            snprintf(change, sizeof change, "moved");
            dirty = true;
        }
        if (pressed & (NAV_LEFT | NAV_RIGHT | NAV_A)) {
            bool *flag = s.focus == ROW_SOUND && !info->sound_given            ? &choices->sound
                         : s.focus == ROW_FRAMES && info->draw_every_given < 0 ? &choices->every_frame
                         : s.focus == ROW_DIAGNOSTICS                           ? &choices->diagnostics
                                                                                : NULL;
            if (flag != NULL) {
                *flag = !*flag;
                snprintf(change, sizeof change, "changed");
                dirty = true;
            }
        }
        // one frame a retrace
        while (wl_platform_video_retrace_count() == retrace) {
            wl_platform_thread_sleep_ms(1);
        }
    }
    keep(&s, &read, state);
    draw_starting(&c, &s);
    present(&c);
    describe(choices, said, sizeof said);
    WL_LOG_I(TAG, "start: %s", said);
}
