#include "analysis.hpp"
#include "codegen.hpp"
#include "eerecomp_gen.hpp"
#include "elf.hpp"
#include "snr2.hpp"
#include "xff2.hpp"

#include "ps2/os.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#endif

using namespace recomp;

namespace {

std::size_t code_size(const Program &program) {
    std::size_t code = 0;
    for (std::uint32_t pc = program.base; pc < program.end; pc += 4) code += program.is_code(pc);
    return code;
}

std::uint32_t word_at(const Snr2Module &m, std::uint32_t at) {
    std::uint32_t value;
    std::memcpy(&value, m.bytes.data() + at, 4);
    return value;
}

std::vector<std::pair<std::uint32_t, std::uint32_t>> checks_for(const Snr2Module &m, const Program &program) {
    std::vector<std::uint32_t> words;
    for (std::uint32_t pc = m.code_begin; pc + 4 <= m.code_end; pc += 4)
        if (program.is_code(pc) && !m.links.count(pc) && word_at(m, pc)) words.push_back(pc);
    std::vector<std::pair<std::uint32_t, std::uint32_t>> checks{{0, m.magic}};
    for (std::size_t k = 0; k < 8 && !words.empty(); ++k) {
        const std::uint32_t pc = words[k * words.size() / 8];
        if (checks.back().first != pc) checks.emplace_back(pc, word_at(m, pc));
    }
    return checks;
}

std::vector<Snr2Module> read_modules(const std::string &dir) {
    std::vector<std::filesystem::path> paths;
    for (const auto &entry : std::filesystem::directory_iterator(ps2::os::path(dir)))
        if (entry.is_regular_file()) paths.push_back(entry.path());
    std::sort(paths.begin(), paths.end());
    std::vector<Snr2Module> modules;
    std::map<std::string, int> names;
    for (const auto &path : paths) {
        std::ifstream file(path, std::ios::binary);
        std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
        auto module = read_snr2_module(bytes);
        if (!module) module = read_xff2_module(std::move(bytes), ps2::os::utf8(path.filename()));
        if (!module) continue;
        if (std::any_of(modules.begin(), modules.end(), [&](const Snr2Module &m) { return m.bytes == module->bytes; })) continue;
        if (const int n = names[module->name]++) module->name += "_" + std::to_string(n + 1);
        modules.push_back(std::move(*module));
    }
    return modules;
}

// A code window the game rewrites at runtime is a segment of the executable
// with no code in the file (recomp::no_file_code). The pipeline captures what the game unpacks into it
// as files named <base>_<name>.bin, one content per file, and this reads them
// all as images of the one window, each a module to translate for that base.
struct AotImage {
    Snr2Module module;
    bool sparse = false;
    std::uint32_t text_begin = 0, text_end = 0;
    std::vector<std::uint32_t> entries, candidates;
};

std::vector<AotImage> read_aot(const std::string &dir, std::vector<std::uint32_t> &main_entries, std::vector<std::uint32_t> &main_candidates) {
    namespace fs = std::filesystem;
    std::vector<AotImage> images;
    const fs::path root = ps2::os::path(dir);
    if (std::ifstream in(root / "main_entries.txt"); in) {
        std::uint32_t entry = 0;
        while (in >> std::hex >> entry) main_entries.push_back(entry);
    }
    if (std::ifstream in(root / "main_candidates.txt"); in) {
        std::set<std::uint32_t> unique;
        std::uint32_t candidate = 0;
        while (in >> std::hex >> candidate) unique.insert(candidate);
        main_candidates.assign(unique.begin(), unique.end());
    }
    std::vector<fs::path> requests;
    for (const auto &item : fs::directory_iterator(root))
        if (item.path().extension() == ".req") requests.push_back(item.path());
    std::sort(requests.begin(), requests.end());
    for (const fs::path &req : requests) {
        AotImage a;
        a.module.name = ps2::os::utf8(req.stem());
        fs::path bin = req;
        bin.replace_extension(".bin");
        std::ifstream data(bin, std::ios::binary);
        if (!data) throw std::runtime_error("no image beside " + ps2::os::utf8(req));
        a.module.bytes.assign(std::istreambuf_iterator<char>(data), {});
        a.module.size = static_cast<std::uint32_t>(a.module.bytes.size());
        std::ifstream in(req);
        std::string key;
        while (in >> key) {
            std::uint32_t x = 0, y = 0;
            if (key == "base" && in >> std::hex >> x) a.module.base = x;
            else if (key == "sparse" && in >> std::hex >> x) a.sparse = x != 0;
            else if (key == "text" && in >> std::hex >> x >> y) { a.text_begin = x; a.text_end = y; }
            else if (key == "entry" && in >> std::hex >> x) a.entries.push_back(x);
            else if (key == "cand" && in >> std::hex >> x) a.candidates.push_back(x);
        }
        if (a.module.size < 0x400u || (a.module.size & 3u)) throw std::runtime_error("image too small or not whole words: " + ps2::os::utf8(bin));
        images.push_back(std::move(a));
    }
    return images;
}

std::vector<Snr2Module> read_overlays(const std::string &dir) {
    std::vector<Snr2Module> overlays;
    for (const auto &path : std::filesystem::directory_iterator(ps2::os::path(dir))) {
        if (!path.is_regular_file() || path.path().extension() != ".bin") continue;
        const std::string stem = ps2::os::utf8(path.path().stem());
        const auto split = stem.find('_');
        if (split == std::string::npos) continue;
        const std::string base = stem.substr(0, split);
        if (base.empty() || base.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) continue;
        Snr2Module o;
        std::ifstream file(path.path(), std::ios::binary);
        o.bytes = std::vector<std::uint8_t>{std::istreambuf_iterator<char>(file), {}};
        if (o.bytes.size() < 0x400u || o.bytes.size() & 3u) continue;
        o.size = static_cast<std::uint32_t>(o.bytes.size());
        o.base = static_cast<std::uint32_t>(std::stoul(base, nullptr, 16));
        o.code_begin = 0;
        o.code_end = o.size;
        o.name = stem;
        if (std::any_of(overlays.begin(), overlays.end(), [&](const Snr2Module &m) { return m.base == o.base && m.bytes == o.bytes; })) continue;
        overlays.push_back(std::move(o));
    }
    std::sort(overlays.begin(), overlays.end(), [](const Snr2Module &a, const Snr2Module &b) { return a.name < b.name; });
    return overlays;
}

// Programs the game starts with LoadExecPS2: the ELF files port.sh extracted from the disc into programs/ (and the
// runner saved there while a person played), anywhere below `dir`. Each is named prog_ and its file name with every character that is not
// a letter or digit made '_', the name the runner gives it (runtime/src/system.cpp, program_module_name). The same name twice is one program.
std::vector<std::pair<std::string, std::filesystem::path>> read_programs(const std::string &dir) {
    std::vector<std::pair<std::string, std::filesystem::path>> found;
    std::error_code error;
    for (auto it = std::filesystem::recursive_directory_iterator(ps2::os::path(dir), error); !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error)) {
        if (!it->is_regular_file()) continue;
        std::string name = ps2::os::utf8(it->path().filename());
        for (char &ch : name) ch = std::isalnum(static_cast<unsigned char>(ch)) ? static_cast<char>(std::toupper(static_cast<unsigned char>(ch))) : '_';
        name = "prog_" + name;
        if (std::any_of(found.begin(), found.end(), [&](const auto &f) { return f.first == name; })) continue;
        found.emplace_back(name, it->path());
    }
    std::sort(found.begin(), found.end());
    return found;
}

// One switched instruction per line: ADDRESS WORD COND_ADDRESS VALUE, all hex; '#' starts a comment.
std::map<std::uint32_t, Toggle> read_toggles(const std::string &path) {
    std::ifstream in(ps2::os::path(path));
    if (!in) throw std::runtime_error("cannot read " + path);
    std::map<std::uint32_t, Toggle> toggles;
    for (std::string text; std::getline(in, text);) {
        text = text.substr(0, text.find('#'));
        std::istringstream fields(text);
        std::uint32_t address, word, cond, value;
        if (!(fields >> std::hex >> address >> word >> cond >> value)) continue;
        toggles[address] = {word, cond, static_cast<std::uint16_t>(value)};
    }
    return toggles;
}

int usage() {
    std::fprintf(stderr, "usage: eerecomp <elf> [--entries file] [--modules dir] [--overlays dir] [--programs dir] [--aot dir] [--probes file] [--toggles file] [--ee-unit-kib 4|8|16] [--out dir] [--stats] [--vu0-flags-readers]\n");
    std::fprintf(stderr, "       eerecomp --live-image <captured.bin> --base <hex> --stamp <hex> --out <dir> [--entry <hex>]... [--expect-name <base_crc>] [--dense-checks]\n");
    return 2;
}

}

// --natives: a line is <address> <name> and lists of registers, r= w= k= kv= kf= km= (runtime/include/ps2/ee_native.hpp).
std::map<std::uint32_t, NativeFunction> read_natives(const std::string &path) {
    static const char *const kNames[32] = {"zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
                                           "s0",   "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"};
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot read " + path);
    std::map<std::uint32_t, NativeFunction> natives;
    std::string image;
    for (std::string text; std::getline(in, text);) {
        if (const auto hash = text.find('#'); hash != std::string::npos) text.resize(hash);
        std::istringstream words(text);
        std::string address, name;
        if (!(words >> address >> name)) continue;
        if (address == "image") {
            image = name;
            continue;
        }
        NativeFunction f;
        f.name = name;
        f.image = image;
        for (std::string word; words >> word;) {
            const auto eq = word.find('=');
            if (eq == std::string::npos) throw std::runtime_error("natives: " + word + " in the line of " + name);
            const std::string kind = word.substr(0, eq);
            std::istringstream list(word.substr(eq + 1));
            for (std::string item; std::getline(list, item, ',');) {
                const auto number = [&](const char *prefix) -> int {
                    const std::size_t n = std::strlen(prefix);
                    if (item.compare(0, n, prefix) != 0 || item.size() == n) return -1;
                    for (std::size_t k = n; k < item.size(); ++k)
                        if (item[k] < '0' || item[k] > '9') return -1;
                    const int v = std::stoi(item.substr(n));
                    return v < 32 ? v : -1;
                };
                if (kind == "r" || kind == "w" || kind == "k") {
                    int r = -1;
                    for (int k = 1; k < 32; ++k)
                        if (item == kNames[k]) r = k;
                    if (r < 0) throw std::runtime_error("natives: the register " + item + " in the line of " + name);
                    (kind == "r" ? f.reads : kind == "w" ? f.writes : f.kills) |= 1u << r;
                } else if (kind == "kv") {
                    const int r = item == "acc" ? 0 : number("vf");
                    if (r < 0 || (r == 0 && item != "acc")) throw std::runtime_error("natives: the register " + item + " in the line of " + name);
                    f.vf_kills |= 1u << r;
                } else if (kind == "kf") {
                    const int r = number("f");
                    if (r < 0) throw std::runtime_error("natives: the register " + item + " in the line of " + name);
                    f.f_kills |= 1u << r;
                } else if (kind == "km") {
                    if (item == "facc") f.misc_kills |= 1u;
                    else if (item == "q") f.misc_kills |= 2u;
                    else if (item == "flags") f.misc_kills |= 4u;
                    else if (item == "hilo") f.misc_kills |= 8u;
                    else if (item == "fcr") f.misc_kills |= 16u;
                    else throw std::runtime_error("natives: " + item + " in the line of " + name);
                } else {
                    throw std::runtime_error("natives: " + word + " in the line of " + name);
                }
            }
        }
        if (f.writes & f.kills) throw std::runtime_error("natives: a register both written and killed in the line of " + name);
        natives[static_cast<std::uint32_t>(std::stoul(address, nullptr, 16))] = f;
    }
    return natives;
}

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
    if (argc < 2) return usage();
    if (std::strcmp(argv[1], "--live-image") == 0) {
        if (argc < 3) return usage();
        std::string image_path = argv[2], out_dir, expected_name;
        std::uint32_t base = 0;
        std::uint64_t stamp = 0;
        bool have_base = false, have_stamp = false, dense_checks = false;
        std::vector<std::uint32_t> entries;
        try {
            for (int i = 3; i < argc; ++i) {
                const std::string arg = argv[i];
                if (arg == "--base" && i + 1 < argc) {
                    const unsigned long long value = std::stoull(argv[++i], nullptr, 16);
                    if (value > UINT32_MAX) return usage();
                    base = static_cast<std::uint32_t>(value);
                    have_base = true;
                } else if (arg == "--stamp" && i + 1 < argc) {
                    stamp = std::stoull(argv[++i], nullptr, 16);
                    have_stamp = true;
                } else if (arg == "--out" && i + 1 < argc) out_dir = argv[++i];
                else if (arg == "--expect-name" && i + 1 < argc) expected_name = argv[++i];
                else if (arg == "--entry" && i + 1 < argc) {
                    const unsigned long long value = std::stoull(argv[++i], nullptr, 16);
                    if (value > UINT32_MAX) return usage();
                    entries.push_back(static_cast<std::uint32_t>(value));
                } else if (arg == "--dense-checks") dense_checks = true;
                else return usage();
            }
            if (image_path.empty() || out_dir.empty() || !have_base || !have_stamp || !stamp) return usage();
            std::ifstream input(ps2::os::path(image_path), std::ios::binary);
            if (!input) throw std::runtime_error("cannot open captured image");
            std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            if (bytes.size() > UINT32_MAX - base) throw std::runtime_error("image exceeds 32-bit address space");
            const std::string name = window_name(base, bytes.data(), bytes.size());
            if (!expected_name.empty() && expected_name != name) throw std::runtime_error("image content does not match expected window name");
            std::filesystem::create_directories(ps2::os::path(out_dir));
            LiveRequest request;
            request.base = base;
            request.image = std::move(bytes);
            request.name = name;
            request.prefix = "m_" + name + "_offline_";
            request.entries = std::move(entries);
            request.stamp = stamp;
            request.sparse_checks = !dense_checks;
            const LiveResult result = generate_live(request, ps2::os::path(out_dir));
            std::printf("live-image %s base=0x%08X bytes=%zu sparse=%d ok=%d code=%zu units=%zu accepted=%zu rejected=%zu\n",
                        name.c_str(), base, request.image.size(), request.sparse_checks, result.ok, result.code,
                        result.units, result.accepted.size(), result.rejected.size());
            for (const std::uint32_t pc : result.rejected) std::printf("rejected 0x%08X\n", pc);
            if (!result.ok) std::fprintf(stderr, "live-image error: %s\n", result.error.c_str());
            return result.ok ? 0 : 1;
        } catch (const std::exception &error) {
            std::fprintf(stderr, "live-image error: %s\n", error.what());
            return 1;
        }
    }
    std::string elf_path = argv[1], entries_path, out, probes_path, toggles_path, modules_dir, overlays_dir, programs_dir, aot_dir;
    CodegenOptions options;
    bool stats = false, aot_reached = false, vu0_flags_readers = false, count_calls = false;
    std::string hot_entries_path, held_units_path, natives_path, cover_path, far_path;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--entries" && i + 1 < argc) entries_path = argv[++i];
        else if (arg == "--stats") stats = true;
        else if (arg == "--out" && i + 1 < argc) out = argv[++i];
        else if (arg == "--probes" && i + 1 < argc) probes_path = argv[++i];
        else if (arg == "--toggles" && i + 1 < argc) toggles_path = argv[++i];
        else if (arg == "--modules" && i + 1 < argc) modules_dir = argv[++i];
        else if (arg == "--overlays" && i + 1 < argc) overlays_dir = argv[++i];
        else if (arg == "--aot" && i + 1 < argc) aot_dir = argv[++i];
        else if (arg == "--aot-reached") aot_reached = true;
        else if (arg == "--vu0-flags-readers") vu0_flags_readers = true;  // (codegen.hpp, CodegenOptions::vu0_flags_readers)
        else if (arg == "--count-calls") count_calls = true;  // (codegen.hpp, CodegenOptions::count_calls)
        else if (arg == "--hot-entries" && i + 1 < argc) hot_entries_path = argv[++i];  // (CodegenOptions::hot_entries)
        else if (arg == "--held-units" && i + 1 < argc) held_units_path = argv[++i];  // (CodegenOptions::held_units)
        else if (arg == "--natives" && i + 1 < argc) natives_path = argv[++i];  // (CodegenOptions::natives)
        else if (arg == "--cover" && i + 1 < argc) cover_path = argv[++i];  // (CodegenOptions::cover)
        else if (arg == "--far" && i + 1 < argc) far_path = argv[++i];  // (CodegenOptions::far)
        else if (arg == "--programs" && i + 1 < argc) programs_dir = argv[++i];
        else if (arg == "--ee-unit-kib" && i + 1 < argc) {
            const std::string kib = argv[++i];
            if (kib == "4") options.unit_bits = 12;
            else if (kib == "8") options.unit_bits = 13;
            else if (kib == "16") options.unit_bits = 14;
            else return usage();
        }
        else return usage();
    }

    try {
        const Image image = Image::load(elf_path);
        Entries entries = entries_path.empty() ? Entries{} : read_entries(entries_path);
        // --aot <dir>: what a run with PS2_EE_AOT_DIR kept of the code it translated while the game ran (runtime/src/ee_live.cpp,
        // aot_record): the program's late entry points and every image with its request.
        Search main_search;
        std::vector<AotImage> aot = aot_dir.empty() ? std::vector<AotImage>{} : read_aot(aot_dir, entries.main, main_search.candidates);
        // And the other way: every word of the program's segments and of the other images that points into an image
        // is a candidate of that image (a table of the program's data that names the image's functions, C++ member
        // function pointers among them). A run would have found them in memory; here they come from the files.
        {
            const auto le32 = [](const std::vector<std::uint8_t> &b, std::size_t i) {
                return static_cast<std::uint32_t>(b[i]) | static_cast<std::uint32_t>(b[i + 1]) << 8 | static_cast<std::uint32_t>(b[i + 2]) << 16 |
                       static_cast<std::uint32_t>(b[i + 3]) << 24;
            };
            std::vector<std::set<std::uint32_t>> found(aot.size());
            const auto take = [&](const std::vector<std::uint8_t> &bytes, std::size_t skip) {
                for (std::size_t i = 0; i + 4 <= bytes.size(); i += 4) {
                    const std::uint32_t w = le32(bytes, i);
                    if (w & 3u) continue;
                    for (std::size_t k = 0; k < aot.size(); ++k)
                        if (k != skip && w >= aot[k].module.base && w < aot[k].module.base + aot[k].module.size) found[k].insert(w);
                }
            };
            for (const Segment &seg : image.segments()) take(seg.bytes, ~static_cast<std::size_t>(0));
            for (std::size_t k = 0; k < aot.size(); ++k) take(aot[k].module.bytes, k);
            std::size_t added = 0;
            for (std::size_t k = 0; k < aot.size(); ++k) {
                std::set<std::uint32_t> all(aot[k].candidates.begin(), aot[k].candidates.end());
                const std::size_t before = all.size();
                all.insert(found[k].begin(), found[k].end());
                added += all.size() - before;
                aot[k].candidates.assign(all.begin(), all.end());
            }
            if (added) std::printf("%zu addresses of the images' code found as words of the program and the other images\n", added);
        }
        // Every word of the images that is the address of an instruction word of the program: a function the program
        // has may be reached only through a pointer the modules hold (a table of handlers), which no walk of the
        // program's own code finds. Taken as candidates, as a run would have found them: what follows must decode as
        // code (Search::candidates).
        {
            std::set<std::uint32_t> pointed(main_search.candidates.begin(), main_search.candidates.end());
            const std::size_t before = pointed.size();
            for (const AotImage &a : aot)
                for (std::size_t i = 0; i + 4 <= a.module.bytes.size(); i += 4) {
                    const std::uint32_t w = static_cast<std::uint32_t>(a.module.bytes[i]) | static_cast<std::uint32_t>(a.module.bytes[i + 1]) << 8 |
                                            static_cast<std::uint32_t>(a.module.bytes[i + 2]) << 16 | static_cast<std::uint32_t>(a.module.bytes[i + 3]) << 24;
                    if ((w & 3u) == 0 && image.executable(w)) pointed.insert(w);
                }
            main_search.candidates.assign(pointed.begin(), pointed.end());
            if (pointed.size() != before) std::printf("%zu addresses of the program's code found as words of the images\n", pointed.size() - before);
        }
        const Links imports = snr2_imports(image);
        Program program = analyse(image, entries.main, dynamic_sites(imports), main_search);
        std::map<Op, std::size_t> histogram;
        for (std::uint32_t pc = program.base; pc < program.end; pc += 4)
            if (program.is_code(pc)) ++histogram[decode(*image.word(pc), pc).op];
        const std::size_t code = code_size(program);
        std::printf("code %zu instructions (%zu KiB), functions %zu, entries %zu, rejected seeds %zu\n",
                    code, code * 4 / 1024, program.functions.size(), program.entries.size(), program.rejected.size());
        if (stats)
            for (const auto &[op, count] : histogram) std::printf("%10zu %s\n", count, name(op));

        std::vector<Translation> translations{{&image, &program, imports.empty() ? nullptr : &imports, "", false, "", 0, {}}};
        const std::vector<Snr2Module> modules = modules_dir.empty() ? std::vector<Snr2Module>{} : read_modules(modules_dir);
        std::deque<Image> images;
        std::deque<Program> programs;
        std::size_t module_code = 0;
        // Module code that calls the boot program at an address the linker
        // resolved (a jump without a relocation): entry points of the program.
        std::set<std::uint32_t> called_out;
        for (const Snr2Module &m : modules) {
            for (const std::uint32_t t : m.program_entries)
                if (t >= program.base && t < program.end && !program.entries.count(t)) called_out.insert(t);
            for (const std::uint32_t site : dynamic_sites(m.links)) {
                if (site < m.code_begin || site + 4 > m.code_end) continue;
                const std::uint32_t t = (word_at(m, site) & 0x03FFFFFFu) << 2;
                if (m.links.at(site).value == kAbsolute && t >= program.base && t < program.end && !program.entries.count(t)) called_out.insert(t);
            }
            images.push_back(snr2_image(m));
            std::vector<std::uint32_t> seeds = m.seeds;
            if (const auto it = entries.modules.find(m.name); it != entries.modules.end()) seeds.insert(seeds.end(), it->second.begin(), it->second.end());
            programs.push_back(analyse(images.back(), seeds, dynamic_sites(m.links)));
            module_code += code_size(programs.back());
            translations.push_back({&images.back(), &programs.back(), &m.links, "m_" + m.name + "_", true, m.name, m.size, checks_for(m, programs.back())});
        }
        if (!modules.empty())
            std::printf("%zu modules, code %zu instructions (%zu KiB), %zu sites in the program linked at run time\n", modules.size(), module_code,
                        module_code * 4 / 1024, imports.size());
        std::vector<Snr2Module> overlays =
            overlays_dir.empty() || !std::filesystem::exists(ps2::os::path(overlays_dir)) ? std::vector<Snr2Module>{} : read_overlays(overlays_dir);
        // an image the run kept with its request is translated from that, not as a plain capture as well
        overlays.erase(std::remove_if(overlays.begin(), overlays.end(), [&](const Snr2Module &o) {
            return std::any_of(aot.begin(), aot.end(), [&](const AotImage &a) { return a.module.name == o.name; });
        }), overlays.end());
        // Data in a window lives and dies with the game, so captures of one
        // image differ in bytes it wrote since. The code identifies the image:
        // analyse every capture with the same seeds, group the ones answering
        // to one code, and translate one image per group, so a re-captured
        // image is never served by a translation that has not seen its entry
        // points.
        std::size_t overlay_code = 0;
        std::map<std::uint32_t, std::vector<std::uint32_t>> window_seeds;
        std::map<std::uint32_t, std::set<std::uint32_t>> window_tokens;
        std::map<std::string, std::string> variant_of;
        std::map<std::string, std::set<std::uint32_t>> window_offsets;
        std::map<std::uint32_t, std::vector<std::pair<std::string, std::vector<std::pair<std::uint32_t, std::uint32_t>>>>> code_signatures;
        std::set<std::string> representatives;
        for (const Snr2Module &o : overlays) {
            if (!window_seeds.count(o.base)) window_seeds[o.base] = window_entries(image, program, o.base, o.size);
            if (const auto it = entries.modules.find(o.name); it != entries.modules.end())
                for (const std::uint32_t entry : it->second) window_tokens[o.base].insert(entry);
        }
        for (const Snr2Module &o : overlays) {
            Image candidate = Image::raw(o.base, o.bytes, {0, o.size});
            std::vector<std::uint32_t> seeds = window_seeds[o.base];
            for (const std::uint32_t entry : window_tokens[o.base]) seeds.push_back(o.base + entry);
            const Program signature_program = analyse(candidate, seeds, {});
            std::vector<std::pair<std::uint32_t, std::uint32_t>> signature;
            for (std::uint32_t at = 0; at + 4 <= o.size; at += 4)
                if (signature_program.is_code(o.base + at)) {
                    std::uint32_t word = 0;
                    std::memcpy(&word, o.bytes.data() + at, 4);
                    signature.emplace_back(at, word);
                }
            bool found = false;
            for (const auto &[name, sig] : code_signatures[o.base])
                if (sig == signature) { found = true; variant_of[o.name] = name; break; }
            if (!found) {
                code_signatures[o.base].push_back({o.name, signature});
                variant_of[o.name] = o.name;
                representatives.insert(o.name);
            }
            if (const auto it = entries.modules.find(o.name); it != entries.modules.end())
                for (const std::uint32_t entry : it->second) window_offsets[variant_of[o.name]].insert(entry);
        }
        for (const Snr2Module &o : overlays) {
            if (!representatives.count(o.name)) continue;
            images.push_back(Image::raw(o.base, o.bytes, {0, o.size}));
            std::vector<std::uint32_t> seeds = window_seeds[o.base];
            // Entry tokens name module positions, and unlike a relocatable
            // module this image occupies a real address.
            for (const std::uint32_t entry : window_offsets[o.name]) seeds.push_back(o.base + entry);
            programs.push_back(analyse(images.back(), seeds, {}));
            overlay_code += code_size(programs.back());
            translations.push_back({&images.back(), &programs.back(), nullptr, "m_" + o.name + "_", false, o.name, o.size,
                                    checks_for_window(o, programs.back()), true, o.base});
            for (std::uint32_t pc = o.base; pc < o.base + o.size; pc += 4) {
                if (!programs.back().is_code(pc)) continue;
                const Insn i = decode(*images.back().word(pc), pc);
                const Flow f = flow(i.op);
                const std::uint32_t t = i.jump_target();
                if ((f == Flow::Jump || f == Flow::Call) && t >= program.base && t < program.end && !program.entries.count(t)) called_out.insert(t);
            }
        }
        std::size_t aot_code = 0;
        for (const AotImage &a : aot) {
            const std::uint32_t size = a.module.size;
            images.push_back(Image::raw(a.module.base, a.module.bytes, a.text_end > a.text_begin ? std::pair{a.text_begin, a.text_end} : std::pair{a.module.base, a.module.base + size}));
            Search search;
            // --aot-reached: only what the entry points and the pointers found in memory reach, not everything in the image
            // that looks like code: a smaller build for a machine with little memory, which stops at code nothing reached.
            search.whole_image = !aot_reached;
            search.after_return = !aot_reached;
            search.candidates = a.candidates;
            programs.push_back(analyse(images.back(), a.entries, {}, search));
            aot_code += code_size(programs.back());
            std::vector<std::pair<std::uint32_t, std::uint32_t>> checks;
            std::vector<std::uint32_t> soft;
            if (a.sparse) {
                HeadChecks heads = entry_head_checks(a.module, programs.back());
                checks = std::move(heads.hard);
                soft = std::move(heads.soft);
            } else {
                checks = checks_for_window(a.module, programs.back());
            }
            translations.push_back({&images.back(), &programs.back(), nullptr, "a_" + a.module.name + "_", false, a.module.name, size, std::move(checks), true, a.module.base, std::move(soft)});
            for (std::uint32_t pc = a.module.base; pc < a.module.base + size; pc += 4) {
                if (!programs.back().is_code(pc)) continue;
                const Insn i = decode(*images.back().word(pc), pc);
                const Flow f = flow(i.op);
                const std::uint32_t t = i.jump_target();
                if ((f == Flow::Jump || f == Flow::Call) && t >= program.base && t < program.end && !program.entries.count(t)) called_out.insert(t);
            }
        }
        if (!aot.empty()) std::printf("%zu images kept by a run, code %zu instructions (%zu KiB)\n", aot.size(), aot_code, aot_code * 4 / 1024);
        // Window code jumps into the program at places the program may reach
        // only through pointers, if at all: entry points of it all the same.
        if (!called_out.empty()) {
            std::vector<std::uint32_t> seeds = entries.main;
            seeds.insert(seeds.end(), called_out.begin(), called_out.end());
            program = analyse(image, seeds, dynamic_sites(imports), main_search);
            std::printf("%zu entry points of the program called from modules and code windows\n", called_out.size());
        }
        if (!overlays.empty()) {
            std::size_t called_entries = 0;
            for (const auto &[base, seeds] : window_seeds) called_entries += seeds.size();
            std::printf("%zu distinct code window images of %zu captured, code %zu instructions (%zu KiB), %zu entry points called from the program\n",
                        std::count_if(overlays.begin(), overlays.end(), [&](const Snr2Module &o) { return representatives.count(o.name) != 0; }),
                        overlays.size(), overlay_code, overlay_code * 4 / 1024, called_entries);
        }

        // Programs the game starts (LoadExecPS2): each is translated whole, from its entry point, its symbols, what entries.txt knows of it
        // under its name and the search of all its words, as a module at the fixed base it loads to. The runner switches the boot program's
        // units off when it starts one, and the module serves while its check words (the first words of its functions) are in memory.
        if (!programs_dir.empty() && std::filesystem::is_directory(ps2::os::path(programs_dir))) {
            std::size_t program_code = 0, count = 0;
            for (const auto &[name, path] : read_programs(programs_dir)) {
                Image loaded;
                try {
                    loaded = Image::load(ps2::os::utf8(path));
                } catch (const std::exception &error) {
                    std::printf("program %s: not used (%s)\n", ps2::os::utf8(path.filename()).c_str(), error.what());
                    continue;
                }
                std::uint32_t base = UINT32_MAX;
                for (const Segment &segment : loaded.segments())
                    if (segment.executable) base = std::min(base, segment.address & ~3u);
                if (base == UINT32_MAX) continue;
                images.push_back(std::move(loaded));
                std::vector<std::uint32_t> seeds;
                if (const auto it = entries.modules.find(name); it != entries.modules.end())
                    for (const std::uint32_t entry : it->second) seeds.push_back(base + entry);
                programs.push_back(analyse(images.back(), seeds, {}));
                const Program &p = programs.back();
                Snr2Module o;
                o.base = p.base;
                o.size = p.end - p.base;
                o.name = name;
                o.bytes.resize(o.size);
                for (std::uint32_t at = 0; at + 4 <= o.size; at += 4)
                    if (const auto word = images.back().word(p.base + at)) std::memcpy(o.bytes.data() + at, &*word, 4);
                std::vector<std::pair<std::uint32_t, std::uint32_t>> checks = entry_head_checks(o, p).hard;
                program_code += code_size(p);
                ++count;
                translations.push_back({&images.back(), &programs.back(), nullptr, "m_" + name + "_", false, name, o.size, std::move(checks), true, p.base});
                std::printf("program %s at 0x%08X: %zu functions, %zu check words\n", name.c_str(), p.base, p.functions.size(), translations.back().checks.size());
            }
            if (count) std::printf("%zu programs the game starts, code %zu instructions (%zu KiB)\n", count, program_code, program_code * 4 / 1024);
        }

        if (!out.empty()) {
            options.output = out;
            options.vu0_flags_readers = vu0_flags_readers;
            options.count_calls = count_calls;
            if (!hot_entries_path.empty()) {
                std::ifstream in(hot_entries_path);
                std::uint32_t address;
                std::uint64_t calls;
                while (in >> std::hex >> address >> std::dec >> calls) options.hot_entries[address] = calls;
            }
            if (!held_units_path.empty()) {
                std::ifstream in(held_units_path);
                if (!in) {
                    std::fprintf(stderr, "eerecomp: cannot read %s\n", held_units_path.c_str());
                    return 1;
                }
                for (std::string name; in >> name;) options.held_units.insert(name);
            }
            if (!natives_path.empty()) options.natives = read_natives(natives_path);
            if (!cover_path.empty()) {
                std::ifstream in(cover_path);
                if (!in) {
                    std::fprintf(stderr, "eerecomp: cannot read %s\n", cover_path.c_str());
                    return 1;
                }
                std::string image;
                std::uint32_t address;
                std::size_t n = 0;
                for (std::string text; std::getline(in, text);) {
                    std::istringstream words(text);
                    if (!(words >> image >> std::hex >> address)) continue;  // (a line's " F" is --far's)
                    options.cover[image == "main" ? std::string() : image].insert(address);
                    ++n;
                }
                options.cover_known = true;
                std::printf("cover: %zu stretches of %zu images began in the runs\n", n, options.cover.size());
            }
            if (!far_path.empty()) {
                std::ifstream in(far_path);
                if (!in) {
                    std::fprintf(stderr, "eerecomp: cannot read %s\n", far_path.c_str());
                    return 1;
                }
                std::size_t ran = 0, far = 0;
                for (std::string text; std::getline(in, text);) {
                    std::istringstream words(text);
                    std::string image, flag;
                    std::uint32_t address;
                    if (!(words >> image >> std::hex >> address)) continue;
                    const std::string prefix = image == "main" ? std::string() : image;
                    ran += options.ran[prefix].insert(address).second;
                    if (words >> flag && flag == "F") far += options.far[prefix].insert(address).second;
                }
                options.far_known = true;
                std::printf("far: %zu stretches ran, %zu of them went beyond main memory\n", ran, far);
            }
            if (!probes_path.empty())
                for (std::uint32_t a : read_entries(probes_path).main) options.probes.insert(a);
            if (!toggles_path.empty()) options.toggles = read_toggles(toggles_path);
            generate(translations, options);
        }
    } catch (const std::exception &error) {
        std::fprintf(stderr, "eerecomp: %s\n", error.what());
        return 1;
    }
    return 0;
}
