// ioprecomp: the IOP's hot blocks as C++.
//
//   ioprecomp <blocks.txt>... --out <folder> [--share 0.999] [--most 2000]
//
// The input is what a run with PS2_IOP_BLOCK_DUMP=<file> wrote: a line a block of the IOP's interpreter (its physical
// place, its size, how often it was entered, its words). The output, <folder>/iop_blocks.cpp, holds a function a block
// and their table (ps2/iop_blocks.hpp); the interpreter calls a block's function where it finds these words at this
// place, and interprets everything else. A function does what the interpreter's block code does (runtime/src/iop/
// cpu.cpp, the labels b_...), with the registers in locals: it must stay that code's twin.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

// (cpu.cpp's Op and decode)
enum Op : std::uint8_t {
    kNop = 0,
    kSll, kSrl, kSra, kSllv, kSrlv, kSrav, kJr, kJalr, kSyscall, kBreak, kMfhi, kMthi, kMflo, kMtlo, kMult, kMultu, kDiv, kDivu,
    kAddu, kSubu, kAnd, kOr, kXor, kNor, kSlt, kSltu,
    kRegimm, kJ, kJal, kBeq, kBne, kBlez, kBgtz, kAddiu, kSlti, kSltiu, kAndi, kOri, kXori, kLui, kCop0,
    kLb, kLh, kLwl, kLw, kLbu, kLhu, kLwr, kSb, kSh, kSwl, kSw, kSwr, kHle, kBad,
};

constexpr std::uint32_t kHleOpcode = 0x3Fu;

Op decode(std::uint32_t w) {
    const unsigned rt = (w >> 16) & 31u, rd = (w >> 11) & 31u;
    Op op = kBad;
    switch (w >> 26) {
    case 0x00: {
        static constexpr Op kSpecial[64] = {
            kSll, kBad, kSrl, kSra, kSllv, kBad, kSrlv, kSrav, kJr, kJalr, kBad, kBad, kSyscall, kBreak, kBad, kNop,
            kMfhi, kMthi, kMflo, kMtlo, kBad, kBad, kBad, kBad, kMult, kMultu, kDiv, kDivu, kBad, kBad, kBad, kBad,
            kAddu, kAddu, kSubu, kSubu, kAnd, kOr, kXor, kNor, kBad, kBad, kSlt, kSltu, kBad, kBad, kBad, kBad,
            kBad, kBad, kBad, kBad, kBad, kBad, kBad, kBad, kBad, kBad, kBad, kBad, kBad, kBad, kBad, kBad};
        op = kSpecial[w & 63u];
        const bool to_rd = (op >= kSll && op <= kSrav) || op == kMfhi || op == kMflo || (op >= kAddu && op <= kSltu);
        if (to_rd && rd == 0) op = kNop;
        break;
    }
    case 0x01: op = kRegimm; break;
    case 0x02: op = kJ; break;
    case 0x03: op = kJal; break;
    case 0x04: op = kBeq; break;
    case 0x05: op = kBne; break;
    case 0x06: op = kBlez; break;
    case 0x07: op = kBgtz; break;
    case 0x08: case 0x09: op = rt ? kAddiu : kNop; break;
    case 0x0A: op = rt ? kSlti : kNop; break;
    case 0x0B: op = rt ? kSltiu : kNop; break;
    case 0x0C: op = rt ? kAndi : kNop; break;
    case 0x0D: op = rt ? kOri : kNop; break;
    case 0x0E: op = rt ? kXori : kNop; break;
    case 0x0F: op = rt ? kLui : kNop; break;
    case 0x10: op = kCop0; break;
    case 0x20: op = kLb; break;
    case 0x21: op = kLh; break;
    case 0x22: op = kLwl; break;
    case 0x23: op = kLw; break;
    case 0x24: op = kLbu; break;
    case 0x25: op = kLhu; break;
    case 0x26: op = kLwr; break;
    case 0x28: op = kSb; break;
    case 0x29: op = kSh; break;
    case 0x2A: op = kSwl; break;
    case 0x2B: op = kSw; break;
    case 0x2E: op = kSwr; break;
    case 0x2F: op = kNop; break;
    case kHleOpcode: op = kHle; break;
    default: break;
    }
    return op;
}

bool in_block(Op op) { return op != kSyscall && op != kBreak && op != kCop0 && op != kHle && op != kBad; }

struct Block {
    std::uint32_t p = 0;
    std::vector<std::uint32_t> words;
    std::uint64_t runs = 0;
};

// registers 1 to 31, then hi and lo
constexpr unsigned kHi = 32, kLo = 33, kRegs = 34;

std::string name(unsigned reg) {
    if (reg == 0) return "0u";
    if (reg == kHi) return "hi";
    if (reg == kLo) return "lo";
    return std::format("x{}", reg);
}

struct Uses {
    unsigned reads[2] = {0, 0}, writes[2] = {0, 0};
    unsigned nr = 0, nw = 0;
    void read(unsigned reg) {
        if (reg) reads[nr++] = reg;
    }
    void write(unsigned reg) {
        if (reg) writes[nw++] = reg;
    }
};

Uses uses(std::uint32_t w) {
    const Op op = decode(w);
    const unsigned rs = (w >> 21) & 31u, rt = (w >> 16) & 31u, rd = (w >> 11) & 31u;
    Uses u;
    switch (op) {
    case kSll: case kSrl: case kSra: u.read(rt); u.write(rd); break;
    case kSllv: case kSrlv: case kSrav: u.read(rt); u.read(rs); u.write(rd); break;
    case kJr: u.read(rs); break;
    case kJalr: u.read(rs); u.write(rd); break;
    case kMfhi: u.read(kHi); u.write(rd); break;
    case kMflo: u.read(kLo); u.write(rd); break;
    case kMthi: u.read(rs); u.write(kHi); break;
    case kMtlo: u.read(rs); u.write(kLo); break;
    case kMult: case kMultu: case kDiv: case kDivu: u.read(rs); u.read(rt); u.write(kHi); u.write(kLo); break;
    case kAddu: case kSubu: case kAnd: case kOr: case kXor: case kNor: case kSlt: case kSltu: u.read(rs); u.read(rt); u.write(rd); break;
    case kRegimm: u.read(rs); if ((rt & 0x1Eu) == 0x10u) u.write(31); break;
    case kJal: u.write(31); break;
    case kBeq: case kBne: u.read(rs); u.read(rt); break;
    case kBlez: case kBgtz: u.read(rs); break;
    case kAddiu: case kSlti: case kSltiu: case kAndi: case kOri: case kXori: u.read(rs); u.write(rt); break;
    case kLui: u.write(rt); break;
    case kLb: case kLh: case kLw: case kLbu: case kLhu: u.read(rs); u.write(rt); break;
    case kLwl: case kLwr: u.read(rs); u.read(rt); u.write(rt); break;
    case kSb: case kSh: case kSw: case kSwl: case kSwr: u.read(rs); u.read(rt); break;
    default: break;
    }
    return u;
}

std::string hex(std::uint32_t v) { return std::format("0x{:08X}u", v); }

// One block's function. Empty: a block this cannot make (it holds an instruction no block has).
std::string function(const Block &b, const std::string &id) {
    const auto n = static_cast<unsigned>(b.words.size());
    for (const std::uint32_t w : b.words)
        if (!in_block(decode(w))) return {};
    // the registers read before the block writes them come from the Cpu first; the ones it writes go back
    bool loaded[kRegs] = {}, written[kRegs] = {};
    for (const std::uint32_t w : b.words) {
        const Uses u = uses(w);
        for (unsigned i = 0; i < u.nr; ++i)
            if (!written[u.reads[i]]) loaded[u.reads[i]] = true;
        for (unsigned i = 0; i < u.nw; ++i) written[u.writes[i]] = true;
    }
    std::string out = std::format("// {} instructions at {:08X}\nstatic std::uint64_t {}(std::uint32_t *r, std::uint32_t base, std::uint32_t next) {{\n", n, b.p, id);
    out += "    (void)base;\n";
    for (unsigned reg = 1; reg < kRegs; ++reg) {
        if (loaded[reg]) out += std::format("    std::uint32_t {} = r[{}];\n", name(reg), reg);
        else if (written[reg]) out += std::format("    std::uint32_t {};\n", name(reg));
    }
    bool dirty[kRegs] = {};
    const auto back = [&] {
        std::string s;
        for (unsigned reg = 1; reg < kRegs; ++reg)
            if (dirty[reg]) s += std::format("r[{}] = {}; ", reg, name(reg));
        return s;
    };
    const auto leave = [&](unsigned i) { return std::format("{{ {}return (std::uint64_t{{next}} << 32) | {}u; }}", back(), i); };
    for (unsigned i = 0; i < n; ++i) {
        const std::uint32_t w = b.words[i];
        const Op op = decode(w);
        const unsigned rs = (w >> 21) & 31u, rt = (w >> 16) & 31u, rd = (w >> 11) & 31u, sa = (w >> 6) & 31u;
        const std::string S = name(rs), T = name(rt), D = name(rd);
        const std::uint32_t simm = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(w & 0xFFFFu)));
        const std::uint32_t imm = w & 0xFFFFu;
        const std::string here = std::format("(base + {}u)", i * 4u);
        const std::string address = simm ? std::format("({} + {})", S, hex(simm)) : S;
        std::string line;
        const auto load = [&](const char *type, const char *widen, unsigned size) {
            (void)size;
            line = std::format("{{ const std::uint32_t p = {} & 0x1FFFFFFFu; if (p >= 0x00800000u) [[unlikely]] {} ", address, leave(i));
            if (rt) line += std::format("{} = static_cast<std::uint32_t>(static_cast<{}>(ps2::load<{}>(g_ram + (p & kRamMask)))); ", T, widen, type);
            line += "}";
        };
        const auto store = [&](const char *type, unsigned size) {
            line = std::format("{{ const std::uint32_t p = {} & 0x1FFFFFFFu; if (!store_plain(p, {}u, {}, {}u)) [[unlikely]] {} ", address, size, hex(b.p), n * 4u, leave(i));
            line += std::format("ps2::store_at(g_ram, p & kRamMask, static_cast<{}>({})); stored(p, {}u); }}", type, T, size);
        };
        switch (op) {
        case kNop: break;
        case kSll: line = std::format("{} = {} << {}u;", D, T, sa); break;
        case kSrl: line = std::format("{} = {} >> {}u;", D, T, sa); break;
        case kSra: line = std::format("{} = static_cast<std::uint32_t>(static_cast<std::int32_t>({}) >> {}u);", D, T, sa); break;
        case kSllv: line = std::format("{} = {} << ({} & 31u);", D, T, S); break;
        case kSrlv: line = std::format("{} = {} >> ({} & 31u);", D, T, S); break;
        case kSrav: line = std::format("{} = static_cast<std::uint32_t>(static_cast<std::int32_t>({}) >> ({} & 31u));", D, T, S); break;
        case kJr: line = std::format("next = {};", S); break;
        case kJalr:
            if (rd) line = std::format("{{ const std::uint32_t t = {}; {} = {} + 8u; next = t; }}", S, D, here);
            else line = std::format("next = {};", S);
            break;
        case kMfhi: line = std::format("{} = hi;", D); break;
        case kMflo: line = std::format("{} = lo;", D); break;
        case kMthi: line = std::format("hi = {};", S); break;
        case kMtlo: line = std::format("lo = {};", S); break;
        case kMult:
            line = std::format("{{ const std::int64_t m = static_cast<std::int64_t>(static_cast<std::int32_t>({})) * static_cast<std::int32_t>({}); lo = static_cast<std::uint32_t>(m); "
                               "hi = static_cast<std::uint32_t>(static_cast<std::uint64_t>(m) >> 32); }}", S, T);
            break;
        case kMultu:
            line = std::format("{{ const std::uint64_t m = static_cast<std::uint64_t>({}) * {}; lo = static_cast<std::uint32_t>(m); hi = static_cast<std::uint32_t>(m >> 32); }}", S, T);
            break;
        case kDiv:
            line = std::format("{{ const auto a = static_cast<std::int32_t>({}), q = static_cast<std::int32_t>({}); "
                               "if (q == 0) {{ lo = a < 0 ? 1u : 0xFFFFFFFFu; hi = static_cast<std::uint32_t>(a); }} "
                               "else if (a == INT32_MIN && q == -1) {{ lo = static_cast<std::uint32_t>(INT32_MIN); hi = 0; }} "
                               "else {{ lo = static_cast<std::uint32_t>(a / q); hi = static_cast<std::uint32_t>(a % q); }} }}", S, T);
            break;
        case kDivu:
            line = std::format("{{ const std::uint32_t a = {}, q = {}; if (q == 0) {{ lo = 0xFFFFFFFFu; hi = a; }} else {{ lo = a / q; hi = a % q; }} }}", S, T);
            break;
        case kAddu: line = std::format("{} = {} + {};", D, S, T); break;
        case kSubu: line = std::format("{} = {} - {};", D, S, T); break;
        case kAnd: line = std::format("{} = {} & {};", D, S, T); break;
        case kOr: line = std::format("{} = {} | {};", D, S, T); break;
        case kXor: line = std::format("{} = {} ^ {};", D, S, T); break;
        case kNor: line = std::format("{} = ~({} | {});", D, S, T); break;
        case kSlt: line = std::format("{} = static_cast<std::int32_t>({}) < static_cast<std::int32_t>({});", D, S, T); break;
        case kSltu: line = std::format("{} = {} < {};", D, S, T); break;
        case kRegimm: {
            const char *test = (rt & 1u) ? ">= 0" : "< 0";
            line = std::format("{{ const bool taken = static_cast<std::int32_t>({}) {}; ", S, test);
            if ((rt & 0x1Eu) == 0x10u) line += std::format("x31 = {} + 8u; ", here);
            line += std::format("if (taken) next = {} + {}; }}", here, hex(4u + (simm << 2)));
            break;
        }
        case kJ: line = std::format("next = (base & 0xF0000000u) | {};", hex((w & 0x03FFFFFFu) << 2)); break;
        case kJal: line = std::format("x31 = {} + 8u; next = (base & 0xF0000000u) | {};", here, hex((w & 0x03FFFFFFu) << 2)); break;
        case kBeq: line = std::format("if ({} == {}) next = {} + {};", S, T, here, hex(4u + (simm << 2))); break;
        case kBne: line = std::format("if ({} != {}) next = {} + {};", S, T, here, hex(4u + (simm << 2))); break;
        case kBlez: line = std::format("if (static_cast<std::int32_t>({}) <= 0) next = {} + {};", S, here, hex(4u + (simm << 2))); break;
        case kBgtz: line = std::format("if (static_cast<std::int32_t>({}) > 0) next = {} + {};", S, here, hex(4u + (simm << 2))); break;
        case kAddiu: line = std::format("{} = {} + {};", T, S, hex(simm)); break;
        case kSlti: line = std::format("{} = static_cast<std::int32_t>({}) < static_cast<std::int32_t>({});", T, S, hex(simm)); break;
        case kSltiu: line = std::format("{} = {} < {};", T, S, hex(simm)); break;
        case kAndi: line = std::format("{} = {} & {};", T, S, hex(imm)); break;
        case kOri: line = std::format("{} = {} | {};", T, S, hex(imm)); break;
        case kXori: line = std::format("{} = {} ^ {};", T, S, hex(imm)); break;
        case kLui: line = std::format("{} = {};", T, hex(w << 16)); break;
        case kLb: load("std::uint8_t", "std::int8_t", 1); break;
        case kLh: load("std::uint16_t", "std::int16_t", 2); break;
        case kLw: load("std::uint32_t", "std::uint32_t", 4); break;
        case kLbu: load("std::uint8_t", "std::uint8_t", 1); break;
        case kLhu: load("std::uint16_t", "std::uint16_t", 2); break;
        case kLwl:
        case kLwr: {
            const bool left = op == kLwl;
            line = std::format("{{ const std::uint32_t a = {}, shift = {} * 8u, p = (a & ~3u) & 0x1FFFFFFFu; if (p >= 0x00800000u) [[unlikely]] {} ", address,
                               left ? "(3u - (a & 3u))" : "(a & 3u)", leave(i));
            line += "const std::uint32_t mem = ps2::load<std::uint32_t>(g_ram + (p & kRamMask)); ";
            if (rt) {
                if (left) line += std::format("{} = (mem << shift) | (shift ? ({} & ((1u << shift) - 1u)) : 0u); ", T, T);
                else line += std::format("{} = (mem >> shift) | (shift ? ({} & ~(0xFFFFFFFFu >> shift)) : 0u); ", T, T);
            } else {
                line += "(void)mem; (void)shift; ";
            }
            line += "}";
            break;
        }
        case kSb: store("std::uint8_t", 1); break;
        case kSh: store("std::uint16_t", 2); break;
        case kSw: store("std::uint32_t", 4); break;
        case kSwl:
        case kSwr: {
            const bool left = op == kSwl;
            line = std::format("{{ const std::uint32_t a = {}, shift = {} * 8u, p = (a & ~3u) & 0x1FFFFFFFu; if (!store_plain(p, 4u, {}, {}u)) [[unlikely]] {} ", address,
                               left ? "(3u - (a & 3u))" : "(a & 3u)", hex(b.p), n * 4u, leave(i));
            line += "const std::uint32_t mem = ps2::load<std::uint32_t>(g_ram + (p & kRamMask)); ";
            if (left) line += std::format("ps2::store_at(g_ram, p & kRamMask, static_cast<std::uint32_t>(({} >> shift) | (shift ? (mem & ~(0xFFFFFFFFu >> shift)) : 0u))); ", T);
            else line += std::format("ps2::store_at(g_ram, p & kRamMask, static_cast<std::uint32_t>(({} << shift) | (shift ? (mem & ((1u << shift) - 1u)) : 0u))); ", T);
            line += "stored(p, 1u); }";
            break;
        }
        default: return {};
        }
        if (!line.empty()) out += "    " + line + "\n";
        const Uses u = uses(w);
        for (unsigned k = 0; k < u.nw; ++k) dirty[u.writes[k]] = true;
    }
    out += std::format("    {}\n    return (std::uint64_t{{next}} << 32) | {}u;\n}}\n\n", back(), n);
    return out;
}

}

int main(int argc, char **argv) {
    std::vector<std::string> inputs;
    std::string out_dir;
    double share = 0.999;
    std::size_t most = 2000;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--out" && i + 1 < argc) out_dir = argv[++i];
        else if (a == "--share" && i + 1 < argc) share = std::atof(argv[++i]);
        else if (a == "--most" && i + 1 < argc) most = static_cast<std::size_t>(std::atoll(argv[++i]));
        else inputs.push_back(a);
    }
    if (inputs.empty() || out_dir.empty()) {
        std::cerr << "usage: ioprecomp <blocks.txt>... --out <folder> [--share 0.999] [--most 2000]\n";
        return 2;
    }
    // the blocks of every run, one for a place and its words
    std::map<std::pair<std::uint32_t, std::vector<std::uint32_t>>, std::uint64_t> seen;
    for (const std::string &path : inputs) {
        std::ifstream in(path);
        if (!in) {
            std::cerr << "ioprecomp: cannot read " << path << "\n";
            return 1;
        }
        std::string text;
        while (std::getline(in, text)) {
            std::istringstream row(text);
            std::uint32_t p = 0;
            unsigned n = 0;
            std::uint64_t runs = 0;
            row >> std::hex >> p >> std::dec >> n >> runs;
            std::vector<std::uint32_t> words(n);
            row >> std::hex;
            for (std::uint32_t &w : words) row >> w;
            if (!row || n == 0) continue;
            seen[{p, std::move(words)}] += runs;
        }
    }
    std::vector<Block> blocks;
    std::uint64_t all = 0;
    for (auto &[key, runs] : seen) {
        blocks.push_back(Block{key.first, key.second, runs});
        all += runs * key.second.size();
    }
    // the ones that do the most first, up to the share of all instructions asked for
    std::sort(blocks.begin(), blocks.end(), [](const Block &a, const Block &b) {
        const std::uint64_t wa = a.runs * a.words.size(), wb = b.runs * b.words.size();
        return wa != wb ? wa > wb : a.p < b.p;
    });
    std::vector<Block> chosen;
    std::uint64_t covered = 0;
    for (const Block &b : blocks) {
        if (chosen.size() >= most || static_cast<double>(covered) >= share * static_cast<double>(all)) break;
        chosen.push_back(b);
        covered += b.runs * b.words.size();
    }
    std::sort(chosen.begin(), chosen.end(), [](const Block &a, const Block &b) { return a.p != b.p ? a.p < b.p : a.words < b.words; });

    std::string code = "// (ioprecomp wrote this: the IOP's hot blocks, see ps2/iop_blocks.hpp)\n#include \"ps2/iop_blocks.hpp\"\n\n#include <cstdint>\n\n"
                       "namespace {\n\nusing namespace ps2::iop;\nusing namespace ps2::iop::compiled;\n\n";
    std::string table = "const Info kBlocks[] = {\n";
    std::size_t made = 0, instructions = 0;
    std::map<std::uint32_t, unsigned> at_place;
    for (const Block &b : chosen) {
        const std::string id = std::format("b_{:08X}_{}", b.p, at_place[b.p]++);
        const std::string body = function(b, id);
        if (body.empty()) continue;
        code += std::format("const std::uint32_t w_{}[] = {{", id.substr(2));
        for (const std::uint32_t w : b.words) code += hex(w) + ", ";
        code += "};\n";
        code += body;
        table += std::format("    {{{}, {}u, w_{}, &{}}},\n", hex(b.p), b.words.size(), id.substr(2), id);
        ++made;
        instructions += b.words.size();
    }
    table += "};\n\n}\n\n";
    code += table;
    code += std::format("void register_generated_iop() {{ ps2::iop::compiled::add(kBlocks, {}u); }}\n", made);
    const std::string path = out_dir + "/iop_blocks.cpp";
    std::ofstream out(path);
    if (!out) {
        std::cerr << "ioprecomp: cannot write " << path << "\n";
        return 1;
    }
    out << code;
    std::cerr << std::format("ioprecomp: {} blocks ({} instructions) of {} seen, {:.2f} % of the instructions run\n", made, instructions, blocks.size(),
                             all ? 100.0 * static_cast<double>(covered) / static_cast<double>(all) : 0.0);
    return made ? 0 : 1;
}
