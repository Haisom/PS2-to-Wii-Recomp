#include "vurecomp_gen.hpp"
#include "vufast_gen.hpp"

#include "ps2/os.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#endif

namespace fs = std::filesystem;

int main(int argc, char **argv) {
#ifdef _WIN32
    // argv is in the ANSI code page and loses every character outside it: take the UTF-16 command line and use it as UTF-8
    std::vector<std::string> utf8_args;
    std::vector<char *> utf8_argv;
    int wide_argc = 0;
    if (wchar_t **wide = CommandLineToArgvW(GetCommandLineW(), &wide_argc)) {
        for (int i = 0; i < wide_argc; ++i) utf8_args.push_back(ps2::os::utf8(wide[i]));
        LocalFree(wide);
        for (std::string &a : utf8_args) utf8_argv.push_back(a.data());
        utf8_argv.push_back(nullptr);
        argc = wide_argc;
        argv = utf8_argv.data();
    }
#endif
    // --fast: the programs with the host's own floats (vufast_gen.cpp), for a host the exact arithmetic is too slow on
    for (int k = 1; k < argc; ++k)
        if (std::string(argv[k]) == "--fast") {
            ps2::vurecomp::g_fast = true;
            for (int j = k; j + 1 < argc; ++j) argv[j] = argv[j + 1];
            --argc;
            break;
        }
    if (argc < 3 || (argc == 3 && std::string(argv[1]) == "-")) {
        std::fprintf(stderr, "usage: vurecomp <recorded VU1 dir | -> <out dir> [--vu0-dir <recorded VU0 dir>] [--vu1-unseen <dir of VU1 programs no run sent>] [--fast | --strict-aot]\n");
        return 1;
    }
    bool strict_aot = false, has_vu0_dir = false;
    fs::path vu0_dir, unseen_dir;
    for (int i = 3; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "--strict-aot") {
            strict_aot = true;
        } else if (option == "--vu0-dir" && i + 1 < argc && !has_vu0_dir) {
            vu0_dir = ps2::os::path(argv[++i]);
            has_vu0_dir = true;
        } else if (option == "--vu1-unseen" && i + 1 < argc && unseen_dir.empty()) {
            unseen_dir = ps2::os::path(argv[++i]);
        } else {
            std::fprintf(stderr, "usage: vurecomp <recorded VU1 dir | -> <out dir> [--vu0-dir <recorded VU0 dir>] [--strict-aot]\n");
            return 1;
        }
    }
    const fs::path out_dir = ps2::os::path(argv[2]);
    const fs::path strict_marker = out_dir / "vurecomp.strict-aot";
    std::error_code marker_error;
    // A failed run must never leave authorization from an older successful
    // generation in place when callers reuse the output directory.
    fs::remove(strict_marker, marker_error);
    if (marker_error) {
        std::fprintf(stderr, "cannot clear stale strict AOT marker: %s\n", ps2::os::utf8(strict_marker).c_str());
        return 1;
    }
    std::vector<ps2::vurecomp::Input> inputs;
    // VU1: the key does not hold the address of the code, so a folder of recordings holds one program many times over (Killzone: a piece of
    // code at hundreds of addresses, each its own file; 282,078 files of 16 KiB in one report). One copy of each program is kept while the
    // folder is read, the earliest recorded, so that the memory is not the size of the folder.
    std::unordered_map<std::uint64_t, std::size_t> copy_of;
    const auto load = [&](const fs::path &dir, int unit, bool unseen = false) {
        std::error_code error;
        if (!fs::is_directory(dir, error)) {
            std::fprintf(stderr, "VU%d recording directory is unavailable: %s\n", unit, ps2::os::utf8(dir).c_str());
            return false;
        }
        for (const auto &e : fs::directory_iterator(dir)) {
            if (e.path().extension() != ".bin" || !e.is_regular_file()) continue;
            unsigned long long key = 0;
            unsigned entry = 0;
            int consumed = 0;
            const std::string stem = ps2::os::utf8(e.path().stem());
            const unsigned bytes = unit == 0 ? 4096u : 16384u;
            if (std::sscanf(stem.c_str(), "%llx_%x%n", &key, &entry, &consumed) != 2 || static_cast<std::size_t>(consumed) != stem.size() || entry >= bytes || (entry & 7u)) {
                std::fprintf(stderr, "VU%d invalid recording name: %s\n", unit, ps2::os::utf8(e.path()).c_str());
                continue;
            }
            ps2::vurecomp::Input in{key, entry, std::vector<std::uint8_t>(bytes), unit};
            in.unseen = unseen;
            // the recording order (Input::order). The file clock's count is signed and its epoch differs between libraries (libstdc++'s is in
            // 2174, so every real time is negative there): moving the sign bit keeps the order for any count; 0 stays "unknown".
            std::error_code time_error;
            const auto written = fs::last_write_time(e.path(), time_error);
            if (!time_error) in.order = std::max<std::uint64_t>(static_cast<std::uint64_t>(written.time_since_epoch().count()) ^ (1ull << 63), 1);
            std::ifstream f(e.path(), std::ios::binary);
            if (!f.read(reinterpret_cast<char *>(in.code.data()), bytes) || f.peek() != std::ifstream::traits_type::eof()) {
                std::fprintf(stderr, "VU%d recording must contain %u bytes: %s\n", unit, bytes, ps2::os::utf8(e.path()).c_str());
                continue;
            }
            if (unit == 1)
                if (const std::uint64_t k = ps2::vurecomp::input_key(in)) {
                    const auto [at, fresh] = copy_of.emplace(k, inputs.size());
                    if (fresh) inputs.push_back(std::move(in));
                    else if (in.unseen == inputs[at->second].unseen && ps2::vurecomp::better_input(in, inputs[at->second])) inputs[at->second] = std::move(in);
                    continue;
                }
            inputs.push_back(std::move(in));
        }
        return true;
    };
    if (std::string(argv[1]) != "-" && !load(ps2::os::path(argv[1]), 1)) return 1;
    if (!unseen_dir.empty() && !load(unseen_dir, 1, true)) return 1;  // (after the recorded ones, which stay)
    if (has_vu0_dir && !load(vu0_dir, 0)) return 1;
    const ps2::vurecomp::Result result = ps2::vurecomp::generate_files(std::move(inputs), out_dir, 0, 16, true, strict_aot);
    std::printf("%zu VU programs, %zu of them jump targets, %zu rejected\n", result.programs, result.jump_targets, result.skipped);
    if (strict_aot && result.skipped) {
        std::fprintf(stderr, "strict AOT generation failed: unsupported VU programs must be handled before producing a game build\n");
        return 2;
    }
    if (strict_aot) {
        std::ofstream marker(strict_marker, std::ios::binary | std::ios::trunc);
        if (!(marker << "vurecomp 24 strict-aot\n")) {
            std::fprintf(stderr, "cannot write strict AOT marker: %s\n", ps2::os::utf8(strict_marker).c_str());
            return 1;
        }
    }
    return 0;
}
