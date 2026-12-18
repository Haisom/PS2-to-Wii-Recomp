#include "ps2wii/input.hpp"
#include "ps2wii/controls.hpp"
#if defined(PS2WII_BOOT_DIAGNOSTICS)
#include "ps2wii/button_probe.hpp"
#include "ps2wii/trace_history.hpp"
#endif

#include "ps2/generated.hpp"
#include "ps2/memory.hpp"
#include "ps2/system.hpp"
#if defined(PS2WII_CODE_OVERLAYS)
#include "ps2wii/overlay_dispatch.hpp"
#endif

#include <gccore.h>
#include <ogc/lwp.h>
#include <ogc/lwp_watchdog.h>
#include <ogc/console.h>
#include <ogc/system.h>
#include <ogc/usbstorage.h>
#include <sdcard/wiisd_io.h>
#include <wiiuse/wpad.h>
#include <fat.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <pthread.h>
#include <string>
#include <sys/stat.h>
#include <vector>

#if defined(PS2WII_BOOT_DIAGNOSTICS)
ps2::u32x4 ps2wii_vector_round_trip(ps2::u32x4 value, ps2::u32x4 replacement, unsigned dest);

static bool check_vector_calls() {
    const ps2::u32x4 input{0x00000001u, 0x80000001u, 0x3f800000u, 0xc0000000u};
    const ps2::u32x4 fill{0x11223344u, 0x55667788u, 0x99aabbccu, 0xddeeff00u};
    constexpr std::uint32_t expected[4]{0u, 0x80000000u, 0x3f800000u, 0xc0000000u};
    for (unsigned dest = 0; dest < 16; ++dest) {
        const auto result = ps2wii_vector_round_trip(input, fill, dest);
        for (unsigned lane = 0; lane < 4; ++lane) {
            const auto word = (dest & (8u >> lane)) ? expected[lane] : fill[lane];
            if (result[lane] != word) return false;
        }
    }
    return true;
}

extern "C" {
std::uint32_t ps2wii_runner_boot_stage = 0;
char ps2wii_runner_boot_stage_name[64]{};
char ps2wii_runner_elf_load_error[128]{};
}
#endif

void register_generated_code();
void register_generated_vu();
#if defined(PS2WII_STRICT_AOT)
bool register_generated_iop();
bool register_generated_iop_modules();
#endif

namespace {

constexpr const char *kAppDir = "/apps/ps2wii/";
constexpr std::size_t kEmulationStackBytes = 2u << 20;
constexpr u8 kMainThreadPriority = 64;
constexpr u8 kEmulationThreadPriority = kMainThreadPriority;

GXRModeObj *g_video_mode = nullptr;
void *g_xfb[2]{};
unsigned g_front_xfb = 0;
std::atomic<bool> g_game_done{false};
std::atomic<bool> g_boot_complete{false};
#if defined(PS2WII_BOOT_DIAGNOSTICS)
std::atomic<bool> g_guest_thread_release{false};
std::atomic<std::uint32_t> g_trace_sync_request{0};
std::atomic<std::uint32_t> g_trace_sync_complete{0};
#endif
int g_game_result = 1;
bool g_input_initialized = false;
ps2wii::input::Controls g_controls;
bool g_controls_loaded = false;
#if defined(PS2WII_BOOT_DIAGNOSTICS)
std::atomic<unsigned> g_input_seen{};
std::atomic_flag g_trace_lock = ATOMIC_FLAG_INIT;
#endif
std::atomic<const char *> g_trace_latest{nullptr};
std::atomic<std::uint32_t> g_trace_sequence{0};
std::uint32_t g_trace_sequence_flushed = 0;
#if defined(PS2WII_BOOT_DIAGNOSTICS)
ps2wii::TraceHistory<> g_trace;
ps2wii::ButtonProbe g_button_probe;
ps2wii::TraceHistory<16, 1> g_button_trace;
bool g_vector_check_passed = false;
std::atomic<std::uint32_t> g_native_unit_enters{0};
#endif
std::atomic<std::uint32_t> g_guest_progress_sequence{0};
std::atomic<std::uint32_t> g_guest_frame{0};
std::atomic<std::uint32_t> g_guest_pc{0};
std::atomic<std::uint32_t> g_guest_heartbeat{0};
std::string g_root;
std::string g_game_elf;
std::string g_game_iso;
std::string g_guest_boot_arg;
std::uint32_t g_game_entry{};

void trace_stage(const char *stage);
void flush_trace_file();

void print_error(const char *message) {
    char trace_message[96]{};
    std::snprintf(trace_message, sizeof trace_message, "fatal_error: %.78s", message ? message : "(null)");
    trace_stage(trace_message);
    flush_trace_file();
    std::printf("\nPS2Wii: %s\n\n", message);
    std::printf("Expected files in sd:/apps/ps2wii/ or usb:/apps/ps2wii/:\n");
    std::printf("  game.elf  game.iso  boot.txt\n");
    std::printf("\nPress HOME to return to the Wii Menu.\n");
    const bool input_available = g_input_initialized || WPAD_Init() == WPAD_ERR_NONE;
    for (;;) {
        if (input_available) {
            WPAD_ScanPads();
            if (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) SYS_ResetSystem(SYS_RETURNTOMENU, 0, 0);
        }
        VIDEO_WaitVSync();
    }
}

bool file_exists(const std::string &path) {
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (!file) return false;
    std::fclose(file);
    return true;
}

void *reserve_arena1_stack(std::size_t bytes) {
    constexpr std::uintptr_t kStackAlignment = 32;
    const std::uintptr_t arena_lo = reinterpret_cast<std::uintptr_t>(SYS_GetArena1Lo());
    const std::uintptr_t arena_hi = reinterpret_cast<std::uintptr_t>(SYS_GetArena1Hi()) & ~(kStackAlignment - 1);
    if (bytes > arena_hi) return nullptr;
    const std::uintptr_t stack_base = (arena_hi - bytes) & ~(kStackAlignment - 1);
    if (stack_base < arena_lo || arena_hi - stack_base < bytes) return nullptr;
    SYS_SetArena1Hi(reinterpret_cast<void *>(stack_base));
    return reinterpret_cast<void *>(stack_base);
}

void *reserve_emulation_stack(std::size_t bytes) {
    constexpr std::uintptr_t kStackAlignment = 32;
    const std::uintptr_t arena2_lo = reinterpret_cast<std::uintptr_t>(SYS_GetArena2Lo());
    const std::uintptr_t arena2_hi = reinterpret_cast<std::uintptr_t>(SYS_GetArena2Hi()) & ~(kStackAlignment - 1);
    if (arena2_lo && arena2_hi >= arena2_lo && bytes <= arena2_hi - arena2_lo) {
        const std::uintptr_t stack_base = (arena2_hi - bytes) & ~(kStackAlignment - 1);
        if (stack_base >= arena2_lo && arena2_hi - stack_base >= bytes) {
            SYS_SetArena2Hi(reinterpret_cast<void *>(stack_base));
            return reinterpret_cast<void *>(stack_base);
        }
    }
    return reserve_arena1_stack(bytes);
}

void trace_stage(const char *stage) {
#if defined(PS2WII_BOOT_DIAGNOSTICS)
    // Keep the event trace in RAM while guest threads may access the same FAT volume.
    while (g_trace_lock.test_and_set(std::memory_order_acquire)) LWP_YieldThread();
    ++ps2wii_runner_boot_stage;
    std::snprintf(ps2wii_runner_boot_stage_name, sizeof ps2wii_runner_boot_stage_name, "%s", stage);
    if (!g_boot_complete.load(std::memory_order_relaxed)) std::printf("[PS2Wii stage] %s\n", stage);
    if (std::strncmp(stage, "button_pulse ", 13) == 0) g_button_trace.append(stage);
    else g_trace.append(stage);
    g_trace_lock.clear(std::memory_order_release);
#else
    (void)stage;
#endif
}

void flush_trace_file() {
#if defined(PS2WII_BOOT_DIAGNOSTICS)
    // Hold the trace lock while writing a consistent ring snapshot.
    while (g_trace_lock.test_and_set(std::memory_order_acquire)) LWP_YieldThread();
    if (g_trace.empty()) {
        g_trace_lock.clear(std::memory_order_release);
        return;
    }
    // Keep the previous complete checkpoint if the probe closes mid-write.
    // Retry the same slot after any detected error.
    static unsigned generation = 1;
    char path[256]{};
    std::snprintf(path, sizeof path, "%sruntrace.%s", g_root.empty() ? "sd:/apps/ps2wii/" : g_root.c_str(),
                  generation & 1u ? "log" : "bak");
    std::FILE *file = std::fopen(path, "wb");
    if (!file) {
        g_trace_lock.clear(std::memory_order_release);
        std::printf("PS2Wii: could not write the diagnostic run trace.\n");
        return;
    }
    std::fprintf(file, "checkpoint_begin %u\n", generation);
    if (g_vector_check_passed) std::fprintf(file, "vector_call_masks_passed\n");
    std::fprintf(file, "input_profile_v1 loaded=%u primary=%u aim=%u trigger=%u board=%u seen=%02X\n",
        static_cast<unsigned>(g_controls_loaded), static_cast<unsigned>(g_controls.primary),
        static_cast<unsigned>(g_controls.aim), g_controls.trigger, static_cast<unsigned>(g_controls.board),
        g_input_seen.load(std::memory_order_relaxed));
    g_button_trace.visit([file](const char *line) { std::fprintf(file, "%s\n", line); });
    g_trace.visit([file](const char *line) { std::fprintf(file, "%s\n", line); });
#if defined(PS2WII_CODE_OVERLAYS)
    ps2wii::write_overlay_profile(file);
#endif
    if (!std::ferror(file)) std::fprintf(file, "checkpoint_end %u\n", generation);
    const bool written = !std::ferror(file);
    if (std::fclose(file) == 0 && written) ++generation;
    g_trace_lock.clear(std::memory_order_release);
#endif
}

#if defined(PS2WII_BOOT_DIAGNOSTICS)
void request_trace_sync() {
    const std::uint32_t request = g_trace_sync_request.fetch_add(1, std::memory_order_acq_rel) + 1;
    while (g_trace_sync_complete.load(std::memory_order_acquire) < request) LWP_YieldThread();
}
#endif

void record_uncompiled_vu(const std::string &name, const std::uint8_t *code, std::size_t size) {
    const bool valid_name = name.size() == 25 && name[16] == '_' && name.compare(21, 4, ".bin") == 0 &&
                            name.find_first_not_of("0123456789ABCDEFabcdef_.") == std::string::npos;
    const char *unit_dir = size == 4096 ? "vu0-recordings/" : size == 16384 ? "vu1-recordings/" : nullptr;
    if (g_root.empty() || !valid_name || name.find("..") != std::string::npos || !unit_dir) {
        std::printf("PS2Wii: rejected invalid VU recording name.\n");
        return;
    }
    const std::string recordings_root = g_root + "vu-recordings/";
    mkdir(recordings_root.c_str(), 0777);
    const std::string directory = recordings_root + unit_dir;
    mkdir(directory.c_str(), 0777);
    const std::string path = directory + name;
    if (std::FILE *existing = std::fopen(path.c_str(), "rb")) {
        std::fseek(existing, 0, SEEK_END);
        const long existing_size = std::ftell(existing);
        std::fclose(existing);
        if (existing_size == static_cast<long>(size)) return;
        if (std::remove(path.c_str()) != 0) {
            std::printf("PS2Wii: could not replace incomplete VU recording %s.\n", name.c_str());
            return;
        }
    }
    std::FILE *file = std::fopen(path.c_str(), "wb");
    if (!file) {
        std::printf("PS2Wii: could not save VU recording %s.\n", name.c_str());
        return;
    }
    const std::size_t written = std::fwrite(code, 1, size, file);
    const int close_result = std::fclose(file);
    if (written != size || close_result != 0) {
        std::remove(path.c_str());
        std::printf("PS2Wii: incomplete VU recording %s (%u/%u bytes).\n", name.c_str(), static_cast<unsigned>(written), static_cast<unsigned>(size));
    }
}

void record_uncompiled_iop(std::uint32_t pc, const std::uint8_t *ram, std::size_t size) {
    constexpr std::size_t kIopRamBytes = 2u << 20;
    if (g_root.empty() || !ram || size != kIopRamBytes) {
        std::printf("PS2Wii: rejected invalid IOP snapshot.\n");
        return;
    }
    std::uint64_t hash = 14695981039346656037ull;
    for (std::size_t i = 0; i < size; ++i) {
        hash ^= ram[i];
        hash *= 1099511628211ull;
    }
    char name[48]{};
    std::snprintf(name, sizeof name, "iop-%08X-%016llX.bin", pc, static_cast<unsigned long long>(hash));
    const std::string directory = g_root + "iop-recordings/";
    mkdir(directory.c_str(), 0777);
    const std::string path = directory + name;
    if (std::FILE *existing = std::fopen(path.c_str(), "rb")) {
        std::fseek(existing, 0, SEEK_END);
        const long existing_size = std::ftell(existing);
        std::fclose(existing);
        if (existing_size == static_cast<long>(20 + size)) return;
        std::printf("PS2Wii: found incomplete IOP snapshot %s; leaving it untouched.\n", name);
        return;
    }
    const std::string temporary_path = path + ".tmp";
    std::FILE *file = std::fopen(temporary_path.c_str(), "wb");
    if (!file) {
        std::printf("PS2Wii: could not create IOP snapshot %s.\n", name);
        return;
    }
    std::uint8_t header[20] = {'P', 'S', '2', 'W', 'I', 'O', 'P', '1'};
    const auto put_le32 = [&](std::size_t at, std::uint32_t value) {
        header[at] = static_cast<std::uint8_t>(value);
        header[at + 1] = static_cast<std::uint8_t>(value >> 8);
        header[at + 2] = static_cast<std::uint8_t>(value >> 16);
        header[at + 3] = static_cast<std::uint8_t>(value >> 24);
    };
    put_le32(8, 1);
    put_le32(12, pc);
    put_le32(16, static_cast<std::uint32_t>(size));
    const std::size_t header_written = std::fwrite(header, 1, sizeof header, file);
    const std::size_t ram_written = std::fwrite(ram, 1, size, file);
    const int flush_result = std::fflush(file);
    const int close_result = std::fclose(file);
    if (header_written != sizeof header || ram_written != size || flush_result != 0 || close_result != 0 || std::rename(temporary_path.c_str(), path.c_str()) != 0) {
        std::remove(temporary_path.c_str());
        std::printf("PS2Wii: failed to finish IOP snapshot %s.\n", name);
        return;
    }
    std::printf("PS2Wii: saved IOP snapshot %s for PC %08X.\n", name, pc);
}

void queue_trace_stage(const char *stage) {
#if defined(PS2WII_BOOT_DIAGNOSTICS)
    // Diagnostic messages can point into a temporary thread report. Copy now.
    trace_stage(stage);
#else
    g_trace_latest.store(stage, std::memory_order_relaxed);
    g_trace_sequence.fetch_add(1, std::memory_order_release);
#endif
}

void flush_queued_trace_stages() {
    const std::uint32_t sequence = g_trace_sequence.load(std::memory_order_acquire);
    if (sequence == g_trace_sequence_flushed) return;
    if (const char *stage = g_trace_latest.load(std::memory_order_relaxed)) trace_stage(stage);
    g_trace_sequence_flushed = sequence;
}

#if defined(PS2WII_BOOT_DIAGNOSTICS)
void service_trace_sync_request() {
    const std::uint32_t request = g_trace_sync_request.load(std::memory_order_acquire);
    if (request == g_trace_sync_complete.load(std::memory_order_relaxed)) return;
    flush_queued_trace_stages();
    flush_trace_file();
    g_trace_sync_complete.store(request, std::memory_order_release);
}
#endif

std::string read_boot_argument(const std::string &path) {
    std::FILE *file = std::fopen(path.c_str(), "rb");
    if (!file) return {};
    char line[256]{};
    const char *read = std::fgets(line, sizeof line, file);
    std::fclose(file);
    if (!read) return {};
    std::string value(line);
    while (!value.empty() && (value.back() == '\r' || value.back() == '\n' || value.back() == ' ' || value.back() == '\t')) value.pop_back();
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.erase(value.begin());
    if (value.empty()) return {};
    if (value.find(':') == std::string::npos) return "cdrom0:\\" + value;
    return value;
}

void init_video() {
    VIDEO_Init();
    g_video_mode = VIDEO_GetPreferredMode(nullptr);
    if (!g_video_mode) print_error("No Wii video mode is available.");
    g_xfb[0] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(g_video_mode));
    g_xfb[1] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(g_video_mode));
    if (!g_xfb[0] || !g_xfb[1]) print_error("Could not allocate video frame buffers.");

    VIDEO_Configure(g_video_mode);
    VIDEO_SetNextFramebuffer(g_xfb[0]);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (g_video_mode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
    g_front_xfb = 0;
    console_init(g_xfb[0], 16, 16, g_video_mode->fbWidth - 32, g_video_mode->xfbHeight - 32, g_video_mode->fbWidth * 2);
}

struct Yuv {
    std::uint8_t y, u, v;
};

std::uint8_t clamp_byte(int value) {
    return static_cast<std::uint8_t>(std::clamp(value, 0, 255));
}

Yuv to_yuv(std::uint32_t rgba) {
    const int r = static_cast<int>(rgba & 0xFFu);
    const int g = static_cast<int>((rgba >> 8) & 0xFFu);
    const int b = static_cast<int>((rgba >> 16) & 0xFFu);
    const int y = (77 * r + 150 * g + 29 * b + 128) >> 8;
    return {clamp_byte(16 + ((219 * y + 127) / 255)),
            clamp_byte(128 + ((224 * (-43 * r - 85 * g + 128 * b) + 32768) / (256 * 255))),
            clamp_byte(128 + ((224 * (128 * r - 107 * g - 21 * b) + 32768) / (256 * 255)))};
}

void put_pixel_pair(std::uint8_t *out, std::uint32_t left, std::uint32_t right) {
    const Yuv a = to_yuv(left), b = to_yuv(right);
    out[0] = a.y;
    out[1] = static_cast<std::uint8_t>((static_cast<unsigned>(a.u) + b.u) / 2);
    out[2] = b.y;
    out[3] = static_cast<std::uint8_t>((static_cast<unsigned>(a.v) + b.v) / 2);
}

#if defined(PS2WII_BOOT_DIAGNOSTICS)
// Preserve the first nonuniform picture. A fade can start with only a few
// pixels, so allow bounded follow-up samples when requested on the test card.
void record_picture(const std::uint32_t *rgba, std::uint32_t width, std::uint32_t height,
                    std::uint32_t copy) {
    static bool captured = false;
    static unsigned spacing = 0, remaining = 0, last = 0;
    if (!copy || copy > 999999 || width > 2048 || height > 2048 || g_root.empty()) return;
    if (captured && (!remaining || copy - last < spacing)) return;
    const auto count = static_cast<std::size_t>(width) * height;
    const auto first = rgba[0] & 0xFFFFFFu;
    if (std::all_of(rgba, rgba + count, [first](std::uint32_t c) { return (c & 0xFFFFFFu) == first; })) return;
    char name[16] = "first.bmp";
    if (!captured) {
        if (auto *config = std::fopen((g_root + "pictures.bin").c_str(), "rb")) {
            const int interval = std::fgetc(config);
            if (interval > 0 && std::fgetc(config) == EOF && !std::ferror(config)) {
                spacing = static_cast<unsigned>(interval);
                remaining = 16;
            }
            std::fclose(config);
        }
    } else {
        std::snprintf(name, sizeof name, "fr%06u.bmp", copy);
        --remaining;
    }
    captured = true;
    last = copy;
    const auto stride = (3u * width + 3u) & ~3u;
    std::uint8_t header[54] = {'B', 'M'};
    const auto put = [&](unsigned offset, std::uint32_t word) {
        for (unsigned i = 0; i < 4; ++i) header[offset + i] = static_cast<std::uint8_t>(word >> (8 * i));
    };
    put(2, 54 + stride * height);
    put(10, 54);
    put(14, 40);
    put(18, width);
    put(22, height);
    put(26, 1u | (24u << 16));
    put(34, stride * height);
    std::FILE *file = std::fopen((g_root + name).c_str(), "wb");
    if (!file) {
        trace_stage("picture_capture_open_failed");
        return;
    }
    bool ok = std::fwrite(header, 1, sizeof header, file) == sizeof header;
    std::vector<std::uint8_t> row(stride);
    for (std::uint32_t y = height; ok && y > 0; --y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const auto c = rgba[(y - 1) * width + x];
            row[3*x] = static_cast<std::uint8_t>(c >> 16);
            row[3*x+1] = static_cast<std::uint8_t>(c >> 8);
            row[3*x+2] = static_cast<std::uint8_t>(c);
        }
        ok = std::fwrite(row.data(), 1, stride, file) == stride;
    }
    const int closed = std::fclose(file);
    trace_stage(ok && !closed ? "picture_nonuniform_saved" : "picture_capture_write_failed");
}
#endif

bool present_frame(const std::uint32_t *rgba, std::uint32_t width, std::uint32_t height) {
    if (!rgba || !width || !height || !g_video_mode) return false;
    const std::uint32_t sw = g_video_mode->fbWidth & ~1u;
    const std::uint32_t sh = g_video_mode->xfbHeight;
    const std::uint32_t fit_w = static_cast<std::uint32_t>(std::min<std::uint64_t>(sw, static_cast<std::uint64_t>(sh) * width / height)) & ~1u;
    const std::uint32_t fit_h = static_cast<std::uint32_t>(std::min<std::uint64_t>(sh, static_cast<std::uint64_t>(sw) * height / width));
    if (!fit_w || !fit_h) return false;

    const std::uint32_t x0 = ((sw - fit_w) / 2) & ~1u;
    const std::uint32_t y0 = (sh - fit_h) / 2;
    const std::size_t stride = static_cast<std::size_t>(sw) * 2;
    const std::size_t bytes = stride * sh;
    auto *out = static_cast<std::uint8_t *>(g_xfb[g_front_xfb ^ 1u]);
    for (std::uint32_t y = 0; y < sh; ++y) {
        std::uint8_t *row = out + static_cast<std::size_t>(y) * stride;
        for (std::uint32_t x = 0; x < sw; x += 2) {
            if (y < y0 || y >= y0 + fit_h || x < x0 || x + 1 >= x0 + fit_w) {
                row[2 * x + 0] = 16; row[2 * x + 1] = 128;
                row[2 * x + 2] = 16; row[2 * x + 3] = 128;
                continue;
            }
            const std::uint32_t sy = static_cast<std::uint32_t>((static_cast<std::uint64_t>(y - y0) * height) / fit_h);
            const std::uint32_t sx0 = static_cast<std::uint32_t>((static_cast<std::uint64_t>(x - x0) * width) / fit_w);
            const std::uint32_t sx1 = static_cast<std::uint32_t>((static_cast<std::uint64_t>(x + 1 - x0) * width) / fit_w);
            const std::uint32_t c0 = rgba[static_cast<std::size_t>(std::min(sy, height - 1)) * width + std::min(sx0, width - 1)];
            const std::uint32_t c1 = rgba[static_cast<std::size_t>(std::min(sy, height - 1)) * width + std::min(sx1, width - 1)];
            put_pixel_pair(row + 2 * x, c0, c1);
        }
    }
    DCFlushRange(out, bytes);
    VIDEO_SetNextFramebuffer(out);
    VIDEO_Flush();
    g_front_xfb ^= 1u;
    return true;
}

std::uint16_t ps2_buttons(const ps2wii::input::ControllerState &state) {
    using namespace ps2wii::input;
    std::uint16_t out = 0;
    const auto map = [&](Button source, unsigned target) { if (state.buttons & source) out |= static_cast<std::uint16_t>(1u << target); };
    map(Select, 0); map(L3, 1); map(R3, 2); map(Start, 3);
    map(DpadUp, 4); map(DpadRight, 5); map(DpadDown, 6); map(DpadLeft, 7);
    map(L2, 8); map(R2, 9); map(L1, 10); map(R1, 11);
    map(Triangle, 12); map(Circle, 13); map(Cross, 14); map(Square, 15);
    return out;
}

std::uint8_t ps2_axis(float value) {
    value = std::clamp(value, -1.0f, 1.0f);
    if (value > -0.12f && value < 0.12f) value = 0.0f;
    return static_cast<std::uint8_t>(std::clamp(static_cast<int>(128.0f + value * 127.0f), 0, 255));
}

std::uint8_t ps2_pressure(float value) {
    return static_cast<std::uint8_t>(std::clamp(static_cast<int>(value * 255.0f), 0, 255));
}

void load_controls() {
#if defined(PS2WII_BOOT_DIAGNOSTICS)
    if (auto *request = std::fopen((g_root + "buttons.bin").c_str(), "rb")) {
        std::uint8_t bytes[5 + 8 * 6 + 255 + 1]{};
        const auto n = std::fread(bytes, 1, sizeof bytes, request);
        const bool read_ok = std::feof(request) && !std::ferror(request);
        std::fclose(request);
        if (!read_ok || !g_button_probe.decode(bytes, n, g_guest_boot_arg))
            print_error("Invalid button probe or wrong boot argument.");
    } else if (errno != ENOENT) print_error("Could not open buttons.bin.");
#endif
    std::FILE *file = std::fopen((g_root + "controls.bin").c_str(), "rb");
    if (!file) {
        if (errno != ENOENT) print_error("Could not open controls.bin.");
        return;
    }
    std::uint8_t data[34 + 255 + 1]{};
    const auto size = std::fread(data, 1, sizeof data, file);
    const bool ok = !std::ferror(file) && std::feof(file);
    std::fclose(file);
    if (!ok || !ps2wii::input::decode_controls(data, size, g_guest_boot_arg, g_controls))
        print_error("Invalid controls.bin or wrong boot argument for this title.");
    g_controls_loaded = true;
}

void send_pad(const ps2wii::input::ControllerState &pad, int port) {
    ps2::set_pad_connected(port, pad.connected);
    ps2::set_pad_buttons(ps2_buttons(pad), port);
    ps2::set_pad_axis(0, ps2_axis(pad.right_x), port);
    ps2::set_pad_axis(1, ps2_axis(-pad.right_y), port);
    ps2::set_pad_axis(2, ps2_axis(pad.left_x), port);
    ps2::set_pad_axis(3, ps2_axis(-pad.left_y), port);
    ps2::set_pad_pressure(8, ps2_pressure(pad.l2_analog), port);
    ps2::set_pad_pressure(9, ps2_pressure(pad.r2_analog), port);
}

void poll_inputs(std::uint32_t copies) {
    using namespace ps2wii::input;
    ps2wii::input::poll();
    const auto &wiimote = ps2wii::input::remote(0);
    const auto &cube = gamecube(0);
    const auto &board = balance_board();
    const bool first_remote = primary_is_remote(g_controls, wiimote);
    auto primary = first_remote ? wiimote : cube;
#if defined(PS2WII_BOOT_DIAGNOSTICS)
    const auto frame = g_guest_frame.load(std::memory_order_relaxed);
    const auto pulse = g_button_probe.buttons(frame);
    primary.buttons |= pulse;
    if (pulse & L2) primary.l2_analog = 1.0f;
    if (pulse & R2) primary.r2_analog = 1.0f;
#endif
    const auto mapped = map_primary(g_controls, primary, first_remote, board);
    send_pad(mapped, 0);
    send_pad(first_remote ? cube : wiimote, 1);
#if defined(PS2WII_BOOT_DIAGNOSTICS)
    static std::uint32_t previous_pulse = 0;
    if (pulse != previous_pulse) {
        char line[128];
        std::snprintf(line, sizeof line, "button_pulse frame=%u copy=%u mask=%04X connected=%u pad=%04X",
                      frame, copies, pulse, unsigned(mapped.connected), unsigned(ps2_buttons(mapped)));
        trace_stage(line);
        previous_pulse = pulse;
    }
    const unsigned seen = (wiimote.connected ? 1u : 0u) | (cube.connected ? 2u : 0u) |
        (wiimote.ir_valid ? 4u : 0u) | (wiimote.motion_plus_valid ? 8u : 0u) |
        (board.connected ? 16u : 0u) | (wiimote.zapper_trigger ? 32u : 0u);
    if (seen & ~g_input_seen.load(std::memory_order_relaxed)) g_input_seen.fetch_or(seen, std::memory_order_relaxed);
#endif
}

void *run_game(void *) {
    LWP_SetThreadPriority(LWP_GetSelf(), kEmulationThreadPriority);
#if defined(PS2WII_BOOT_DIAGNOSTICS)
    // Persist the thread-creation checkpoint before guest boot can read the ISO from FAT.
    while (!g_guest_thread_release.load(std::memory_order_acquire)) LWP_YieldThread();
#endif
    trace_stage("game_thread_entry");
    std::vector<std::string> args;
    trace_stage("game_thread_args_created");
    if (!g_guest_boot_arg.empty()) args.push_back(g_guest_boot_arg);
    trace_stage("game_thread_args_ready");
    trace_stage("ps2_boot_begin");
#if defined(PS2WII_BOOT_DIAGNOSTICS)
    request_trace_sync();
#endif
    ps2::boot(g_game_entry, args);
#if defined(PS2WII_BOOT_DIAGNOSTICS)
    trace_stage("ps2_boot_returned");
    request_trace_sync();
#endif
    g_boot_complete.store(true, std::memory_order_release);
    trace_stage("ps2_run_begin");
    flush_trace_file();
    g_game_result = ps2::run();
    if (!ps2::halt_reason().empty()) {
        char stage[256];
        std::snprintf(stage, sizeof stage, "guest_stop %.240s", ps2::halt_reason().c_str());
        trace_stage(stage);
        std::printf("PS2Wii: %s\n", ps2::halt_reason().c_str());
        // run() also returns zero after an unsupported EE, IOP or VU path.
        if (ps2::halt_reason() != "Exit" && !g_game_result) g_game_result = 1;
    }
    trace_stage("ps2_run_returned");
    g_game_done.store(true, std::memory_order_release);
    ps2::wake_render_thread();
    return nullptr;
}

} // namespace

extern "C" void ps2wii_trace_stage(const char *stage) {
    queue_trace_stage(stage);
}

#if defined(PS2WII_BOOT_DIAGNOSTICS)
// The host can request up to four private EE snapshots. Both the control file
// and the snapshot metadata use the Wii's native big-endian word order.
extern "C" std::FILE *ps2wii_open_snapshot(std::uint32_t frame) {
    static std::uint32_t frames[4]{};
    static bool checked = false;
    if (g_root.empty() || !frame || frame > 999999) return nullptr;
    if (!checked) {
        checked = true;
        if (auto *file = std::fopen((g_root + "eeframes.bin").c_str(), "rb")) {
            const bool valid = std::fread(frames, 1, sizeof frames, file) == sizeof frames &&
                               std::fgetc(file) == EOF && !std::ferror(file);
            std::fclose(file);
            if (!valid) {
                std::memset(frames, 0, sizeof frames);
                queue_trace_stage("ee_snapshot_invalid_config");
            }
        }
    }
    for (auto &requested : frames) {
        if (frame != requested) continue;
        requested = 0;
        char name[16];
        std::snprintf(name, sizeof name, "ee%06u.bin", frame);
        auto *out = std::fopen((g_root + name).c_str(), "wb");
        if (!out) queue_trace_stage("ee_snapshot_open_failed");
        return out;
    }
    return nullptr;
}

extern "C" void ps2wii_trace_sync(const char *stage) {
    trace_stage(stage);
    flush_trace_file();
}

extern "C" void ps2wii_generated_unit_enter(std::uint32_t unit_base) {
    g_native_unit_enters.fetch_add(1, std::memory_order_relaxed);
    static std::atomic_flag first_unit = ATOMIC_FLAG_INIT;
    if (first_unit.test_and_set(std::memory_order_acq_rel)) return;
    static char stage[64]{};
    std::snprintf(stage, sizeof stage, "native_unit_entered_%08X", unit_base);
    trace_stage(stage);
    flush_trace_file();
}
#endif

extern "C" void ps2wii_guest_progress(std::uint32_t frame, std::uint32_t pc, std::uint32_t heartbeat) {
    g_guest_progress_sequence.fetch_add(1, std::memory_order_acq_rel);
    g_guest_frame.store(frame, std::memory_order_relaxed);
    g_guest_pc.store(pc, std::memory_order_relaxed);
    g_guest_heartbeat.store(heartbeat, std::memory_order_relaxed);
    g_guest_progress_sequence.fetch_add(1, std::memory_order_release);
}

int main(int, char **) {
    fatInitDefault();
    fatMountSimple("sd", &__io_wiisd);
    trace_stage("sd_mount_returned");
#if defined(PS2WII_BOOT_DIAGNOSTICS)
    // Persist the earliest runner checkpoint so a failed later boot still shows
    // whether Dolphin launched the DOL and mounted its virtual SD card.
    flush_trace_file();
#endif
    fatMountSimple("usb", &__io_usbstorage);
    trace_stage("usb_mount_returned");
    init_video();
    std::printf("PS2Wii static runtime\nMounting SD/USB and loading the conversion...\n");
    if (!ps2::initialize_memory()) print_error("Could not allocate PS2 main RAM from Wii MEM2.");
    trace_stage("ee_memory_initialized");

    const std::string candidates[] = {std::string("sd:") + kAppDir, std::string("usb:") + kAppDir};
    for (const std::string &root : candidates) {
        const std::string elf = root + "game.elf", iso = root + "game.iso";
        if (file_exists(elf) && file_exists(iso)) {
            g_root = root;
            g_game_elf = elf;
            g_game_iso = iso;
            break;
        }
    }
    trace_stage("payload_scan_complete");
    if (g_game_elf.empty()) print_error("The required game.elf and game.iso files were not found.");
#if defined(PS2WII_CODE_OVERLAYS)
    std::string overlay_error;
    if (!ps2wii::initialize_overlay_runtime(g_root, overlay_error)) {
        const std::string message = "Could not initialize native PPC code overlays: " + overlay_error;
        print_error(message.c_str());
    }
    trace_stage("native_overlays_ready");
#endif

    g_guest_boot_arg = read_boot_argument(g_root + "boot.txt");
    trace_stage("boot_argument_ready");
    ps2::g_options.disc_path = g_game_iso;
    ps2::g_options.pal = false;
    // Snapshot the display registers in order with the game's graphics commands.
    ps2::g_options.on_vblank = ps2::post_present;
    ps2::g_options.sync_pictures = true;
#if defined(PS2WII_STRICT_AOT)
    ps2::g_options.on_vu_program = record_uncompiled_vu;
    ps2::g_options.on_iop_code = record_uncompiled_iop;
#endif

    load_controls();
    if (!ps2wii::input::initialize(ps2wii::input::input_config(g_controls))) print_error("libogc could not initialize Wii input.");
    g_input_initialized = true;
    trace_stage("input_initialized");

#if defined(PS2WII_BOOT_DIAGNOSTICS)
    if (!check_vector_calls()) print_error("PowerPC vector argument or return check failed.");
    g_vector_check_passed = true;
    trace_stage("vector_check_complete");
#endif
    ps2::read_switches();
    ps2::init_graphics();
    trace_stage("graphics_initialized");
    register_generated_code();
    trace_stage("generated_code_registered");
    register_generated_vu();
    trace_stage("generated_vu_registered");
#if defined(PS2WII_STRICT_AOT)
    if (!register_generated_iop()) print_error("The generated native IOP instruction table is invalid.");
    trace_stage("generated_iop_registered");
    if (!register_generated_iop_modules()) print_error("The generated native IOP placement profile is invalid.");
    trace_stage("generated_iop_modules_registered");
#endif
    trace_stage("elf_load_begin");
    std::string elf_load_error;
    if (!ps2::load_elf(g_game_elf, g_game_entry, &elf_load_error)) {
        trace_stage("elf_load_failed");
#if defined(PS2WII_BOOT_DIAGNOSTICS)
        std::snprintf(ps2wii_runner_elf_load_error, sizeof ps2wii_runner_elf_load_error, "%s", elf_load_error.c_str());
#endif
        std::string message = "The staged PS2 game.elf could not be loaded";
        if (!elf_load_error.empty()) message += ": " + elf_load_error;
        message += ".";
        print_error(message.c_str());
    }
    trace_stage("elf_load_succeeded");
    // Persist a pre-run checkpoint while no guest thread can touch the SD/USB FAT volume.
    flush_trace_file();
    trace_stage("render_thread_start_begin");
    flush_trace_file();
    ps2::start_render_thread();
    trace_stage("render_thread_start_returned");
    flush_trace_file();

    trace_stage("main_thread_priority_begin");
    LWP_SetThreadPriority(LWP_GetSelf(), kMainThreadPriority);
    trace_stage("main_thread_priority_set");
    // pthread-created workers do not enable libogc's same-priority time slicing by default.
    // Keep the guest worker at the main-loop priority so guest dispatch cannot starve video or input.
    trace_stage("timeslice_configure_begin");
    SYS_SetTimeslice(1);
    trace_stage("timeslice_configure_done");
    flush_trace_file();
    void *emulation_stack = reserve_emulation_stack(kEmulationStackBytes);
    if (!emulation_stack) {
        trace_stage("game_thread_stack_reservation_failed");
        print_error("Could not reserve a 2 MiB guest thread stack in Wii MEM2 or MEM1.");
    }
    trace_stage("game_thread_stack_reserved");
    pthread_attr_t emulation_attr{};
    if (pthread_attr_init(&emulation_attr) != 0) print_error("Could not initialize guest thread attributes.");
    const int stack_result = pthread_attr_setstack(&emulation_attr, emulation_stack, kEmulationStackBytes);
    if (stack_result != 0) {
        pthread_attr_destroy(&emulation_attr);
        char message[96]{};
        std::snprintf(message, sizeof message, "Could not set the reserved guest stack (pthread_attr_setstack=%d).", stack_result);
        print_error(message);
    }
    pthread_t emulation_thread{};
    trace_stage("game_thread_create_begin");
    const int create_result = pthread_create(&emulation_thread, &emulation_attr, run_game, nullptr);
    pthread_attr_destroy(&emulation_attr);
    if (create_result != 0) {
        char failure_stage[48]{};
        std::snprintf(failure_stage, sizeof failure_stage, "game_thread_create_failed_%d", create_result);
        trace_stage(failure_stage);
        print_error("Could not start the guest execution thread.");
    }
    trace_stage("game_thread_created");
#if defined(PS2WII_BOOT_DIAGNOSTICS)
    flush_trace_file();
    g_guest_thread_release.store(true, std::memory_order_release);
#endif

#if defined(PS2WII_BOOT_DIAGNOSTICS) && defined(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS)
    // The synthetic probe uses the runner's real guest thread and dedicated stack. Keep SD writes on the main thread.
    trace_stage("synthetic_probe_monitor_begin");
    flush_trace_file();
    const std::uint64_t probe_started = gettime();
    std::uint32_t last_probe_flush_ms = 0;
    while (!g_game_done.load(std::memory_order_acquire)) {
        LWP_YieldThread();
        service_trace_sync_request();
        const std::uint32_t elapsed_ms = ticks_to_millisecs(diff_ticks(probe_started, gettime()));
        if (elapsed_ms - last_probe_flush_ms >= 100u) {
            flush_trace_file();
            last_probe_flush_ms = elapsed_ms;
        }
        if (elapsed_ms >= 10000u) break;
    }
    if (g_game_done.load(std::memory_order_acquire)) {
        trace_stage("synthetic_probe_thread_returned");
        char dispatch_stage[64]{};
        std::snprintf(dispatch_stage, sizeof dispatch_stage, "native_unit_entries=%u",
                      static_cast<unsigned>(g_native_unit_enters.load(std::memory_order_relaxed)));
        trace_stage(dispatch_stage);
        char probe_counter_stage[96]{};
        std::snprintf(probe_counter_stage, sizeof probe_counter_stage, "guest_counter_%08X=%08X",
                      static_cast<unsigned>(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS),
                      ps2::ld32(static_cast<std::uint32_t>(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS)));
        trace_stage(probe_counter_stage);
        pthread_join(emulation_thread, nullptr);
        trace_stage("synthetic_probe_thread_joined");
    } else {
        trace_stage("synthetic_probe_timeout_10000ms");
    }
    flush_trace_file();
    SYS_ResetSystem(SYS_RETURNTOMENU, 0, 0);
    for (;;) VIDEO_WaitVSync();
#endif

    trace_stage("main_loop_begin");
    bool first_loop = true;
    bool first_game_render = true;
    std::uint32_t progress_sample = 0;
    std::uint32_t guest_frame = 0, guest_pc = 0, guest_heartbeat = 0;
    std::uint32_t last_guest_frame = UINT32_MAX, last_guest_pc = UINT32_MAX, last_guest_heartbeat = UINT32_MAX;
    std::uint32_t rendered_frames = 0, last_logged_rendered_frames = UINT32_MAX, stalled_samples = 0;
#if defined(PS2WII_BOOT_DIAGNOSTICS) && defined(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS)
    std::uint32_t diagnostic_trace_frames = 0;
#endif
#if defined(PS2WII_BOOT_DIAGNOSTICS)
    const std::uint64_t guest_monitor_started = gettime();
    std::uint32_t last_guest_monitor_ms = 0;
#endif

    const auto copy = [&](const std::uint32_t *pixels, std::uint32_t width, std::uint32_t height) {
        if (!present_frame(pixels, width, height)) return;
        ++rendered_frames;
#if defined(PS2WII_BOOT_DIAGNOSTICS)
        if (rendered_frames == 1) {
            char line[96];
            std::snprintf(line, sizeof line, "first_framebuffer_copy vblank=%u width=%u height=%u",
                          ps2::picture_frame(), width, height);
            trace_stage(line);
        }
        // A GS primitive can be a clear or land outside the active buffer.
        // Report it separately from the check for visible color variation.
        if (rendered_frames == 1 || (rendered_frames % 16u) == 0) {
            char line[128];
            std::snprintf(line, sizeof line, "display_sample copy=%u primitives=%llu rgb=%06X",
                          static_cast<unsigned>(rendered_frames),
                          static_cast<unsigned long long>(ps2::primitives_drawn()),
                          static_cast<unsigned>(pixels[0] & 0xffffffu));
            trace_stage(line);
        }
        record_picture(pixels, width, height, rendered_frames);
#endif
    };
    while (!g_game_done.load(std::memory_order_acquire)) {
        if (first_loop) trace_stage("main_loop_before_trace_flush");
        flush_queued_trace_stages();
#if defined(PS2WII_BOOT_DIAGNOSTICS)
        service_trace_sync_request();
#endif
#if defined(PS2WII_BOOT_DIAGNOSTICS) && defined(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS)
        if (++diagnostic_trace_frames % 30u == 0) flush_trace_file();
#endif
        if (first_loop) trace_stage("main_loop_input_begin");
        poll_inputs(rendered_frames);
        if (first_loop) trace_stage("main_loop_input_done");
#if defined(PS2WII_BOOT_DIAGNOSTICS) && defined(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS)
        if (first_loop) flush_trace_file();  // synthetic guest probe: capture one main-loop checkpoint
#endif
        if (first_loop) trace_stage("main_loop_buttons_down_begin");
        const u32 buttons_down = WPAD_ButtonsDown(0);
        if (first_loop) trace_stage("main_loop_buttons_down_done");
#if defined(PS2WII_BOOT_DIAGNOSTICS) && defined(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS)
        if (first_loop) {
            char stage[64]{};
            std::snprintf(stage, sizeof stage, "main_loop_buttons_down_%08X", static_cast<unsigned>(buttons_down));
            trace_stage(stage);
            flush_trace_file();
        }
#endif
        if (buttons_down & WPAD_BUTTON_HOME) {
            trace_stage("home_button_requested");
#if defined(PS2WII_BOOT_DIAGNOSTICS)
            flush_trace_file();
#endif
            SYS_ResetSystem(SYS_RETURNTOMENU, 0, 0);
        }
        if (g_boot_complete.load(std::memory_order_acquire)) {
            if (first_game_render) {
                trace_stage("main_loop_first_game_render_begin");
                flush_queued_trace_stages();
#if defined(PS2WII_BOOT_DIAGNOSTICS)
                flush_trace_file();
#endif
            }
            if (first_loop) trace_stage("main_loop_render_begin");
            const auto render_status = ps2::render_pending(false, copy, {}, 5.0);
#if defined(PS2WII_BOOT_DIAGNOSTICS)
            static bool first_present_request = true;
            if (first_present_request && render_status == ps2::Rendered::presented) {
                first_present_request = false;
                trace_stage("first_display_request_consumed");
            }
#endif
            if (first_loop) trace_stage("main_loop_render_done");
            if (first_game_render) {
                trace_stage("main_loop_first_game_render_done");
                flush_queued_trace_stages();
#if defined(PS2WII_BOOT_DIAGNOSTICS)
                flush_trace_file();
#endif
                first_game_render = false;
            }
            if (render_status == ps2::Rendered::idle) {
                if (first_loop) trace_stage("main_loop_wait_render_begin");
                ps2::wait_render_work(2);
                if (first_loop) trace_stage("main_loop_wait_render_done");
            }
        } else if (first_loop) {
            trace_stage("main_loop_waiting_for_boot");
        }
        if (first_loop) trace_stage("main_loop_vsync_begin");
#if defined(PS2WII_BOOT_DIAGNOSTICS) && defined(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS)
        if (first_loop) flush_trace_file();
#endif
#if defined(PS2WII_BOOT_DIAGNOSTICS) && defined(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS)
        if (first_loop) {
            trace_stage("synthetic_probe_yield_once");
            LWP_YieldThread();
        } else
#endif
        VIDEO_WaitVSync();
        if (++progress_sample == 120) {
            progress_sample = 0;
            std::uint32_t before = 0, after = 0;
            do {
                before = g_guest_progress_sequence.load(std::memory_order_acquire);
                if (before & 1u) continue;
                guest_frame = g_guest_frame.load(std::memory_order_relaxed);
                guest_pc = g_guest_pc.load(std::memory_order_relaxed);
                guest_heartbeat = g_guest_heartbeat.load(std::memory_order_relaxed);
                after = g_guest_progress_sequence.load(std::memory_order_acquire);
            } while ((before & 1u) || before != after);

            if (guest_frame != last_guest_frame || guest_pc != last_guest_pc ||
                guest_heartbeat != last_guest_heartbeat || rendered_frames != last_logged_rendered_frames) {
                char stage[96];
                std::snprintf(stage, sizeof stage, "guest_progress frame=%u pc=%08X dispatch=%u rendered=%u",
                              guest_frame, guest_pc, guest_heartbeat, rendered_frames);
                trace_stage(stage);
                last_guest_frame = guest_frame;
                last_guest_pc = guest_pc;
                last_guest_heartbeat = guest_heartbeat;
                last_logged_rendered_frames = rendered_frames;
                stalled_samples = 0;
            } else if (++stalled_samples == 1 || stalled_samples % 15 == 0) {
                char stage[96];
                std::snprintf(stage, sizeof stage, "guest_no_progress frame=%u pc=%08X dispatch=%u rendered=%u",
                              guest_frame, guest_pc, guest_heartbeat, rendered_frames);
                trace_stage(stage);
            }
        }
#if defined(PS2WII_BOOT_DIAGNOSTICS)
        const std::uint32_t guest_monitor_ms = ticks_to_millisecs(diff_ticks(guest_monitor_started, gettime()));
        if (guest_monitor_ms - last_guest_monitor_ms >= 1000u) {
            std::uint32_t before = 0, after = 0;
            do {
                before = g_guest_progress_sequence.load(std::memory_order_acquire);
                if (before & 1u) continue;
                guest_frame = g_guest_frame.load(std::memory_order_relaxed);
                guest_pc = g_guest_pc.load(std::memory_order_relaxed);
                guest_heartbeat = g_guest_heartbeat.load(std::memory_order_relaxed);
                after = g_guest_progress_sequence.load(std::memory_order_acquire);
            } while ((before & 1u) || before != after);
            char stage[96];
            std::snprintf(stage, sizeof stage, "guest_watch frame=%u pc=%08X dispatch=%u rendered=%u",
                          guest_frame, guest_pc, guest_heartbeat, rendered_frames);
            trace_stage(stage);
            flush_queued_trace_stages();
            flush_trace_file();
            last_guest_monitor_ms = guest_monitor_ms;
        }
#endif
        if (first_loop) {
            trace_stage("main_loop_vsync_done");
#if defined(PS2WII_BOOT_DIAGNOSTICS) && defined(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS)
            flush_trace_file();
#endif
            first_loop = false;
        }
    }

    flush_queued_trace_stages();
    pthread_join(emulation_thread, nullptr);
    trace_stage("game_thread_joined");
#if defined(PS2WII_BOOT_DIAGNOSTICS) && defined(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS)
    char counter_stage[96]{};
    std::snprintf(counter_stage, sizeof counter_stage, "guest_counter_%08X=%08X",
                  static_cast<unsigned>(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS),
                  ps2::ld32(static_cast<std::uint32_t>(PS2WII_DIAGNOSTIC_COUNTER_ADDRESS)));
    trace_stage(counter_stage);
#endif
    flush_trace_file();
    std::printf("\nPS2Wii: game stopped (%d).\nPress HOME to return to the Wii Menu.\n", g_game_result);
#if defined(PS2WII_BOOT_DIAGNOSTICS)
    SYS_ResetSystem(SYS_RETURNTOMENU, 0, 0);
#endif
    for (;;) {
        WPAD_ScanPads();
        if (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) SYS_ResetSystem(SYS_RETURNTOMENU, 0, 0);
        VIDEO_WaitVSync();
    }
}
