// SPDX-License-Identifier: MIT
// The Wii's main for a recompiled PS2 title (wii/README.md). The title's folder is sd:/ps2/<PS2WII_TITLE>: its
// options in config.txt (the ones below, one or more a line) and then the loader's arguments, the disc as disc.iso,
// pieces disc.000, disc.001, ... or a pack (tools/ps2_disc.py), the log in logs/log-NN.log. The program is the one
// SYSTEM.CNF's BOOT2 names, read from the disc. The guest's memories are in MEM2 (guest_mem_wii.c), the emulation runs
// on one thread with a stack of its own, and each vblank shows the picture GX drew (gs/gx_gpu.cpp) and reads the
// controllers as a DualShock 2. A run a person starts (no --net, no --no-launcher) shows the launcher's screen before
// the game (host/launcher.h): sound, frames, diagnostics.
// On the host (a check of the runner, not a player) the first argument is the folder that stands for the SD card.
#include <algorithm>
#include "ps2/os.hpp"
#include "ps2/phase.hpp"
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <new>
#include <string>
#include <vector>

#include <sys/stat.h>

#include "ps2/spans.hpp"
#include "iop/spu2.hpp"
#include "host/memcard_source.hpp"
#include "host/platform_start.hpp"
#include "host/title.hpp"

#include "ps2/cpu.hpp"
#include "ps2/disc.hpp"
#include "ps2/memcard.hpp"
#include "ps2/system.hpp"

extern "C" {
#include "host/disc/wl_ps2_disc.h"
#include "host/launcher.h"
#include "host/pad_map.h"
#include "host/pad_script.hpp"
#include "host/runner_text.h"
#include "host/runner_wii.h"

#include <ogc/system.h>

extern "C" void __reload(void);  // (libogc: to the loader's stub, or a reset)
#include "wl/platform/return_area.h"
#include "wl/platform/mem.h"
#include "wl/platform/gx_direct.h"
#include "wl/platform/heap_overflow.h"
#include "wl/platform/hwcount.h"
#include "wl/platform/net_stream.h"
#include "wl/platform/xfb.h"
#include "wl/platform/mem_census.h"
#include "wl/platform/platform.h"
#include "wl/platform/profile.h"
#include "wl/platform/stepcensus.h"
#include "wl/platform/stop.h"

#if defined(PS2WII_HEAP_SITES)
void log_new_sites();
#endif
}

void register_generated_code();
void register_generated_vu();
void register_generated_strips();
void register_generated_iop();

#ifndef PS2WII_TITLE
#define PS2WII_TITLE "title"
#endif

namespace ps2::gs::gpu {
void list_rooms_now();  // (gs/gx_gpu.cpp)
void holdings_to_log();
}

namespace ps2::gs::gpu {
void report_holdings();  // (wii/gs/gx_gpu.cpp: what the GX backend holds of the heap, for the census)
}

namespace {

constexpr const char *kTag = "ps2wii";
constexpr const char *kTitleDir = "sd:/ps2/" PS2WII_TITLE;
constexpr std::size_t kConfigMax = 16u << 10;
constexpr std::uint32_t kStallMs = 20000, kFreezeMs = 30000;

struct Runner {
    std::string disc_path;  // empty: disc.iso, else the pieces or the pack
    std::vector<std::string> guest_args;
    std::uint32_t stack_kb = 256;  // (Tekken 5 from its start to the fight's cutscene uses 53 KB of it, --census says; the guest's calls nest to kMaxDepth at most)
    std::uint64_t run_frames = 0;
    std::string state_path;  // --load-state
    std::uint32_t report_every = 300;
    // --record-pads <name>: port 1's pad from the run's start into that file of the title's folder (host/pad_script.hpp).
    // --frame-times: what each vblank took of the console's time, a line a vblank, in frames.txt there
    std::string record_pads;
    bool frame_times = false;
    bool census = false;  // --census: the heap's state with every report line
    bool sound = false;   // --sound: the sound chip's output to the Wii's audio
    // --profile <first vblank>:<vblanks>[:<hz>[:<callers>]]: the sampling profiler over those vblanks, its samples
    // (each with that many callers, 8 if not said, 16 at most) into profile.txt in the title's folder
    // (tools/wl_profile.py <elf> <file> names the functions)
    std::uint32_t profile_from = 0, profile_vblanks = 0, profile_hz = 250, profile_depth = 8;
    // --step-census <first vblank>[:<frames>[:<code pages>[:<data pages>]]]: the step census (wl/platform/stepcensus.h)
    // of those frames, one by one: every instruction the emulation's thread runs and every line of memory it reads or
    // writes, into stepcensus-<vblank>-code.bin and -data.bin (tools/step_census.py <elf> <files> names the functions).
    // A traced frame takes seconds: with --draw-every 1, and its counts are what it is for, not its times.
    std::uint32_t step_from = 0, step_frames = 0, step_code_pages = 1400, step_data_pages = 3000;
    std::vector<std::uint32_t> shots;  // --shot N: the vblanks whose pictures go to shot-N.bmp (a card run's)
    // --net SPEC: the log and the files the run writes over the network (wl/platform/net_stream.h: "listen:7777", the PC
    // connecting, or "<pc>:<port>"), for wii/tools/wii_net_run.py; --name: the run's name it is told
    std::string net, name = "run";
    // --fault-probe N: at vblank N (and the 59 after it) the emulation's thread reads a timer's count and a word past
    // main memory through the window, as a near load of the translation would: the guest fault's way in the game
    // itself (host/guest_fault_wii.c), with what came back and the faults counted in the log
    std::uint32_t fault_probe = 0;
    std::uint32_t crash_at = 0;  // --crash-at N: a data access fault at vblank N (to try the crash report's way back)
    // The launcher (host/launcher.h): shown unless the run is a network one (--net) or --no-launcher says not to. What
    // config.txt or the loader's arguments say explicitly wins over its choices: these say what was said.
    bool no_launcher = false;
    bool sound_given = false, report_every_given = false;
    int draw_every_given = -1;                   // --draw-every: 0 auto, else the number
    std::vector<std::string> launcher_presses;  // --launcher-press <frame>:<button>: a test's presses on its screen
};

Runner g_run;
WlPs2Disc *g_disc;
std::uint64_t g_scripted_until;  // the last frame a --press or --axis holds the pad
std::atomic<std::uint32_t> g_vblanks{0}, g_presented{0};
std::atomic<bool> g_watch_paused{false};  // the launcher's screen is up: no stall or freeze lines (watch_tick)
const void *g_stack = nullptr;  // the emulation's stack, for --census (main)
std::size_t g_stack_size = 0;

std::string title_path(const std::string &s) {
    if (s.find(':') != std::string::npos) return s;
    return std::string(kTitleDir) + "/" + s;
}

void send_outputs();  // (below: the run's files over the network)
[[noreturn]] void fail(const char *what) {
    WL_LOG_E(kTag, "%s", what);
    wl_platform_log_flush();
    // (a run watched over the network: the PC told, the stream ended, and back to the loader for the next run, no
    // screen waiting for a button)
    if (wl_net_stream_active()) {
        send_outputs();
        wl_net_stream_close(15000);
        wl_platform_exit(WL_EXIT_LOADER);
    }
    wl_platform_stop_screen("PS2 runner: %s\n(the log is in %s/logs)", what, kTitleDir);
}

#if defined(__wii__)
// --host-cost: loops of one kind of instruction each (hostcost_wii.S), a log line before and after each. The log's own
// clock (an emulator's, the host's time) between the two lines over the iterations is what that kind costs the host;
// the line says what it costs the console.
extern "C" {
#define PS2WII_HOST_COST(X) X(int, 5) X(straight, 8) X(hop, 8) X(mem, 5) X(membrx, 5) X(membyte, 5) X(carry, 5) X(mul, 5) X(compare, 7) X(fsingle, 5) X(fdouble, 5) X(paired, 5) \
    X(fload, 5) X(fstore, 5) X(pload, 5) X(ftoi, 5) X(itof, 6) X(fselect, 5) X(fcompare, 7) X(fdivide, 3) X(indirect, 4) X(call, 4) X(callptr, 5) X(callframe, 14) X(fdstore, 5) X(fdround, 7) X(xform_s, 16) X(xform_d, 19) X(xform_dr, 16) X(xform_ps, 11) X(itofq, 5) X(lfs_number, 5) X(lfs_zero, 5) X(lfs_integer, 5) X(psq_number, 5) X(psq_zero, 5) X(psq_integer, 5) X(xform_ps2, 17) X(xform_d4, 24)
#define X(name, count) void hc_##name(unsigned iterations);
PS2WII_HOST_COST(X)
#undef X
}
void host_cost() {
    static const struct {
        const char *name;
        void (*run)(unsigned);
        unsigned instructions;
    } kLoops[] = {
#define X(name, count) {#name, &hc_##name, count},
        PS2WII_HOST_COST(X)
#undef X
    };
    const unsigned kIterations = 40000000u;
    for (const auto &loop : kLoops) {
        WL_LOG_I(kTag, "host-cost %s begins: %u iterations of %u instructions", loop.name, kIterations, loop.instructions);
        const std::uint64_t t0 = wl_platform_time_us();
        loop.run(kIterations);
        const std::uint64_t us = wl_platform_time_us() - t0;
        WL_LOG_I(kTag, "host-cost %s ends: %u.%03u ns an iteration on the console", loop.name, static_cast<unsigned>(us * 1000 / kIterations),
                 static_cast<unsigned>(us * 1000000 / kIterations % 1000));
    }
}
#endif

#if defined(__wii__)
// --mem-cost: what the indexed stores and loads cost the host, with the first register of the address's sum there or
// not (hostcost_wii.S).
extern "C" {
#define PS2WII_MEM_COST(X) X(stwbrx_0) X(stwbrx_r) X(sthbrx_0) X(sthbrx_r) X(stwx_0) X(stwx_r) X(stbx_0) X(stfiwx_0) X(stfiwx_r) X(stfdx_0) X(stfdx_r) X(stfsx_0) \
    X(lwbrx_0) X(lhbrx_0) X(lfdx_0) X(lfsx_0) X(lwzx_0) X(stw_d)
#define X(name) void hc_at_##name(unsigned iterations, void *address);
PS2WII_MEM_COST(X)
#undef X
}
void mem_cost() {
    static double own[2];
    static const struct {
        const char *name;
        void (*run)(unsigned, void *);
    } kLoops[] = {
#define X(name) {#name, &hc_at_##name},
        PS2WII_MEM_COST(X)
#undef X
    };
    for (const auto &loop : kLoops) {
        own[0] = 1.0;
        WL_LOG_I(kTag, "mem-cost %s begins", loop.name);
        loop.run(20000000u, own);
        WL_LOG_I(kTag, "mem-cost %s ends", loop.name);
    }
}
#endif

bool parse_options(int argc, char **argv) {
#if defined(__wii__)
    // (as many frames as the console has time for, the game at its speed: --draw-every 1 draws them all)
    static bool first = true;
    if (first) ps2::g_options.draw_every = 0;
    first = false;
#endif
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--arg" && more) g_run.guest_args.push_back(argv[++i]);
        else if (a == "--draw-every" && more) {
            // (a number, or "auto": as many frames as the host has time for)
            const std::string every = argv[++i];
            ps2::g_options.draw_every = every == "auto" ? 0u : std::max(1u, static_cast<unsigned>(std::strtoul(every.c_str(), nullptr, 10)));
            g_run.draw_every_given = static_cast<int>(ps2::g_options.draw_every);
        }
#if defined(__wii__)
        else if (a == "--host-cost") host_cost();
        else if (a == "--mem-cost") mem_cost();
#endif
        else if (a == "--census") g_run.census = true;
        else if (a == "--guest-faults") {}  // (main, from the loader's arguments)
        else if (a == "--fault-test") {
            if (more && (std::strcmp(argv[i + 1], "crash") == 0 || std::strcmp(argv[i + 1], "unknown") == 0)) ++i;
        }
        else if (a == "--sound") g_run.sound = g_run.sound_given = true;
        else if (a == "--no-launcher") g_run.no_launcher = true;
        else if (a == "--launcher-press" && more) {
            if (!wl_ps2_launcher_press_valid(argv[++i])) {
                WL_LOG_E(kTag, "--launcher-press %s: not frame:button[+button] (up down left right a b start home)", argv[i]);
                return false;
            }
            g_run.launcher_presses.push_back(argv[i]);
        }
        else if (a == "--env" && more) {
            // --env NAME=VALUE: one of the runtime's environment switches (PS2_...), which it reads when it first needs it
            const std::string pair = argv[++i];
            const std::size_t eq = pair.find('=');
            if (eq != std::string::npos) setenv(pair.substr(0, eq).c_str(), pair.substr(eq + 1).c_str(), 1);
        }
        else if (a == "--frames" && more) ps2::g_options.max_frames = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--run" && more) g_run.run_frames = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--l2old" || a == "--speculate" || a == "--poison" || a == "--no-hwcount") {}  // (taken at start-up: main)
        else if (a == "--net" && more) g_run.net = argv[++i];
        else if (a == "--net-pattern" && more) ++i;  // (taken as the stream opens: main)
        else if (a == "--fault-probe" && more) g_run.fault_probe = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (a == "--crash-at" && more) g_run.crash_at = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (a == "--name" && more) g_run.name = argv[++i];
        else if (a == "--shot" && more) {
            g_run.shots.push_back(static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10)));
            std::sort(g_run.shots.begin(), g_run.shots.end());
        }
        else if (a == "--load-state" && more) g_run.state_path = title_path(argv[++i]);
        else if (a == "--ntsc" || a == "--pal") {
            ps2::g_options.pal = a == "--pal";
            ps2::g_options.rate_forced = true;
        } else if (a == "--trace-syscalls") ps2::g_options.trace_syscalls = true;
        else if (a == "--widescreen") ps2::g_options.widescreen = true;
        else if (a == "--trace-io") ps2::g_options.trace_io = true;
        else if (a == "--trace-threads") ps2::g_options.trace_threads = true;
        else if (a == "--trace-iop") ps2::g_options.trace_iop_modules = true;
        else if (a == "--disc" && more) g_run.disc_path = title_path(argv[++i]);
        else if (a == "--patches" && more) {  // (the list tools/pnach.py writes, in the title's folder)
            const std::string path = title_path(argv[++i]);
            if (!ps2::load_patches(path)) {
                WL_LOG_E(kTag, "--patches %s: not there", path.c_str());
                return false;
            }
            WL_LOG_I(kTag, "--patches %s: %u", path.c_str(), static_cast<unsigned>(ps2::g_options.patches.size()));
        }
        else if (a == "--pads" && more) {
            const std::string path = title_path(argv[++i]);
            std::string why;
            if (!ps2wii::load_pads(path, ps2::g_options, why)) {
                WL_LOG_E(kTag, "--pads %s: %s", path.c_str(), why.c_str());
                return false;
            }
        }
        else if (a == "--record-pads" && more) g_run.record_pads = title_path(argv[++i]);
        else if (a == "--frame-times") g_run.frame_times = true;
        else if (a == "--clock" && more) ps2::g_options.rtc_epoch = std::strtoull(argv[++i], nullptr, 10);  // (the PS2's, in seconds since 1970)
        else if (a == "--memcard" && more) ps2::g_options.memcard_path = title_path(argv[++i]);
        else if (a == "--stack-kb" && more) g_run.stack_kb = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (a == "--iop-delay-floor" && more) ps2::g_options.iop_delay_floor = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (a == "--profile" && more) {
            unsigned from = 0, count = 0, hz = 250, depth = 8;
            if (std::sscanf(argv[++i], "%u:%u:%u:%u", &from, &count, &hz, &depth) < 2) {
                WL_LOG_E(kTag, "--profile %s: not first:vblanks[:hz[:callers]]", argv[i]);
                return false;
            }
            g_run.profile_from = from;
            g_run.profile_vblanks = count;
            g_run.profile_hz = hz;
            g_run.profile_depth = std::min<std::uint32_t>(depth, WL_PROFILE_MAX_DEPTH);
        } else if (a == "--step-census" && more) {
            unsigned from = 0, frames = 1, code = g_run.step_code_pages, data = g_run.step_data_pages;
            if (std::sscanf(argv[++i], "%u:%u:%u:%u", &from, &frames, &code, &data) < 1 || frames == 0) {
                WL_LOG_E(kTag, "--step-census %s: not first[:frames[:code pages[:data pages]]]", argv[i]);
                return false;
            }
            g_run.step_from = from;
            g_run.step_frames = frames;
            g_run.step_code_pages = code;
            g_run.step_data_pages = data;
        } else if (a == "--report-every" && more) {
            g_run.report_every = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10)));
            g_run.report_every_given = true;
        }
        else if (a == "--press" && more) {
            ps2::Press press;
            if (!ps2::parse_press(argv[++i], press)) {
                WL_LOG_E(kTag, "--press %s: not frame:button[+button][:frames]", argv[i]);
                return false;
            }
            ps2::g_options.presses.push_back(press);
        } else if (a == "--axis" && more) {
            ps2::AxisPress press;
            if (!ps2::parse_axis(argv[++i], press)) {
                WL_LOG_E(kTag, "--axis %s: not understood", argv[i]);
                return false;
            }
            ps2::g_options.axis_presses.push_back(press);
        } else {
            WL_LOG_E(kTag, "option %s: unknown, or its value is missing", a.c_str());
            return false;
        }
    }
    return true;
}

// config.txt in the title's folder, then the loader's arguments (meta.xml's <arguments>)
bool load_options(int argc, char **argv) {
    static char text[kConfigMax], words[kConfigMax + 1024];
    static char *args[512];
    std::uint32_t count = 0;
    const std::string path = std::string(kTitleDir) + "/config.txt";
    WlPlatformFile *f = nullptr;
    if (wl_platform_fs_open(path.c_str(), WL_FILE_READ, &f) == WL_OK) {
        const std::uint64_t size = wl_platform_fs_size(f);
        WlResult r = size > kConfigMax ? WL_ERR_LIMIT : wl_platform_fs_read_at(f, 0, text, static_cast<std::uint32_t>(size));
        wl_platform_fs_close(f);
        if (r == WL_OK) r = wl_ps2_split_args(text, static_cast<std::size_t>(size), words, sizeof words, args, 512, &count);
        if (r != WL_OK) {
            WL_LOG_E(kTag, "%s: %s", path.c_str(), wl_result_name(r));
            return false;
        }
        WL_LOG_I(kTag, "%s: %u arguments", path.c_str(), static_cast<unsigned>(count));
    }
    if (!parse_options(static_cast<int>(count), args)) return false;
    if (argc > 1) WL_LOG_I(kTag, "the loader's arguments: %d", argc - 1);
    return parse_options(argc > 1 ? argc - 1 : 0, argv + 1);
}

// A switch taken at start-up, before the options are read (--l2old, --poison): among the loader's arguments, or a word
// of config.txt
bool start_switch(int argc, char **argv, const char *name) {
    for (int i = 1; i < argc; ++i)
        if (argv[i] && std::strcmp(argv[i], name) == 0) return true;
    static char text[kConfigMax + 1];
    static std::uint64_t size = ~std::uint64_t{0};
    if (size == ~std::uint64_t{0}) {
        size = 0;
        WlPlatformFile *f = nullptr;
        if (wl_platform_fs_open((std::string(kTitleDir) + "/config.txt").c_str(), WL_FILE_READ, &f) == WL_OK) {
            const std::uint64_t n = wl_platform_fs_size(f);
            if (n <= kConfigMax && wl_platform_fs_read_at(f, 0, text, static_cast<std::uint32_t>(n)) == WL_OK) size = n;
            wl_platform_fs_close(f);
        }
        text[size] = '\0';
    }
    const std::size_t len = std::strlen(name);
    for (const char *at = text; (at = std::strstr(at, name)) != nullptr; at += len)
        if ((at == text || std::isspace(static_cast<unsigned char>(at[-1]))) && (at[len] == '\0' || std::isspace(static_cast<unsigned char>(at[len])))) return true;
    return false;
}

bool open_disc() {
    std::string path = g_run.disc_path;
    if (path.empty()) {
        path = std::string(kTitleDir) + "/disc.iso";
        if (!wl_platform_fs_exists(path.c_str())) path = std::string(kTitleDir) + "/disc";
    }
    const WlResult r = wl_ps2_disc_open(&g_disc, path.c_str());
    if (r != WL_OK) {
        WL_LOG_E(kTag, "disc %s (or its pieces .000, ...): %s", path.c_str(), wl_result_name(r));
        return false;
    }
    const std::uint64_t size = wl_ps2_disc_size(g_disc);
    WL_LOG_I(kTag, "disc %s: %llu bytes", path.c_str(), static_cast<unsigned long long>(size));
    return ps2::disc::open(path, size, [](std::uint64_t offset, void *out, std::size_t bytes) -> std::size_t {
        const std::uint64_t end = wl_ps2_disc_size(g_disc);
        if (offset >= end) return 0;
        if (bytes > end - offset) bytes = static_cast<std::size_t>(end - offset);
        return wl_ps2_disc_read(g_disc, offset, out, bytes) == WL_OK ? bytes : 0;
    });
}

// ---- the sound -------------------------------------------------------------------------------------------------------
// --sound: what the sound chip puts out (stereo, 48000 a second, 32 frames a tick of the chip) goes into a ring, and the
// Wii's audio thread (wl_platform_audio: AESND's stream voice) takes its blocks out of it. A sixth of a second of room:
// while the game runs slower than the console the ring runs empty and the thread gets silence for what is missing;
// should the game run ahead, what does not fit is dropped. With the option off nothing takes the sound and the chip's
// voices are not mixed at all (iop/spu2.cpp, g_heard).
constexpr std::uint32_t kSoundFrames = 8192;
std::int16_t g_sound[kSoundFrames][2];
std::atomic<std::uint32_t> g_sound_put{0}, g_sound_got{0};
std::atomic<std::uint32_t> g_sound_missing{0}, g_sound_dropped{0};

void sound_out(const std::int16_t *samples, std::size_t frames) {
    const std::uint32_t put = g_sound_put.load(std::memory_order_relaxed), got = g_sound_got.load(std::memory_order_acquire);
    std::uint32_t room = kSoundFrames - (put - got);
    if (frames > room) {
        g_sound_dropped.fetch_add(static_cast<std::uint32_t>(frames) - room, std::memory_order_relaxed);
        frames = room;
    }
    for (std::size_t i = 0; i < frames; ++i) {
        std::int16_t *const to = g_sound[(put + i) & (kSoundFrames - 1)];
        to[0] = samples[i * 2];
        to[1] = samples[i * 2 + 1];
    }
    g_sound_put.store(put + static_cast<std::uint32_t>(frames), std::memory_order_release);
}

void sound_fill(void *, std::int16_t *stereo, std::uint32_t frames) {
    const std::uint32_t got = g_sound_got.load(std::memory_order_relaxed), put = g_sound_put.load(std::memory_order_acquire);
    const std::uint32_t have = std::min<std::uint32_t>(put - got, frames);
    for (std::uint32_t i = 0; i < have; ++i) {
        const std::int16_t *const from = g_sound[(got + i) & (kSoundFrames - 1)];
        stereo[i * 2] = from[0];
        stereo[i * 2 + 1] = from[1];
    }
    if (have < frames) {
        std::memset(stereo + have * 2, 0, (frames - have) * 4);
        g_sound_missing.fetch_add(frames - have, std::memory_order_relaxed);
    }
    g_sound_got.store(got + have, std::memory_order_release);
}

// ---- each vblank: the picture out, the controllers in ---------------------------------------------------------------

// --shot N: the picture the TV showed for the frame drawn at vblank N (or the first after it): its XFB, at half the
// width and lines (wl_platform_video_grab_arm_half: 4:2:2 YCbCr, 150 KB, one block taken as the run starts: a
// fight's heap has no 600 KB for the whole), copied out by the video backend once that XFB comes back to be drawn.
// A network run sends it as it is (the PC makes the BMP, wii_net_run.py), others write shot-N.bmp in the title's
// folder. (GX's half-size RGB565 copy of the EFB was this before: the console's GPU wrote it as YCbCr in the RGB's
// places, Dolphin as RGB.)
struct ShotState {
    std::uint8_t *buffer = nullptr;
    std::uint32_t capacity = 0, which = 0;
    std::uint32_t sent_mark = 0;  // (a network run's: the stream's files sent and dropped once the picture is gone)
    bool sending = false;         // (the picture is the stream's until then: the next waits)
};
ShotState g_shot;
bool g_shot_asked = false;  // (a shot asked of GX and not written yet)
// The files a run watched over the network sends: the ones it wrote (shots, profiles) and the run before's log, queued
// once the emulation has stopped (send_outputs), not as each is written: the network stream's thread reading the card
// while the emulation read the disc from it ended a console run in a hang, its stream cut in a file.
std::vector<std::pair<std::string, std::string>> g_outputs;
void send_outputs() {
    if (!wl_net_stream_active()) return;
    WlNetStreamStats before;
    wl_net_stream_stats(&before);
    std::uint32_t queued = 0;
    for (const auto &[path, name] : g_outputs) {
        struct stat st;
        const long size = stat(path.c_str(), &st) == 0 ? static_cast<long>(st.st_size) : -1L;
        const WlResult r = wl_net_stream_send_file(path.c_str(), name.c_str());
        WL_LOG_I(kTag, "sending %s (%ld bytes): %s", name.c_str(), size, wl_result_name(r));
        if (r == WL_OK) ++queued;
    }
    g_outputs.clear();
    // (waited for while the stream is open, so that what became of each file is said over it)
    const std::uint64_t until = wl_platform_time_ms() + 60000u;
    WlNetStreamStats now = before;
    while (wl_platform_time_ms() < until) {
        wl_net_stream_stats(&now);
        if ((now.files_sent - before.files_sent) + (now.files_dropped - before.files_dropped) >= queued) break;
        wl_platform_thread_sleep_ms(50);
    }
    WL_LOG_I(kTag, "files: %u sent, %u dropped of %u", static_cast<unsigned>(now.files_sent - before.files_sent),
             static_cast<unsigned>(now.files_dropped - before.files_dropped), static_cast<unsigned>(queued));
}
char g_crash_report[PS2WII_CRASH_BOX_BYTES];  // (the run before's, from the mailbox: main)
// --step-census: called at every vblank on the emulation's thread. The records' memory is taken at the first call
// (before the game has the heap); a traced frame runs from one call's end to the next call's start, where its
// records leave (over the network when the run is watched, into the title's folder otherwise) and are cleared.
void step_census(std::uint32_t n) {
    static bool ready = false, failed = false, running = false;
    if (failed) return;
    if (running) {
        const bool still = wl_stepcensus_armed();
        wl_stepcensus_disarm();
        running = false;
        WlStepCensusTotals t;
        wl_stepcensus_totals(&t);
        std::uint32_t code_n = 0, data_n = 0;
        const WlStepCodePage *const code = wl_stepcensus_code(&code_n);
        const WlStepDataPage *const data = wl_stepcensus_data(&data_n);
        WL_LOG_I(kTag, "step census: the frame before vblank %u: %u%09u instructions (%u loads, %u stores) in %u pages of code, %u of memory",
                 static_cast<unsigned>(n), static_cast<unsigned>(((static_cast<std::uint64_t>(t.steps_hi) << 32) | t.steps_lo) / 1000000000u),
                 static_cast<unsigned>(((static_cast<std::uint64_t>(t.steps_hi) << 32) | t.steps_lo) % 1000000000u), static_cast<unsigned>(t.loads),
                 static_cast<unsigned>(t.stores), static_cast<unsigned>(code_n), static_cast<unsigned>(data_n));
        WL_LOG_I(kTag, "step census: %u code and %u memory marks found no record; %u instructions and %u accesses outside the memories; the trace stood aside %u times (last at %08X)%s",
                 static_cast<unsigned>(t.code_lost), static_cast<unsigned>(t.data_lost), static_cast<unsigned>(t.other_code), static_cast<unsigned>(t.other_data),
                 static_cast<unsigned>(t.suspended), static_cast<unsigned>(t.suspended_pc), still ? "" : " and was off at the frame's end");
        WL_LOG_I(kTag, "step census: the guest's main memory by pages: %u loads and stores, %u of them misses of a data TLB of 64 sets of two",
                 static_cast<unsigned>(t.window_accesses), static_cast<unsigned>(t.window_tlb_misses));
        const std::string stem = "stepcensus-" + std::to_string(n - 1);
        const std::string names[2] = {stem + "-code.bin", stem + "-data.bin"};
        const void *const blobs[2] = {code, data};
        const std::uint32_t sizes[2] = {code_n * static_cast<std::uint32_t>(sizeof(WlStepCodePage)), data_n * static_cast<std::uint32_t>(sizeof(WlStepDataPage))};
        if (wl_net_stream_active()) {
            // (the records are sent as they lie: wait for both before they are cleared)
            WlNetStreamStats before, now;
            wl_net_stream_stats(&before);
            std::uint32_t queued = 0;
            for (int k = 0; k < 2; ++k)
                if (wl_net_stream_send_data(names[k].c_str(), blobs[k], sizes[k]) == WL_OK) ++queued;
            for (int waited = 0; waited < 3000; ++waited) {
                wl_net_stream_stats(&now);
                if (now.files_sent + now.files_dropped - before.files_sent - before.files_dropped >= queued) break;
                wl_platform_thread_sleep_ms(20);
            }
            wl_net_stream_stats(&now);
            WL_LOG_I(kTag, "step census: %u files queued, %u sent, %u dropped", static_cast<unsigned>(queued),
                     static_cast<unsigned>(now.files_sent - before.files_sent), static_cast<unsigned>(now.files_dropped - before.files_dropped));
        } else {
            for (int k = 0; k < 2; ++k) {
                const std::string path = std::string(kTitleDir) + "/" + names[k];
                if (std::FILE *f = std::fopen(path.c_str(), "wb")) {
                    std::fwrite(blobs[k], 1, sizes[k], f);
                    std::fclose(f);
                } else WL_LOG_W(kTag, "step census: cannot write %s", path.c_str());
            }
        }
        wl_stepcensus_reset();
        if (--g_run.step_frames == 0) return;
    }
    if (!ready) {
        const WlResult r = wl_stepcensus_init(g_run.step_code_pages, g_run.step_data_pages);
        if (r != WL_OK) {
            WL_LOG_W(kTag, "step census: not started: %s", wl_result_name(r));
            failed = true;
            return;
        }
        ready = true;
        wl_stepcensus_window(PS2WII_EE_RAM_AT, 0x02000000u);
        WL_LOG_I(kTag, "step census: %u frames from vblank %u, records for %u pages of code and %u of memory", static_cast<unsigned>(g_run.step_frames),
                 static_cast<unsigned>(g_run.step_from), static_cast<unsigned>(g_run.step_code_pages), static_cast<unsigned>(g_run.step_data_pages));
    }
    if (n >= g_run.step_from) {
        running = true;
        wl_stepcensus_arm();
    }
}

void shot_step(std::uint32_t n) {
    ShotState &st = g_shot;
    if (!st.buffer) {
        st.capacity = (wl_platform_video_xfb_bytes() / 4u + 31u) & ~31u;
        st.buffer = static_cast<std::uint8_t *>(std::aligned_alloc(32, st.capacity));
        if (!st.buffer) {
            WL_LOG_W(kTag, "shot: no memory for the pictures");
            g_run.shots.clear();
            return;
        }
    }
    if (st.sending) {
        WlNetStreamStats now;
        wl_net_stream_stats(&now);
        if (now.files_sent + now.files_dropped < st.sent_mark && wl_net_stream_active()) return;
        st.sending = false;
    }
    if (!g_shot_asked) {
        if (g_run.shots.empty() || n < g_run.shots.front()) return;
        st.which = g_run.shots.front();
        g_run.shots.erase(g_run.shots.begin());
        g_shot_asked = wl_platform_video_grab_arm_half(st.buffer, st.capacity);
        if (!g_shot_asked) WL_LOG_W(kTag, "shot %u: the video backend took no grab", static_cast<unsigned>(st.which));
        return;
    }
    WlXfbGrabInfo info;
    if (!wl_platform_video_grab_done(&info)) return;
    g_shot_asked = false;
    const std::uint32_t w = info.width, h = info.lines;
    if (info.bytes == 0 || w > 640 || w * h * 2u > st.capacity) {
        WL_LOG_W(kTag, "shot %u: nothing copied (%ux%u)", static_cast<unsigned>(st.which), static_cast<unsigned>(w), static_cast<unsigned>(h));
        return;
    }
    if (wl_net_stream_active()) {
        const std::string name = "shot-" + std::to_string(st.which) + "-" + std::to_string(w) + "x" + std::to_string(h) + ".yuyv";
        WlNetStreamStats now;
        wl_net_stream_stats(&now);
        const WlResult r = wl_net_stream_send_data(name.c_str(), st.buffer, w * h * 2u);
        WL_LOG_I(kTag, "shot %s (present %u): %s", name.c_str(), static_cast<unsigned>(info.present), wl_result_name(r));
        if (r == WL_OK) st.sending = true, st.sent_mark = now.files_sent + now.files_dropped + 1u;
        return;
    }
    const std::string path = std::string(kTitleDir) + "/shot-" + std::to_string(st.which) + ".bmp";
    WlPlatformFile *f = nullptr;
    if (wl_platform_fs_open(path.c_str(), WL_FILE_WRITE_NEW, &f) != WL_OK) {
        WL_LOG_W(kTag, "shot: cannot write %s", path.c_str());
        return;
    }
    const std::uint32_t pitch = (w * 3u + 3u) & ~3u;
    const auto le32 = [](std::uint8_t *p, std::uint32_t v) { p[0] = static_cast<std::uint8_t>(v), p[1] = static_cast<std::uint8_t>(v >> 8), p[2] = static_cast<std::uint8_t>(v >> 16), p[3] = static_cast<std::uint8_t>(v >> 24); };
    std::uint8_t head[54] = {'B', 'M'};
    le32(head + 2, 54u + pitch * h);
    le32(head + 10, 54u);
    le32(head + 14, 40u);
    le32(head + 18, w);
    le32(head + 22, h);
    head[26] = 1;
    head[28] = 24;
    le32(head + 34, pitch * h);
    wl_platform_fs_write(f, head, sizeof head);
    static std::uint8_t row[640 * 3];
    for (std::uint32_t r = 0; r < h; ++r) {
        std::memset(row, 0, pitch);
        wl_xfb_decode_line(st.buffer + static_cast<std::size_t>(h - 1u - r) * w * 2u, w, row, 3, true);  // (bottom up, BGR)
        wl_platform_fs_write(f, row, pitch);
    }
    wl_platform_fs_close(f);
    WL_LOG_I(kTag, "shot %s (%ux%u)", path.c_str(), static_cast<unsigned>(w), static_cast<unsigned>(h));
}

// What a run kept of itself (--record-pads, --frame-times), written once it has stopped
ps2wii::PadRecorder g_pad_record;
std::vector<std::uint32_t> g_frame_us;
void write_records() {
    if (!g_run.record_pads.empty()) {
        const bool written = g_pad_record.write(g_run.record_pads);
        WL_LOG_I(kTag, "--record-pads %s: %u changes%s", g_run.record_pads.c_str(), static_cast<unsigned>(g_pad_record.rows()), written ? "" : ", not written");
        if (written) g_outputs.emplace_back(g_run.record_pads, g_run.record_pads.substr(g_run.record_pads.rfind('/') + 1));
    }
    if (g_run.frame_times) {
        const std::string path = std::string(kTitleDir) + "/frames.txt";
        std::FILE *const f = std::fopen(path.c_str(), "w");
        if (f) {
            std::fprintf(f, "frames 1 from %llu\n", static_cast<unsigned long long>(ps2::frame_count() - g_frame_us.size()));
            for (const std::uint32_t us : g_frame_us) std::fprintf(f, "%u\n", static_cast<unsigned>(us));
            if (std::fclose(f) == 0) {
                g_outputs.emplace_back(path, "frames.txt");
                WL_LOG_I(kTag, "--frame-times: %u vblanks written", static_cast<unsigned>(g_frame_us.size()));
            }
        }
    }
}

void on_vblank() {
    const std::uint32_t n = g_vblanks.load(std::memory_order_relaxed) + 1;
    g_vblanks.store(n, std::memory_order_relaxed);
    if (g_run.frame_times) {
        static std::uint64_t before = 0;
        const std::uint64_t now = wl_platform_time_us();
        if (before) g_frame_us.push_back(static_cast<std::uint32_t>(now - before));
        before = now;
    }
    // a line every --report-every vblanks: how far and how fast (the guest's vblanks per second of the console's clock)
    static std::uint64_t mark_ms = 0;
    static std::uint32_t mark_vblank = 0;
    if (n % g_run.report_every == 0) {
        const std::uint64_t now = wl_platform_time_ms();
        const std::uint64_t ms = mark_ms != 0 ? now - mark_ms : 0;
        WL_LOG_I(kTag, "vblank %u (frame %llu): %u.%02u vblanks a second, EE pc %08x", static_cast<unsigned>(n),
                 static_cast<unsigned long long>(ps2::frame_count()), ms ? static_cast<unsigned>((n - mark_vblank) * 1000ull / ms) : 0u,
                 ms ? static_cast<unsigned>((n - mark_vblank) * 100000ull / ms % 100) : 0u, static_cast<unsigned>(ps2::g_cpu.pc));
        {
            // (PS2_PHASES: where the time went, ps2/phase.hpp: each phase's share of the time since the last line, in
            // tenths of a percent, and how often it was entered a vblank)
            static bool asked = false;
            if (!asked) {
                asked = true;
                ps2::phase::g_on = !ps2::os::env("PS2_PHASES").empty();
#if defined(__wii__)
                if ((ps2::os::env("PS2_PHASES") == "pmc" || ps2::os::env("PS2_PHASES") == "stall") && !wl_hwcount_armed()) {
                    // (the counters' events, hwcount.c's table: cycles, L1 instruction misses, L1 data misses,
                    // instructions completed; "stall": the cycles an instruction fetch's miss and a load's miss
                    // took, not their numbers; counting in supervisor state, where all of this runs)
                    static const std::uint8_t kMisses[4] = {1, 5, 5, 2}, kStalls[4] = {1, 15, 15, 2};
                    const std::uint8_t *const kSelect = ps2::os::env("PS2_PHASES") == "stall" ? kStalls : kMisses;
                    const std::uint32_t mmcr0 = wl_hwcount_mmcr0(kSelect, 0), mmcr1 = wl_hwcount_mmcr1(kSelect);
                    __asm__ volatile("mtspr 952, %0" : : "r"(0u));
                    __asm__ volatile("mtspr 956, %0" : : "r"(mmcr1));
                    __asm__ volatile("mtspr 953, %0; mtspr 954, %0; mtspr 957, %0; mtspr 958, %0" : : "r"(0u));
                    __asm__ volatile("mtspr 952, %0" : : "r"(mmcr0));
                    ps2::phase::g_counted = true;
                    WL_LOG_I(kTag, "phases: the processor's counters on (MMCR0 %08x, MMCR1 %08x)", static_cast<unsigned>(mmcr0), static_cast<unsigned>(mmcr1));
                }
#endif
            } else if (ps2::phase::g_on && ms) {
                // (a few to a line: the log takes 512 bytes of one, and seventeen phases are more)
                char line[400];
                int at = 0;
                for (unsigned k = 0; k < ps2::phase::kKinds; ++k) {
                    // (the time base runs at a quarter of the bus's clock: 60.75 million a second)
                    const std::uint64_t us = ps2::phase::g_ticks[k] * 1000000ull / 60750000ull;
                    at += std::snprintf(line + at, sizeof line - static_cast<std::size_t>(at), "%s%s %u.%u%% (%u)", at ? ", " : "", ps2::phase::kNames[k],
                                        static_cast<unsigned>(us / ms / 10u), static_cast<unsigned>(us / ms % 10u),
                                        static_cast<unsigned>(ps2::phase::g_calls[k] / (n - mark_vblank)));
                    ps2::phase::g_ticks[k] = 0;
                    ps2::phase::g_calls[k] = 0;
                    if (at > 300 || k + 1 == ps2::phase::kKinds) {
                        WL_LOG_I(kTag, "phases: %s", line);
                        at = 0;
                    }
                }
                if (ps2::phase::g_counted) {
                    // (a vblank's: thousands of cycles, of instructions, and the misses of the two caches)
                    for (unsigned k = 0; k < ps2::phase::kKinds; ++k) {
                        std::uint64_t *const c = ps2::phase::g_counts[k];
                        const std::uint32_t per = n - mark_vblank;
                        WL_LOG_I(kTag, "counted: %s: %u kc, %u ki, %u I-misses, %u D-misses a vblank", ps2::phase::kNames[k], static_cast<unsigned>(c[0] / per / 1000u),
                                 static_cast<unsigned>(c[3] / per / 1000u), static_cast<unsigned>(c[1] / per), static_cast<unsigned>(c[2] / per));
                        c[0] = c[1] = c[2] = c[3] = 0;
                    }
                }
            }
        }
        {
            // (a frame that is ready before the display has a buffer free for it waits: the console's time it had to
            // spare, which the rate above does not show once it stands at the display's)
            static std::uint64_t waited_before = 0;
            WlVideoStats video;
            wl_platform_video_stats(&video);
            WL_LOG_I(kTag, "display: %u us waited a vblank", n != mark_vblank ? static_cast<unsigned>((video.buffer_wait_us - waited_before) / (n - mark_vblank)) : 0u);
            waited_before = video.buffer_wait_us;
        }
        if (g_run.sound)
            WL_LOG_I(kTag, "sound: %u frames missing, %u dropped since the last line", static_cast<unsigned>(g_sound_missing.exchange(0, std::memory_order_relaxed)),
                     static_cast<unsigned>(g_sound_dropped.exchange(0, std::memory_order_relaxed)));
#if defined(PS2_SPANS)
        {
            // (the console's time by stretch of the runtime, in ms a vblank: ps2/spans.hpp)
            static const char *const kNames[ps2::spans::kCount] = {"DMA to VIF1", "VIF1", "DMA to GIF", "other DMA", "part hook", "VU1 programs", "VU1 programs below 0x200", "kicks", "IOP", "IOP instructions", "IOP jobs", "GX prepare", "GX bind", "GX apply", "EE system calls", "EE hardware registers", "vblank", "present", "sound mixing", "film decoding"};
            const std::uint32_t vblanks = n - mark_vblank ? n - mark_vblank : 1;
            for (int i = 0; i < ps2::spans::kCount; ++i) {
                WL_LOG_I(kTag, "span %s: %u us a vblank, %u times", kNames[i], static_cast<unsigned>(ps2::spans::g_ticks[i] * 1000000ull / 60750000ull / vblanks),
                         static_cast<unsigned>(ps2::spans::g_calls[i] / vblanks));
                ps2::spans::g_ticks[i] = 0;
                ps2::spans::g_calls[i] = 0;
            }
            {
                // (the textures' binds: how many found their map and their palette's place as they were)
                static WlGxDirectStats before;
                WlGxDirectStats now;
                wl_gx_direct_stats(&now);
                WL_LOG_I(kTag, "binds a vblank: %u textures, %u kept, %u palettes loaded, %u by key", static_cast<unsigned>((now.textures - before.textures) / vblanks),
                         static_cast<unsigned>((now.textures_kept - before.textures_kept) / vblanks), static_cast<unsigned>((now.tlut_sent - before.tlut_sent) / vblanks),
                         static_cast<unsigned>((now.tlut_keyed - before.tlut_keyed) / vblanks));
                before = now;
            }
            for (ps2::spans::KeyRow &row : ps2::spans::g_keyed) {
                if (row.calls)
                    WL_LOG_I(kTag, "span of %08x: %u us a vblank, %u times in %u vblanks", static_cast<unsigned>(row.key),
                             static_cast<unsigned>(row.ticks * 1000000ull / 60750000ull / vblanks), static_cast<unsigned>(row.calls), static_cast<unsigned>(vblanks));
                row = {};
            }
        }
#endif
        if (g_run.census) {
            // (and what the title's own code did since the last line: host/title.hpp)
            ps2wii::title::report(n != mark_vblank ? n - mark_vblank : 1u);
            if (g_stack) WL_LOG_I(kTag, "census: the emulation's stack: %u of %u KB used at most", static_cast<unsigned>(wl_platform_stack_used(g_stack, g_stack_size) >> 10),
                                  static_cast<unsigned>(g_stack_size >> 10));
#if defined(PS2WII_RAM_PAGES)
            {
                static Ps2WiiRamPages before;
                Ps2WiiRamPages now;
                ps2wii_ram_pages_stats(&now);
                WL_LOG_I(kTag, "census: the EE's pages: %u looks and %u pages moved into MEM1 since the last line; the last look found %u used, %u of them in MEM2",
                         static_cast<unsigned>(now.looks - before.looks), static_cast<unsigned>(now.swaps - before.swaps), static_cast<unsigned>(now.touched),
                         static_cast<unsigned>(now.outside));
                before = now;
            }
#endif
            wl_mem_census_log(kTag, true);
            ps2::gs::gpu::report_holdings();
#if defined(PS2WII_HEAP_SITES)
            wl_heap_overflow_log_sites(10);
            log_new_sites();
#endif
        }
#if defined(__wii__)
        {
            // (the way back to the Homebrew Channel is a stub of its own at 0x80001800, "STUBHAXX" after its first
            // word: without it leaving powers the console off, wl_platform_exit. A run after which the console
            // was found off, answering nothing: said here when the stub goes, with the vblank.)
            static int stub = -1;
            const int there = std::memcmp(reinterpret_cast<const void *>(static_cast<std::uintptr_t>(0x80001804u)), "STUBHAXX", 8) == 0 &&
                              *reinterpret_cast<const volatile std::uint32_t *>(static_cast<std::uintptr_t>(0x80001800u)) != 0u;
            if (stub != there) {
                if (stub < 0) WL_LOG_I(kTag, "the loader's stub at 0x80001800: %s", there ? "there" : "not there (leaving will power the console off)");
                else WL_LOG_E(kTag, "the loader's stub at 0x80001800 %s by vblank %u (first word %08X)", there ? "is back" : "is GONE: something wrote over it",
                              static_cast<unsigned>(n), static_cast<unsigned>(*reinterpret_cast<const volatile std::uint32_t *>(static_cast<std::uintptr_t>(0x80001800u))));
                stub = there;
            }
        }
#endif
        mark_ms = now;
        mark_vblank = n;
    }
    if (!g_run.shots.empty() || g_shot_asked) shot_step(n);
#if defined(PS2WII_RAM_PAGES)
    if (g_run.fault_probe && n >= g_run.fault_probe && n < g_run.fault_probe + 60u) {
        const std::uintptr_t window = static_cast<std::uintptr_t>(PS2WII_EE_RAM_AT);
        const std::uint32_t before = ps2wii_guest_fault_count();
        // (plain loads of the timer's count, big-endian as the host reads: twice, the count must have gone on or stayed)
        const volatile std::uint32_t *const timer = reinterpret_cast<const volatile std::uint32_t *>(window + 0x10000000u);
        const std::uint32_t a = *timer, b = *timer;
        std::uint32_t reversed = 0;
        __asm__ volatile("lwbrx %0, 0, %1" : "=r"(reversed) : "r"(timer) : "memory");
        const std::uint32_t past = *reinterpret_cast<const volatile std::uint32_t *>(window + 0x02100000u);
        if (n == g_run.fault_probe || n == g_run.fault_probe + 59u)
            WL_LOG_I(kTag, "fault probe at vblank %u: the timer's count %08X %08X (as the guest's word %08X), a word past main memory %08X; %u faults for it, %u in all",
                     static_cast<unsigned>(n), static_cast<unsigned>(a), static_cast<unsigned>(b), static_cast<unsigned>(reversed), static_cast<unsigned>(past),
                     static_cast<unsigned>(ps2wii_guest_fault_count() - before), static_cast<unsigned>(ps2wii_guest_fault_count()));
    }
#endif
    if (g_run.crash_at && n == g_run.crash_at) {
        WL_LOG_W(kTag, "--crash-at %u: a write to address 0", static_cast<unsigned>(n));
        wl_platform_log_flush();
        *reinterpret_cast<volatile std::uint32_t *>(static_cast<std::uintptr_t>(0x4)) = 0xDEADu;
    }
    if (g_run.profile_vblanks) {
        static WlProfileRing ring;
        static std::uint32_t *storage;
        // (room for the samples asked for and a quarter more, a sample its callers and three words; taken before the
        // game has the heap: late in a fight no block of it is left that large)
        static const std::uint32_t kWords = std::min<std::uint32_t>(20u * 8000u, (g_run.profile_vblanks * g_run.profile_hz / 48u + 64u) * (g_run.profile_depth + 3u));
        if (!storage) storage = static_cast<std::uint32_t *>(std::malloc(kWords * 4));
        if (n == g_run.profile_from) {
            if (storage && wl_profile_ring_init(&ring, storage, kWords, g_run.profile_depth, WL_PROFILE_STOP_WHEN_FULL) == WL_OK &&
                wl_profile_start(&ring, g_run.profile_hz) == WL_OK)
                WL_LOG_I(kTag, "profile: sampling %u times a second from vblank %u", static_cast<unsigned>(g_run.profile_hz), static_cast<unsigned>(n));
            else WL_LOG_W(kTag, "profile: the sampler did not start");
        } else if (n == g_run.profile_from + g_run.profile_vblanks && wl_profile_running()) {
            wl_profile_stop();
            // (named by its window: several card runs leave theirs side by side)
            const std::string path = std::string(kTitleDir) + "/profile-" + std::to_string(g_run.profile_from) + ".txt";
            g_outputs.emplace_back(path, "profile-" + std::to_string(g_run.profile_from) + ".txt");
            const WlResult r = wl_profile_dump_file(&ring, nullptr, path.c_str());
            WL_LOG_I(kTag, "profile: %u samples over %u vblanks (%u dropped) into %s: %s", static_cast<unsigned>(ring.count),
                     static_cast<unsigned>(g_run.profile_vblanks), static_cast<unsigned>(ring.dropped), path.c_str(), wl_result_name(r));
            // (where the sampled loads and stores went: the guest's memories by their own addresses)
            std::uint32_t mem = 0, all = 0;
            const std::uint32_t *const hist = wl_profile_data_hist(&mem, &all);
            WL_LOG_I(kTag, "profile: %u of %u samples a load or a store; by 64 KB, most first:", static_cast<unsigned>(mem), static_cast<unsigned>(all));
            std::vector<std::pair<std::uint32_t, std::uint32_t>> rows;
            for (std::uint32_t i = 0; i < WL_PROFILE_EA_BUCKETS; ++i)
                if (hist[i]) rows.push_back({hist[i], i});
            std::sort(rows.rbegin(), rows.rend());
            {
                std::uint32_t n_pcs = 0;
                const std::uint32_t *pcs = wl_profile_stack_pcs(&n_pcs);
                std::string text;
                for (std::uint32_t k = 0; k < n_pcs; ++k) {
                    char word[12];
                    std::snprintf(word, sizeof word, " %08X", static_cast<unsigned>(pcs[k]));
                    text += word;
                    if (text.size() > 180 || k + 1 == n_pcs) {
                        WL_LOG_I(kTag, "profile: stack pcs%s", text.c_str());
                        text.clear();
                    }
                }
            }
            for (std::size_t k = 0; k < rows.size() && k < 60; ++k) {
                const std::uint32_t at = (rows[k].second < 1024u ? 0x80000000u : 0x90000000u) + ((rows[k].second & 1023u) << 16);
                const std::uint32_t guest = at - static_cast<std::uint32_t>(PS2WII_MEM2_BASE);
                WL_LOG_I(kTag, "profile:  %5u at %08X%s", static_cast<unsigned>(rows[k].first), static_cast<unsigned>(at),
                         at >= static_cast<std::uint32_t>(PS2WII_MEM2_BASE) && guest < 0x02000000u ? (" (guest " + std::to_string(guest >> 16) + " x64K)").c_str() : "");
            }
            std::free(storage);
            storage = nullptr;
        }
    }
#if defined(PS2WII_RAM_PAGES)
    ps2wii_ram_pages_step();
#endif
    if (g_run.step_frames) step_census(n);
    if (ps2::present_frame()) g_presented.fetch_add(1, std::memory_order_relaxed);
    static WlRawInput raw;
    wl_platform_input_poll(&raw);
    const bool scripted = ps2::frame_count() <= g_scripted_until;
    for (std::uint32_t port = 0; port < 2; ++port) {
        WlPs2Pad pad;
        wl_ps2_pad_map(&raw, port, &pad);
        if (pad.home) {
            WL_LOG_I(kTag, "HOME: leaving at vblank %u", static_cast<unsigned>(n));
            if (!g_run.record_pads.empty() || g_run.frame_times) {  // (by the run's own end, which writes them)
                ps2::halt("HOME");
                return;
            }
            wl_platform_exit(WL_EXIT_LOADER);
        }
        if (port == 1) {
            static bool connected = false;
            if (pad.connected != connected) ps2::set_pad_connected(1, pad.connected);
            connected = pad.connected;
            if (!connected) continue;
        } else if (scripted) {
            continue;  // (the play script's presses hold port 0)
        }
        if (port == 0 && !g_run.record_pads.empty()) {
            // (what is set now the game gets at the next frame)
            ps2wii::PadRow row;
            row.frame = ps2::frame_count() + 1;
            row.buttons = pad.buttons;
            std::copy(pad.axes, pad.axes + 4, row.axes);
            g_pad_record.frame(row);
        }
        ps2::set_pad_buttons(pad.buttons, static_cast<int>(port));
        for (int a = 0; a < 4; ++a) ps2::set_pad_axis(a, pad.axes[a], static_cast<int>(port));
    }
}

// ---- the stall and freeze lines (the system watch's thread, once a second) -------------------------------------------

void watch_tick(void *) {
    static std::uint32_t seen_vblanks, seen_frames;
    static std::uint64_t vblank_ms, frame_ms;
    static bool stall_said, freeze_said, started;
    if (g_watch_paused.load(std::memory_order_relaxed)) {
        started = false;  // (the launcher's screen is up: no vblank is due; the clocks start again after it)
        return;
    }
    const std::uint64_t now = wl_platform_time_ms();
    const std::uint32_t v = g_vblanks.load(std::memory_order_relaxed), f = g_presented.load(std::memory_order_relaxed);
    if (!started) {
        started = true;
        vblank_ms = frame_ms = now;
    }
    if (v != seen_vblanks) {
        seen_vblanks = v;
        vblank_ms = now;
        stall_said = false;
    }
    if (f != seen_frames) {
        seen_frames = f;
        frame_ms = now;
        freeze_said = false;
    }
    const unsigned pc = static_cast<unsigned>(ps2::g_cpu.pc);
    if (!stall_said && now - vblank_ms >= kStallMs) {
        stall_said = true;
        WL_LOG_E(kTag, "stall: no scheduling for %u s (no vblank since %u; %u frames shown; EE pc %08x)", static_cast<unsigned>(kStallMs / 1000),
                 static_cast<unsigned>(v), static_cast<unsigned>(f), pc);
        wl_mem_census_log(kTag, true);
        wl_platform_log_flush();
    }
    if (!freeze_said && now - frame_ms >= kFreezeMs) {
        freeze_said = true;
        WL_LOG_E(kTag, "freeze: no new frame for %u s (%u frames shown; vblank %u; EE pc %08x)", static_cast<unsigned>(kFreezeMs / 1000),
                 static_cast<unsigned>(f), static_cast<unsigned>(v), pc);
        wl_platform_log_flush();
    }
}

// An exception nothing catches ends the program through std::terminate: say which, with the log flushed, before abort.
[[noreturn]] void on_terminate() {
    const char *what = "no exception";
    try {
        if (const std::exception_ptr e = std::current_exception()) std::rethrow_exception(e);
    } catch (const std::exception &e) {
        what = e.what();
    } catch (...) {
        what = "an exception of another type";
    }
    WL_LOG_E(kTag, "terminate: %s (EE pc %08x)", what, static_cast<unsigned>(ps2::g_cpu.pc));
    wl_platform_log_flush();
    std::abort();
}

void *emulate(void *arg) {
    *static_cast<int *>(arg) = ps2::run();
    ps2::flush_memcard();
    return nullptr;
}

// The launcher's screen (host/launcher.h), once the disc's program is loaded and just before the machine starts: the
// video it starts is the one the GS's backend would start a moment later, with the heap as it would be then. Its
// choices are the options config.txt and the loader's arguments did not say:
//   Sound        --sound
//   Frames       --draw-every 1 or auto
//   Diagnostics  --census, --report-every 60 (a line a second) and the hardware counters (wl/platform/hwcount.h:
//                the defaults of an empty hwcount.txt, given as a virtual file when the folder has none). Those are
//                what is cheap to leave on for a whole run; --profile, --step-census, --shot and the traces are not
//                (memory the fight needs, a frame that takes seconds, the card written, the log flooded)
#if defined(__wii__)
void run_launcher(const std::string &program) {
    std::string title = ps2wii::title::display_name();
    if (title.empty()) title = PS2WII_TITLE;
    // (the program's name on the disc: cdrom0:\SLUS_210.59;1 is SLUS_210.59)
    std::string name = program.substr(program.find(':') == std::string::npos ? 0 : program.find(':') + 1);
    name.erase(0, name.find_first_not_of("\\/"));
    name = name.substr(0, name.find(';'));
    char disc[96];
    std::snprintf(disc, sizeof disc, "%s, %u MB", name.c_str(), static_cast<unsigned>(wl_ps2_disc_size(g_disc) >> 20));
    std::vector<const char *> presses;
    for (const std::string &p : g_run.launcher_presses) presses.push_back(p.c_str());
    WlPs2LauncherInfo info{};
    info.title = title.c_str();
    info.folder = kTitleDir;
    info.disc = disc;
    info.sound_given = g_run.sound_given;
    info.draw_every_given = g_run.draw_every_given;
    info.presses = presses.data();
    info.press_count = static_cast<std::uint32_t>(presses.size());
    WlPs2LauncherChoices chosen;
    wl_ps2_launcher_run(&info, &chosen);
    if (!g_run.sound_given) g_run.sound = chosen.sound;
    if (g_run.draw_every_given < 0) ps2::g_options.draw_every = chosen.every_frame ? 1u : 0u;
    if (chosen.diagnostics) {
        g_run.census = true;
        if (!g_run.report_every_given) g_run.report_every = ps2::g_options.pal ? 50u : 60u;
        if (!wl_hwcount_armed()) {
            static const char kCounters[] = "# the launcher's Diagnostics: the counters' defaults\n";
            const std::string path = std::string(kTitleDir) + "/" WL_HWCOUNT_FILE;
            (void)wl_platform_fs_virtual_set(path.c_str(), kCounters, sizeof kCounters - 1);
            const WlResult armed = wl_hwcount_arm(kTitleDir);
            if (armed != WL_OK) WL_LOG_W(kTag, "the hardware counters did not start: %s", wl_result_name(armed));
        }
    }
    WL_LOG_I(kTag, "the launcher's choices: sound %s, --draw-every %s, census %s, a report every %u vblanks, hardware counters %s",
             g_run.sound ? "on" : "off", ps2::g_options.draw_every == 0 ? "auto" : std::to_string(ps2::g_options.draw_every).c_str(),
             g_run.census ? "on" : "off", static_cast<unsigned>(g_run.report_every), wl_hwcount_armed() ? "on" : "off");
}
#endif

}  // namespace

int main(int argc, char **argv) {
#if defined(__wii__)
    // A loader kept for the way back (wl/platform/return_area.h) out of MEM2's arena before anything carves from its top:
    // the Bluetooth stack's buffers were carved over it, and the exit's jump to the loader's stub ran into them
    if (wl_return_area_held() && reinterpret_cast<std::uintptr_t>(SYS_GetArena2Hi()) > WL_RETURN_AT)
        SYS_SetArena2Hi(reinterpret_cast<void *>(static_cast<std::uintptr_t>(WL_RETURN_AT)));
    ps2wii_guest_mem_place();  // before anything else touches MEM2
#if defined(PS2WII_RAM_PAGES)
    // --guest-faults (the loader's arguments): a load or store of the translated code that lands in the window outside
    // the memory's pages is done as the guest's access by the runtime's far path (guest_fault_wii.c), not a crash
#if defined(PS2_RAM_UNCHECKED)
    // (a build whose near loads and stores test nothing has them always: ps2/unit_memory.hpp)
    const bool guest_faults = true;
#else
    const bool guest_faults = start_switch(argc, argv, "--guest-faults");
#endif
    if (guest_faults) {
        ps2wii_guest_fault_install();
        ps2wii_guest_fault_use_runtime();
    }
#endif
    {
        // (the processor's address translation as the system left it: the block translations' registers, upper and
        // lower, the page table's and the segments'; what a mapping of the guest's memory by pages has to live beside)
        std::uint32_t d[16], i[16], sr[16], sdr1, hid4;
#define PS2WII_SPR(n, to) __asm__ volatile("mfspr %0, " #n : "=r"(to))
        PS2WII_SPR(536, d[0]); PS2WII_SPR(537, d[1]); PS2WII_SPR(538, d[2]); PS2WII_SPR(539, d[3]);
        PS2WII_SPR(540, d[4]); PS2WII_SPR(541, d[5]); PS2WII_SPR(542, d[6]); PS2WII_SPR(543, d[7]);
        PS2WII_SPR(568, d[8]); PS2WII_SPR(569, d[9]); PS2WII_SPR(570, d[10]); PS2WII_SPR(571, d[11]);
        PS2WII_SPR(572, d[12]); PS2WII_SPR(573, d[13]); PS2WII_SPR(574, d[14]); PS2WII_SPR(575, d[15]);
        PS2WII_SPR(528, i[0]); PS2WII_SPR(529, i[1]); PS2WII_SPR(530, i[2]); PS2WII_SPR(531, i[3]);
        PS2WII_SPR(532, i[4]); PS2WII_SPR(533, i[5]); PS2WII_SPR(534, i[6]); PS2WII_SPR(535, i[7]);
        PS2WII_SPR(560, i[8]); PS2WII_SPR(561, i[9]); PS2WII_SPR(562, i[10]); PS2WII_SPR(563, i[11]);
        PS2WII_SPR(564, i[12]); PS2WII_SPR(565, i[13]); PS2WII_SPR(566, i[14]); PS2WII_SPR(567, i[15]);
        PS2WII_SPR(25, sdr1); PS2WII_SPR(1011, hid4);
#undef PS2WII_SPR
        for (std::uint32_t k = 0; k < 16; ++k) __asm__ volatile("mfsrin %0, %1" : "=r"(sr[k]) : "r"(k << 28));
        for (std::uint32_t k = 0; k < 8; ++k)
            WL_LOG_I(kTag, "mmu: DBAT%u %08X %08X  IBAT%u %08X %08X  SR%u %08X SR%u %08X", static_cast<unsigned>(k), static_cast<unsigned>(d[2 * k]), static_cast<unsigned>(d[2 * k + 1]),
                     static_cast<unsigned>(k), static_cast<unsigned>(i[2 * k]), static_cast<unsigned>(i[2 * k + 1]), static_cast<unsigned>(2 * k), static_cast<unsigned>(sr[2 * k]),
                     static_cast<unsigned>(2 * k + 1), static_cast<unsigned>(sr[2 * k + 1]));
        WL_LOG_I(kTag, "mmu: SDR1 %08X HID4 %08X", static_cast<unsigned>(sdr1), static_cast<unsigned>(hid4));
    }
    const bool mem = ps2wii::platform_start(nullptr);
#else
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <folder standing for the SD card> [options...]\n", argv[0]);
        return 2;
    }
    const bool mem = ps2wii::platform_start(argv[1]);
    --argc;
    ++argv;  // (the options follow, as the loader's do on the console)
#endif
    wl_platform_fs_mount(WL_DEVICE_SD);
    // The L2 cache in its fast mode (64-byte fetch: a miss brings the line's other half too; miss-under-miss: an
    // instruction fetch's miss does not wait for a data miss) by WiiLibs' sequence (hwcount.h, wl_platform_cpu_tune),
    // before the log's thread: the console's frame is bound by misses (the counters: 20-46% of its cycles wait for
    // loads), and the mode halved the L2's misses of WiiLibs' Xbox titles. --l2old (the loader's arguments or config.txt): the
    // slow mode Nintendo's OS and libogc leave, for an A/B card.
    WlCpuTune tune{};
    tune.l2_fast = !start_switch(argc, argv, "--l2old");
    // --speculate: a load behind a branch not decided yet may go to memory ahead of it (HID0[SPD] cleared). 3% off an Xbox
    // title's frame on a console, in WiiLibs; not measured here, so asked for. First the block address translation
    // covers exactly MEM1 and MEM2, so that no such load of a wild address reaches the bus.
    // (the translated code lies in MEM2, far past where the SDK has code there)
    tune.spd0 = start_switch(argc, argv, "--speculate") && wl_platform_mem_bats_exact(true);
    WlCpuTuneReport tuned{};
    const bool l2_fast = wl_platform_cpu_tune(&tune, &tuned);
    // --poison: the heap's free memory filled with a pattern before anything takes it, as the console leaves it full of
    // whatever ran before (Dolphin starts with zeros): what reads memory nothing wrote then shows in Dolphin too.
    std::size_t poisoned = 0;
    if (start_switch(argc, argv, "--poison")) {
            void *head = nullptr;
            for (std::size_t size : {std::size_t{1} << 20, std::size_t{64} << 10, std::size_t{4} << 10, std::size_t{256}})
                while (void *const p = std::malloc(size)) {
                    auto *const b = static_cast<std::uint8_t *>(p);
                    for (std::size_t k = sizeof(void *); k < size; ++k) b[k] = static_cast<std::uint8_t>(k * 37u + 0x5Bu);
                    *static_cast<void **>(p) = head;
                    head = p;
                    poisoned += size;
                }
            while (head) {
                void *const next = *static_cast<void **>(head);
                std::free(head);
                head = next;
            }
        }
    wl_platform_log_init((std::string(kTitleDir) + "/logs").c_str());
    {
        char text[480];
        wl_cpu_tune_text(&tune, &tuned, text, sizeof text);
        WL_LOG_I(kTag, "L2 cache: %s; %s", !tune.l2_fast ? "the slow fetch mode kept (--l2old)" : l2_fast ? "the fast fetch mode on" : "the fast fetch mode not taken", text);
        if (poisoned) WL_LOG_I(kTag, "--poison: %u KB of the heap filled with a pattern", static_cast<unsigned>(poisoned >> 10));
    }
    // (the Broadway's and the GPU's counters, when hwcount.txt is in the title's folder: wl/platform/hwcount.h)
    // (--no-hwcount: not armed, hwcount.txt or not: the processor's counters are then free for PS2_PHASES=pmc)
    if (!start_switch(argc, argv, "--no-hwcount")) wl_hwcount_arm(kTitleDir);
    wl_platform_crash_report_install();
#if defined(__wii__)
    {
        // a crash's report left by the run before (its mailbox: the top of MEM2's arena), logged, and the mailbox ready
        // for this run's
        // (logged once the network stream is open, below: g_crash_report)
        void *const box = reinterpret_cast<void *>(static_cast<std::uintptr_t>(PS2WII_CRASH_BOX));
        (void)wl_platform_crash_mailbox_take(box, PS2WII_CRASH_BOX_BYTES, g_crash_report, sizeof g_crash_report);
        wl_platform_crash_mailbox(box, PS2WII_CRASH_BOX_BYTES);
    }
#endif
    std::set_terminate(on_terminate);
#if defined(__wii__)
    wl_ps2_stdio_to_log();
    WL_LOG_I(kTag, "guest memory: MEM2 %08x-%08x (EE %08x, IOP %08x, scratchpad %08x), code above %08x", static_cast<unsigned>(PS2WII_MEM2_BASE),
             static_cast<unsigned>(PS2WII_MEM2_END), static_cast<unsigned>(PS2WII_EE_RAM_AT), static_cast<unsigned>(PS2WII_IOP_RAM_AT),
             static_cast<unsigned>(PS2WII_SPR_AT), static_cast<unsigned>(PS2WII_HITEXT_AT));
    {
        // (wl/platform/return_area.h: where an exit goes)
        const volatile WlReturnArea *const area = wl_return_area();
        const auto *const stub = reinterpret_cast<const volatile std::uint32_t *>(static_cast<std::uintptr_t>(WL_RETURN_STUB));
        const bool signed_stub = stub[1] == 0x53545542u && stub[2] == 0x48415858u;
        WL_LOG_I(kTag, "way back: the stub at 0x80001800 is %s (%08x %08x %08x %08x); the return area %s (magic %08x, %u bytes, CRC %08x, entry %08x); MEM2's arena ends at %08x",
                 !signed_stub ? "none" : stub[3] == WL_RETURN_MAGIC ? "the loader's" : stub[3] == WL_RETURN_MAGIC_RECEIVER ? "the receiver's" : "another loader's (the Homebrew Channel's)",
                 static_cast<unsigned>(stub[0]), static_cast<unsigned>(stub[4]), static_cast<unsigned>(stub[5]), static_cast<unsigned>(stub[24]),
                 wl_return_area_held() ? "holds a loader" : "is empty", static_cast<unsigned>(area->magic), static_cast<unsigned>(area->dol_size),
                 static_cast<unsigned>(area->dol_crc), static_cast<unsigned>(reinterpret_cast<const volatile std::uint32_t *>(static_cast<std::uintptr_t>(WL_RETURN_DOL_AT))[56]),
                 static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(SYS_GetArena2Hi())));
    }
#endif
    WL_LOG_I(kTag, "title %s, folder %s", PS2WII_TITLE, kTitleDir);
    if (!mem) WL_LOG_E(kTag, "the platform's heaps did not start");
    if (wl_platform_system_watch_start(1000, watch_tick, nullptr) != WL_OK) WL_LOG_W(kTag, "the system watch did not start: no stall or freeze lines");

    ps2::g_options.pal = false;
    ps2::g_options.exec_in_runner = true;
    // (the network stream before the other options: a run sent over the network whose options are not understood
    // says so to the PC and leaves by itself, wl/platform/stop.h, rather than waiting for a button)
    for (int i = 1; i + 1 < argc; ++i) {
        if (argv[i] && std::strcmp(argv[i], "--net") == 0) g_run.net = argv[i + 1];
        if (argv[i] && std::strcmp(argv[i], "--name") == 0) g_run.name = argv[i + 1];
    }
    if (!g_run.net.empty()) {
        // (the log so far goes too: the stream sends what the log's ring holds; the files once each is closed)
        const WlResult r = wl_net_stream_open(g_run.net.c_str(), g_run.name.c_str());
        // (the files go at the end: g_outputs)
        WL_LOG_I(kTag, "the network stream (%s, run %s): %s", g_run.net.c_str(), g_run.name.c_str(), wl_result_name(r));
        // (--net-pattern KB: a file of counting words, each its own byte offset, to check what the stream delivers)
        for (int i = 1; i + 1 < argc; ++i) {
            if (r != WL_OK || !argv[i] || std::strcmp(argv[i], "--net-pattern") != 0) continue;
            const std::uint32_t bytes = static_cast<std::uint32_t>(std::strtoul(argv[i + 1], nullptr, 10)) << 10;
            auto *const words = static_cast<std::uint32_t *>(std::malloc(bytes));
            if (!words) break;
            for (std::uint32_t k = 0; k < bytes / 4u; ++k) words[k] = k * 4u;
            WL_LOG_I(kTag, "net pattern: %u KB: %s", static_cast<unsigned>(bytes >> 10), wl_result_name(wl_net_stream_send_data("pattern.bin", words, bytes)));
            break;  // (kept for the run: the stream reads it when its turn comes)
        }
        // the run before's whole log off the card (its end included, which a crash or an exit may keep from its own
        // stream): the logs are log-00 up, this run's the last, so the one before it is two below the first unused
        if (r == WL_OK) {
            // (by stat, as the log's file was made: through stdio, which the platform's directory cache may not know yet)
            static char previous[96];
            int first_free = 0;
            struct stat st;
            for (; first_free < 100; ++first_free) {
                std::snprintf(previous, sizeof previous, "%s/logs/log-%02d.log", kTitleDir, first_free);
                if (stat(previous, &st) != 0) break;
            }
            if (first_free >= 2) {
                std::snprintf(previous, sizeof previous, "%s/logs/log-%02d.log", kTitleDir, first_free - 2);
                if (stat(previous, &st) == 0) {
                    WL_LOG_I(kTag, "the run before's log: %s, %ld bytes (this run's: log-%02d)", previous, static_cast<long>(st.st_size), first_free - 1);
                }
            }
        }
    }
#if defined(__wii__)
    {
        // what the loader wrote before a failure of its own (wii/loader: a run sent over the network), said and let go
        const std::string loader_fail = std::string(kTitleDir).substr(0, std::string(kTitleDir).rfind('/')) + "/loader-fail.txt";
        if (FILE *f = std::fopen(loader_fail.c_str(), "rb")) {
            char text[256] = {};
            const std::size_t got = std::fread(text, 1, sizeof text - 1, f);
            std::fclose(f);
            text[got] = '\0';
            WL_LOG_E(kTag, "the loader failed before this run: %s", text);
            std::remove(loader_fail.c_str());
        }
    }
    if (g_crash_report[0]) {
        WL_LOG_E(kTag, "the previous run crashed; its report:");
        for (char *line = std::strtok(g_crash_report, "\n"); line; line = std::strtok(nullptr, "\n")) WL_LOG_E(kTag, "  %s", line);
    }
#if defined(PS2WII_RAM_PAGES)
    if (guest_faults) WL_LOG_I(kTag, "guest faults: on (the runtime's far path for the window's unmapped addresses)");
    // --fault-test [crash|unknown] (the loader's arguments): the guest fault handler's self-test, then back to the
    // loader; "crash" ends it with a read of host address 0x10, "unknown" with an lwarx on the guest's span: either
    // must give the crash report (in the next run's log)
    for (int i = 1; i < argc; ++i) {
        if (!argv[i] || std::strcmp(argv[i], "--fault-test") != 0) continue;
        const char *const then = i + 1 < argc ? argv[i + 1] : "";
        const std::uint32_t failed = ps2wii_guest_fault_selftest(std::strcmp(then, "crash") == 0 ? 1u : std::strcmp(then, "unknown") == 0 ? 2u : 0u);
        WL_LOG_I(kTag, "fault test: done (%u failed): back to the loader", static_cast<unsigned>(failed));
        if (wl_net_stream_active()) {
            wl_platform_log_shutdown();
            wl_net_stream_close(15000);
        }
        wl_platform_exit(WL_EXIT_LOADER);
    }
#endif
#endif
    if (!load_options(argc, argv)) fail("the options are not understood (config.txt or the loader's arguments)");
    for (const ps2::Press &p : ps2::g_options.presses) g_scripted_until = std::max<std::uint64_t>(g_scripted_until, p.frame + p.frames);
    for (const ps2::AxisPress &p : ps2::g_options.axis_presses) g_scripted_until = std::max<std::uint64_t>(g_scripted_until, p.frame + p.frames);

    if (!open_disc()) fail("no disc image in the title's folder (disc.iso, or disc.000, disc.001, ...)");
    std::string program, why;
    std::vector<std::uint8_t> elf;
    if (!ps2::disc::read_boot_elf(program, elf, why)) {
        WL_LOG_E(kTag, "%s", why.c_str());
        fail("the disc's program could not be read");
    }
    ps2::g_options.disc_program = true;
    wl_ps2_memcard_use(0);  // (--memcard: the card in its file, memcard_source.hpp; its image does not fit the heap)
    ps2::g_options.program_path = program;
    register_generated_code();
    register_generated_vu();
    register_generated_strips();
    register_generated_iop();
    ps2wii::title::start();
    ps2::gs::gpu::list_rooms_now();
    std::uint32_t entry = 0;
    if (!ps2::load_elf(elf, entry)) fail("the disc's program could not be loaded");
    WL_LOG_I(kTag, "program %s (%u bytes), entry %08x", program.c_str(), static_cast<unsigned>(elf.size()), static_cast<unsigned>(entry));
    std::vector<std::uint8_t>().swap(elf);

    wl_platform_input_init();
#if defined(__wii__)
    // (a person's run from the Homebrew Channel: the launcher's screen first; a network run or --no-launcher: none)
    if (g_run.net.empty() && !g_run.no_launcher) {
        g_watch_paused.store(true, std::memory_order_relaxed);
        run_launcher(program);
        g_watch_paused.store(false, std::memory_order_relaxed);
    }
#endif
    // (the sink is set before the machine starts: the sound chip asks at its reset whether anything listens)
    if (g_run.sound) ps2::iop::spu2::set_sink(sound_out);
    // (a title that asked for a call every vblank in title::start has it after the runner's)
    if (std::function<void()> title_vblank = std::move(ps2::g_options.on_vblank))
        ps2::g_options.on_vblank = [title_vblank = std::move(title_vblank)] {
            on_vblank();
            title_vblank();
        };
    else
        ps2::g_options.on_vblank = on_vblank;
    std::vector<std::string> args{program};
    args.insert(args.end(), g_run.guest_args.begin(), g_run.guest_args.end());
    ps2::boot(entry, args);
    if (!g_run.state_path.empty()) {
        WL_LOG_I(kTag, "loading the state %s", g_run.state_path.c_str());
        if (!ps2::load_state(g_run.state_path)) fail("the save state could not be loaded (its version, or the file: see the log)");
        WL_LOG_I(kTag, "the state is loaded: frame %llu", static_cast<unsigned long long>(ps2::frame_count()));
    }
    if (g_run.run_frames) ps2::g_options.max_frames = ps2::frame_count() + g_run.run_frames;
    if (g_run.frame_times) g_frame_us.reserve(g_run.run_frames ? g_run.run_frames : 36000);
    if (g_run.sound) {
        const WlResult started = wl_platform_audio_start(48000, 256, sound_fill, nullptr);
        if (started == WL_OK) WL_LOG_I(kTag, "sound: on (48000 Hz, a ring of %u frames)", static_cast<unsigned>(kSoundFrames));
        else WL_LOG_W(kTag, "sound: the audio output did not start (%d)", static_cast<int>(started));
    }
#if defined(PS2WII_HEAP_SITES)
    // (from here on: what the emulation takes while it runs, not what the start took for good)
    if (g_run.census) {
        const std::size_t bytes = 768u << 10;
        if (void *storage = std::malloc(bytes)) (void)wl_heap_overflow_track_sites(storage, bytes, 256, 8);
    }
#endif
    wl_mem_census_log(kTag, true);

    // the emulation on a stack of its own (libogc's main thread has 128 KB): the generated code calls itself up to
    // ps2::kMaxDepth deep
    const std::size_t stack_size = (static_cast<std::size_t>(g_run.stack_kb) << 10) & ~static_cast<std::size_t>(31);
    void *stack = std::aligned_alloc(32, stack_size);
    if (stack == nullptr) fail("no memory for the emulation's stack");
    g_stack = stack;
    g_stack_size = stack_size;
    int result = 0;
#if defined(__wii__)
    // A network run's watchdog: no guest vblank for 30 s (a freeze that is not a crash, which reloads by itself, nor a
    // GPU hang, which gx_hang_wii leaves) goes back to the loader's stub as a crash does. With the loader's own stub
    // there (wl/platform/return_area.h) that is the loader waiting for the next run; a freeze used to leave the console
    // in the run until someone reset it.
    if (wl_net_stream_active()) {
        static syswd_t watchdog;
        if (SYS_CreateAlarm(&watchdog) == 0) {
            const struct timespec every = {5, 0};
            SYS_SetPeriodicAlarm(watchdog, &every, &every, [](syswd_t, void *) {
                static std::uint32_t last = ~0u, still = 0;
                const std::uint32_t now = g_vblanks.load(std::memory_order_relaxed);
                still = now == last ? still + 1 : 0;
                last = now;
                if (still >= 6) __reload();
            }, nullptr);
        }
    }
#endif
    const WlResult ran = wl_platform_run_on_stack(emulate, &result, stack, stack_size, nullptr);
    WL_LOG_I(kTag, "the emulation stopped (%s, %d) at frame %llu: %s; its stack: %u of %u KB used", wl_result_name(ran), result,
             static_cast<unsigned long long>(ps2::frame_count()), ps2::halt_reason().c_str(),
             static_cast<unsigned>(wl_platform_stack_used(stack, stack_size) >> 10), static_cast<unsigned>(stack_size >> 10));
#if defined(__wii__) && defined(PS2WII_RAM_PAGES)
    if (guest_faults) WL_LOG_I(kTag, "guest faults: %u done", static_cast<unsigned>(ps2wii_guest_fault_count()));
#endif
    wl_mem_census_log(kTag, true);
    // (the game asked to run another program: which one, when the title knows it; none is run here yet)
    if (const ps2::ExecRequest &exec = ps2::exec_request(); exec.asked) {
        const char *const which = ps2wii::title::other_program(exec.path, exec.args);
        const std::string what = which ? std::string(which) + " is a program of its own, not in this port yet"
                                       : "the game asked to run another program (" + (exec.path.empty() ? std::string("ExecPS2") : exec.path) + "), which this port does not run";
        fail(what.c_str());
    }
    write_records();
#if defined(__wii__)
    // the card's log written and closed first (the exit's own close came too late on network runs: their logs on the card
    // stopped short), then the run's files over the network, then the stream ended while the network is still up
    if (wl_net_stream_active()) {
        // (a watchdog: an end that has not left in 40 s goes back to the loader's stub, as a crash does; two network
        // runs' ends hung and left the console for someone to reset)
        static syswd_t end_alarm;
        if (SYS_CreateAlarm(&end_alarm) == 0) {
            const struct timespec in = {40, 0};
            SYS_SetAlarm(end_alarm, &in, [](syswd_t, void *) { __reload(); }, nullptr);
        }
        // (closed, not only flushed: a file of the card grown ahead takes its length at its close, and a log closed
        // only by the exit's own close was found cut short at the next run; the lines after this go to the network)
        wl_platform_log_shutdown();
        send_outputs();
        wl_net_stream_close(15000);
    }
    wl_platform_exit(WL_EXIT_LOADER);
#else
    wl_platform_log_flush();
    std::free(stack);
    return result;
#endif
}

#if defined(__wii__)
#if defined(PS2WII_HEAP_SITES)
// (looking for what grows: every block of operator new carries its caller, and the callers' live blocks are counted)
namespace {
struct NewSite {
    void *caller;
    std::int32_t live;
    std::uint32_t bytes;
};
NewSite g_new_sites[1024];
NewSite &new_site(void *caller) {
    std::uint32_t i = (reinterpret_cast<std::uintptr_t>(caller) >> 2) & 1023u;
    while (g_new_sites[i].caller != caller && g_new_sites[i].caller != nullptr) i = (i + 1) & 1023u;
    g_new_sites[i].caller = caller;
    return g_new_sites[i];
}
}  // namespace
void log_new_sites() {
    for (int n = 0; n < 12; ++n) {
        NewSite *best = nullptr;
        for (NewSite &s : g_new_sites)
            if (s.caller && s.live > 0 && (!best || s.live > best->live)) best = &s;
        if (!best) break;
        WL_LOG_I("ps2wii", "operator new: %d blocks live (%u KB) from %p", static_cast<int>(best->live), static_cast<unsigned>(best->bytes >> 10), best->caller);
        best->live = -best->live;  // (said)
    }
    for (NewSite &s : g_new_sites)
        if (s.live < 0) s.live = -s.live;
}
void *operator new(std::size_t size) {
    void *const caller = __builtin_return_address(0);
    if (void *p = std::malloc(size + 16)) {
        NewSite &s = new_site(caller);
        ++s.live;
        s.bytes += static_cast<std::uint32_t>(size);
        static_cast<void **>(p)[0] = caller;
        static_cast<std::uint32_t *>(p)[1] = static_cast<std::uint32_t>(size);
        return static_cast<char *>(p) + 16;
    }
    WL_LOG_E("ps2wii", "operator new: %zu bytes refused, called from %p", size, caller);
    wl_platform_log_flush();
    throw std::bad_alloc();
}
void operator delete(void *p) noexcept {
    if (!p) return;
    void *const block = static_cast<char *>(p) - 16;
    NewSite &s = new_site(static_cast<void **>(block)[0]);
    --s.live;
    s.bytes -= static_cast<std::uint32_t *>(block)[1];
    std::free(block);
}
#else
// A request malloc cannot meet is logged with its size and caller before std::bad_alloc.
void *operator new(std::size_t size) {
    if (void *p = std::malloc(size != 0 ? size : 1)) return p;
    // (whoever keeps memory to save work gives some back, a piece at a time: host/platform_start.hpp)
    while (ps2wii::reclaim(static_cast<unsigned long>(size)))
        if (void *p = std::malloc(size != 0 ? size : 1)) return p;
    // (what the heap and the GX backend hold as it fails)
    wl_mem_census_log("ps2wii", true);
    ps2::gs::gpu::holdings_to_log();
    WL_LOG_E("ps2wii", "operator new: %zu bytes refused, called from %p", size, __builtin_return_address(0));
    wl_platform_log_flush();
    throw std::bad_alloc();
}
void operator delete(void *p) noexcept { std::free(p); }
#endif
void *operator new[](std::size_t size) { return operator new(size); }
void operator delete[](void *p) noexcept { operator delete(p); }
void operator delete(void *p, std::size_t) noexcept { operator delete(p); }
void operator delete[](void *p, std::size_t) noexcept { operator delete(p); }
#endif
