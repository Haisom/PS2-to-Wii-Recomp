// SPDX-License-Identifier: MIT
// The launcher: the screen a person sees before the game when the runner is started from the Homebrew Channel, in the
// way of melee-wii's and Nookery-Wii's (the title at the top, rows to choose from, the chosen row's help below, the
// buttons along the bottom). It shows Start, three choices and Exit:
//   Sound        on / off               the runner's --sound
//   Frames       auto skip / every one  --draw-every auto / 1
//   Diagnostics  a tick box             --census, --report-every 60 (a line a second) and the hardware counters
//                                       (wl/platform/hwcount.h, as if hwcount.txt were in the title's folder)
// The choices are kept in launcher.txt in the title's folder ("key=value" lines), read as the screen opens and
// written as it closes when they changed; a missing or damaged file gives the defaults (sound on, auto, no
// diagnostics). The runner (main_wii.cpp) skips the screen for a run with --net or --no-launcher, and what
// config.txt or the loader's arguments say explicitly wins over the choices.
//
// Drawn by the processor straight into the video's XFBs (wl_platform_video_back_buffer), a line at a time in the
// frame overlay's font (wl/platform/overlay.h), before GX is up: it takes no memory of the heap but what the video's
// own start takes (which the game's start would take at the same place anyway) and a few KB of stack. The
// controllers are read as wl_platform_input_poll gives them: a GameCube controller, a Wii Remote held sideways (with
// a Nunchuk: upright) and a Classic Controller. HOME leaves for the loader.
#ifndef WL_PS2_LAUNCHER_H
#define WL_PS2_LAUNCHER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WL_PS2_LAUNCHER_FILE "launcher.txt"

typedef struct {
    bool sound;       // the sound chip's output to the Wii (--sound)
    bool every_frame; // every frame drawn (--draw-every 1); else frames skipped when late (--draw-every auto)
    bool diagnostics; // the census, a report every second, the hardware counters
} WlPs2LauncherChoices;

// What the screen shows besides the choices. Strings are not copied; any may be NULL.
typedef struct {
    const char *title;      // the game's name ("Tekken 5")
    const char *folder;     // the title's folder ("sd:/ps2/tekken5")
    const char *disc;       // a line about the disc found ("SLUS_210.59, 4276 MB")
    // What config.txt or the loader's arguments say, which the choices cannot change (shown as such):
    bool sound_given;       // --sound
    int draw_every_given;   // --draw-every: -1 not given, 0 auto, else the number
    // --launcher-press <frame>:<button>[+<button>]: presses for a test (the screen's frames, a retrace each, from
    // 0; each held 4 frames). Buttons: up down left right a b start home.
    const char *const *presses;
    uint32_t press_count;
} WlPs2LauncherInfo;

// Sound on, frames skipped when late, no diagnostics.
void wl_ps2_launcher_defaults(WlPs2LauncherChoices *choices);
// launcher.txt's text over the defaults: true when it is whole ("key=0|1" lines for the known keys, '#' comments,
// blank lines; an unknown key is passed over), else false and the defaults.
bool wl_ps2_launcher_parse(const char *text, size_t size, WlPs2LauncherChoices *choices);
// The file's text for the choices (with a comment line); the length written, or 0 when `size` is too small.
size_t wl_ps2_launcher_format(const WlPs2LauncherChoices *choices, char *out, size_t size);
// A --launcher-press word: false when it is not understood.
bool wl_ps2_launcher_press_valid(const char *word);

// The screen, until Start is chosen: it reads launcher.txt in info->folder (or takes the defaults), and on return
// `choices` are what the person chose (written back to the file when they changed). Exit or HOME leave for the
// loader from inside (wl_platform_exit). Starts the video (wl_platform_video_init) if it is not up; without a video
// (the host's runner) it returns the file's choices at once.
void wl_ps2_launcher_run(const WlPs2LauncherInfo *info, WlPs2LauncherChoices *choices);

#ifdef __cplusplus
}
#endif

#endif
