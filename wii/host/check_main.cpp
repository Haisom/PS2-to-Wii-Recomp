// A small headless runner for the host and ppc-be builds: the machine from the disc image to a frame limit, with frames
// and a memory dump to compare between hosts (x86 against big-endian PowerPC under qemu). Not the Wii's runner.
//
//   ps2check --disc <iso> [--frames N] [--press F:BUTTON]... [--frames-dir DIR --frame-every N] [--memcard FILE]
//            [--axis F:lx|ly|rx|ry:VALUE[:FRAMES]]... [--patches FILE] [--misses FILE] [--load-state FILE] [--save-state F:FILE] [--trace-syscalls]
//
// PS2_DUMP=<file> (the runtime's own) writes the memories when the run ends.
#include "ps2/phase.hpp"
#include "host/platform_start.hpp"
#include "host/title.hpp"

#include "ps2/disc.hpp"
#include "ps2/generated.hpp"
#include "ps2/memcard.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

void register_generated_code();
void register_generated_vu();
void register_generated_iop();

int main(int argc, char **argv) {
    std::string load_path;
    ps2::g_options.pal = false;
    ps2::g_options.exec_in_runner = true;
    // PS2_GS=soft (the default here): the software GS, the reference picture; =gpu: GX alone, drawn by wl/gxsoft; =both
    setenv("PS2_GS", "soft", 0);
    if (!ps2wii::platform_start(nullptr)) {
        std::fprintf(stderr, "ps2check: the platform layer did not start\n");
        return 1;
    }
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto next = [&]() -> const char * { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--disc") ps2::g_options.disc_path = next();
        else if (a == "--frames") ps2::g_options.max_frames = std::strtoull(next(), nullptr, 10);
        else if (a == "--frames-dir") ps2::g_options.frames_dir = next();
        else if (a == "--frame-every") ps2::g_options.frame_every = static_cast<std::uint32_t>(std::strtoul(next(), nullptr, 10));
        else if (a == "--draw-every") {
            const std::string every = next();
            ps2::g_options.draw_every = every == "auto" ? 0u : std::max(1u, static_cast<unsigned>(std::strtoul(every.c_str(), nullptr, 10)));
        }
        else if (a == "--memcard") ps2::g_options.memcard_path = next();
        else if (a == "--patches") {  // (the list wii/tools/pnach.py writes)
            const char *const list = next();
            if (!ps2::load_patches(list)) {
                std::fprintf(stderr, "ps2check: --patches %s: not there\n", list);
                return 2;
            }
        } else if (a == "--axis") {
            ps2::AxisPress press;
            if (!ps2::parse_axis(next(), press)) return 2;
            ps2::g_options.axis_presses.push_back(press);
        }
        else if (a == "--misses") ps2::g_options.misses_path = next();  // (the addresses without a translation: wii/tools/explore.py)
        else if (a == "--load-state") load_path = next();
        else if (a == "--trace-syscalls") ps2::g_options.trace_syscalls = true;
        else if (a == "--trace-iop-hle") ps2::g_options.trace_iop_hle = true;
        else if (a == "--pal") ps2::g_options.pal = true;
        else if (a == "--iop-delay-floor") ps2::g_options.iop_delay_floor = static_cast<std::uint32_t>(std::strtoul(next(), nullptr, 10));
        else if (a == "--save-state") {
            const std::string spec = next();
            const auto colon = spec.find(':');
            if (colon == std::string::npos) return 2;
            ps2::g_options.save_state_frame = std::strtoull(spec.substr(0, colon).c_str(), nullptr, 10);
            ps2::g_options.save_state_path = spec.substr(colon + 1);
        } else if (a == "--press") {
            ps2::Press press;
            if (!ps2::parse_press(next(), press)) return 2;
            ps2::g_options.presses.push_back(press);
        } else {
            std::fprintf(stderr, "ps2check: unknown option %s\n", a.c_str());
            return 2;
        }
    }
    if (ps2::g_options.disc_path.empty() || !ps2::disc::open(ps2::g_options.disc_path)) {
        std::fprintf(stderr, "ps2check: cannot open the disc image\n");
        return 1;
    }
    std::string program, why;
    std::vector<std::uint8_t> elf;
    if (!ps2::disc::read_boot_elf(program, elf, why)) {
        std::fprintf(stderr, "ps2check: %s\n", why.c_str());
        return 1;
    }
    ps2::g_options.disc_program = true;
    ps2::g_options.program_path = program;
    register_generated_code();
    register_generated_vu();
    register_generated_iop();
    ps2wii::title::start();
    std::uint32_t entry = 0;
    if (!ps2::load_elf(elf, entry)) return 1;
    std::vector<std::uint8_t>().swap(elf);
    ps2::boot(entry, {program});
    if (!load_path.empty() && !ps2::load_state(load_path)) return 1;
    const std::uint64_t first_frame = ps2::frame_count();
    ps2::phase::g_on = std::getenv("PS2_PHASES") != nullptr;
    const std::uint64_t ticks_before = ps2::phase::ticks();
    const int result = ps2::run();
    ps2::flush_memcard();
    if (ps2::phase::g_on) {
        // (PS2_PHASES: each phase's thousands of the time stamp's ticks a frame, its share of the run and its calls a frame)
        const std::uint64_t frames = std::max<std::uint64_t>(1, ps2::frame_count() - first_frame), all = std::max<std::uint64_t>(1, ps2::phase::ticks() - ticks_before);
        for (unsigned k = 0; k < ps2::phase::kKinds; ++k)
            std::fprintf(stderr, "ps2check: phase %-18s %8llu kt a frame, %5.2f%%, %llu calls a frame\n", ps2::phase::kNames[k], static_cast<unsigned long long>(ps2::phase::g_ticks[k] / frames / 1000u),
                         100.0 * static_cast<double>(ps2::phase::g_ticks[k]) / static_cast<double>(all), static_cast<unsigned long long>(ps2::phase::g_calls[k] / frames));
    }
    ps2::flush_memory_card();
    if (const ps2::ExecRequest &exec = ps2::exec_request(); exec.asked) {
        const char *const which = ps2wii::title::other_program(exec.path, exec.args);
        std::fprintf(stderr, "ps2check: the game asked to run %s%s\n", which ? which : (exec.path.empty() ? "another program (ExecPS2)" : exec.path.c_str()),
                     which ? ", a program of its own, not in this port yet" : "");
    }
    // (what the title's own code did, a frame of the run)
    ps2wii::title::report(static_cast<std::uint32_t>(std::max<std::uint64_t>(1, ps2::frame_count() - first_frame)));
    return result;
}
