// The fast vector unit code generator (`vurecomp --fast`): a recorded VU1 program as C++ that does its arithmetic with the
// host's floats (runtime/include/ps2/vu_fast.hpp says what that keeps and what it gives up). The registers are local
// variables, one float a lane, so the compiler keeps them in the host's registers across a loop. The flags are worked
// out only where an instruction that reads them can see them: the MAC flags of the instruction that is four before a
// reader (the flag pipeline's length), the clip flags as they were four instructions before. Q is the new or the old
// quotient by the same timing analysis the exact generator uses (ps2::vu::q_read_kind).
//
// A program this cannot do (a branch in a delay slot, a status flag read, a Q read whose timing depends on the path,
// an instruction no recorded program of the first title uses) is left to the interpreter: generate_fast returns "".
#include "vufast_gen.hpp"

#include "ps2/vu_ops.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <format>
#include <map>
#include <optional>
#include <regex>
#include <set>

namespace ps2::vurecomp {

namespace {

using namespace ps2::vu;

const char kLane[] = "xyzw";

enum class Op { Nop, Add, Sub, Mul, Madd, Msub, Max, Mini, Opmula, Opmsub, Ftoi, Itof, Abs, Clip, Bad };
enum class Src { Reg, Bc, Q, I };

struct Upper {
    Op op = Op::Nop;
    Src src = Src::Reg;
    bool to_acc = false;
    unsigned dest = 0, ft = 0, fs = 0, fd = 0, bc = 0;
    int fraction = 0;
    bool mac() const { return op == Op::Add || op == Op::Sub || op == Op::Mul || op == Op::Madd || op == Op::Msub || op == Op::Opmula || op == Op::Opmsub; }
    bool reads_q() const { return src == Src::Q && op != Op::Nop; }
    bool reads_acc() const { return op == Op::Madd || op == Op::Msub || op == Op::Opmsub; }
};

Upper decode_upper(std::uint32_t w) {
    Upper u;
    const unsigned op = w & 0x3Fu;
    u.dest = (w >> 21) & 15u;
    u.ft = (w >> 16) & 31u;
    u.fs = (w >> 11) & 31u;
    u.fd = (w >> 6) & 31u;
    u.bc = w & 3u;
    const auto basic = [&](unsigned i) { return std::array<Op, 7>{Op::Add, Op::Sub, Op::Madd, Op::Msub, Op::Max, Op::Mini, Op::Mul}[i]; };
    if (op < 0x1C) {
        u.op = basic(op >> 2);
        u.src = Src::Bc;
        return u;
    }
    switch (op) {
    case 0x1C: u.op = Op::Mul; u.src = Src::Q; return u;
    case 0x1D: u.op = Op::Max; u.src = Src::I; return u;
    case 0x1E: u.op = Op::Mul; u.src = Src::I; return u;
    case 0x1F: u.op = Op::Mini; u.src = Src::I; return u;
    case 0x20: u.op = Op::Add; u.src = Src::Q; return u;
    case 0x21: u.op = Op::Madd; u.src = Src::Q; return u;
    case 0x22: u.op = Op::Add; u.src = Src::I; return u;
    case 0x23: u.op = Op::Madd; u.src = Src::I; return u;
    case 0x24: u.op = Op::Sub; u.src = Src::Q; return u;
    case 0x25: u.op = Op::Msub; u.src = Src::Q; return u;
    case 0x26: u.op = Op::Sub; u.src = Src::I; return u;
    case 0x27: u.op = Op::Msub; u.src = Src::I; return u;
    case 0x28: u.op = Op::Add; return u;
    case 0x29: u.op = Op::Madd; return u;
    case 0x2A: u.op = Op::Mul; return u;
    case 0x2B: u.op = Op::Max; return u;
    case 0x2C: u.op = Op::Sub; return u;
    case 0x2D: u.op = Op::Msub; return u;
    case 0x2E: u.op = Op::Opmsub; u.dest = 14; return u;
    case 0x2F: u.op = Op::Mini; return u;
    default: break;
    }
    if (op < 0x3C) {
        u.op = Op::Bad;
        return u;
    }
    const unsigned ix = ((w >> 4) & 0x7Cu) | (w & 3u);
    u.to_acc = true;
    if (ix < 0x10) {
        u.op = std::array<Op, 4>{Op::Add, Op::Sub, Op::Madd, Op::Msub}[ix >> 2];
        u.src = Src::Bc;
        return u;
    }
    if (ix >= 0x10 && ix <= 0x17) {
        u.to_acc = false;
        u.op = ix < 0x14 ? Op::Itof : Op::Ftoi;
        u.fraction = std::array<int, 4>{0, 4, 12, 15}[ix & 3u];
        u.fd = u.ft;  // the result goes to ft
        return u;
    }
    if (ix >= 0x18 && ix <= 0x1B) {
        u.op = Op::Mul;
        u.src = Src::Bc;
        return u;
    }
    switch (ix) {
    case 0x1C: u.op = Op::Mul; u.src = Src::Q; return u;
    case 0x1D: u.op = Op::Abs; u.to_acc = false; u.fd = u.ft; return u;
    case 0x1E: u.op = Op::Mul; u.src = Src::I; return u;
    case 0x1F: u.op = Op::Clip; u.to_acc = false; return u;
    case 0x20: u.op = Op::Add; u.src = Src::Q; return u;
    case 0x21: u.op = Op::Madd; u.src = Src::Q; return u;
    case 0x22: u.op = Op::Add; u.src = Src::I; return u;
    case 0x23: u.op = Op::Madd; u.src = Src::I; return u;
    case 0x24: u.op = Op::Sub; u.src = Src::Q; return u;
    case 0x25: u.op = Op::Msub; u.src = Src::Q; return u;
    case 0x26: u.op = Op::Sub; u.src = Src::I; return u;
    case 0x27: u.op = Op::Msub; u.src = Src::I; return u;
    case 0x28: u.op = Op::Add; return u;
    case 0x29: u.op = Op::Madd; return u;
    case 0x2A: u.op = Op::Mul; return u;
    case 0x2C: u.op = Op::Sub; return u;
    case 0x2D: u.op = Op::Msub; return u;
    case 0x2E: u.op = Op::Opmula; u.dest = 14; return u;
    case 0x2F: u.op = Op::Nop; u.to_acc = false; return u;
    default: u.op = Op::Bad; return u;
    }
}

std::string vf(unsigned reg, unsigned lane) {
    if (reg == 0) return lane == 3 ? "Real(1.0f)" : "Real(0.0f)";
    return std::format("f{}{}", reg, kLane[lane]);
}
std::string vi(unsigned reg) { return reg ? std::format("i{}", reg) : "0u"; }
std::string label(std::uint32_t pc) { return std::format("L_{:04X}", pc); }

struct Generator {
    const std::vector<std::uint8_t> &code;
    std::uint32_t entry;
    int unit;
    std::uint32_t kMask, kQwords;  // the unit's code memory mask (bytes) and its data memory in quadwords
    std::vector<std::uint32_t> pcs;
    std::set<std::uint32_t> in;
    std::string why;

    std::set<unsigned> vf_used, vf_written, vi_used, vi_written;
    bool acc_used = false, q_used = false, p_used = false, i_used = false, clip_used = false;
    // The lanes of each register that hold a sum or a product made since the code was last entered from elsewhere:
    // stored rounded (stfa). Any other lane may hold bits that are no number (an integer from FTOI, a GIF tag loaded
    // and passed on) and is stored as it is (stf). With floats the two are the same store; with PS2_VU_DOUBLE the
    // first is the cheap one.
    std::array<std::uint8_t, 32> computed{};
    // What is not known where the code is written is kept track of where it runs, for the lanes that are stored
    // without it being known (`tracked`, found by a first pass over the program: a loop written for the unit's
    // pipeline stores what its turn before computed): two bits a lane in k<reg> (0 as it is, 1 a sum or product,
    // 2 FTOI's integer, which n<reg><lane> then holds), set by every instruction that writes the lane, read by stk.
    std::array<std::uint8_t, 32> tracked{}, int_lanes{};
    bool collecting = false;
    std::string kind_update(unsigned reg, unsigned dest, unsigned kind) const {
        const unsigned lanes = collecting ? 0u : (tracked[reg] & dest);
        if (!reg || !lanes) return "";
        std::uint32_t clear = 0, set = 0;
        for (unsigned lane = 0; lane < 4; ++lane)
            if (lanes & (8u >> lane)) {
                clear |= 3u << (lane * 2);
                set |= kind << (lane * 2);
            }
        if (lanes == tracked[reg]) return std::format("k{} = {}u; ", reg, set);
        return std::format("k{0} = (k{0} & ~{1}u) | {2}u; ", reg, clear, set);
    }
    struct {
        unsigned reg = 0, lanes = 0;
        bool sum = false;
    } upper_writes;
    unsigned clip_history = 0;
    std::map<std::uint32_t, std::vector<int>> mac_sources;  // pc of a flag-setting instruction -> the flag variables it feeds
    std::map<int, unsigned> mac_bits;                       // flag variable -> the flag bits its readers look at
    std::map<std::uint32_t, int> mac_reader;                // pc of an FMAND, FMEQ or FMOR -> its flag variable
    std::map<std::uint32_t, unsigned> clip_back;            // pc of a clip flag reader -> how many CLIPs back it reads
    std::map<std::uint32_t, unsigned> hazard_save;          // pc -> the integer register whose value is kept before this instruction
    std::map<std::uint32_t, unsigned> hazard_use;           // pc of a branch -> the integer register it reads the kept value of
    std::set<std::uint32_t> return_points;
    std::set<std::uint32_t> after_e;

    // An address the program hands on (the program counter it leaves, a return address, the place the interpreter goes on
    // at). A VU1 program stands for every copy of its code (ps2::vu::program_key_moved): `sh` is how far the copy that runs
    // is from the one it was made from. The addresses in the registers are the running copy's already.
    std::string addr(std::uint32_t a) const { return unit == 1 ? std::format("(({}u + sh) & {}u)", a, kMask) : std::format("{}u", a); }
    std::uint32_t lo(std::uint32_t pc) const { return load<std::uint32_t>(code.data() + (pc & kMask)); }
    std::uint32_t hi(std::uint32_t pc) const { return load<std::uint32_t>(code.data() + (pc & kMask) + 4); }
    bool immediate(std::uint32_t pc) const { return hi(pc) & 0x80000000u; }
    bool branch_at(std::uint32_t pc) const { return in.count(pc) && !immediate(pc) && is_branch(lo(pc)); }

    // The instructions that can run right before pc. `outside` is set when one of them is not in the program (its entry, a
    // return point of a call: what ran before is another program's).
    std::vector<std::uint32_t> preds(std::uint32_t pc, bool &outside) const {
        std::vector<std::uint32_t> out;
        if (pc == entry || return_points.count(pc)) outside = true;
        const std::uint32_t before = (pc - 8u) & kMask, two = (pc - 16u) & kMask;
        const bool jumped = in.count(two) && !immediate(two) && is_branch(lo(two)) && (is_unconditional(lo(two)) || is_jump_register(lo(two)));
        const bool ended = in.count(two) && (hi(two) & 0x40000000u);
        if (in.count(before) && !jumped && !ended) out.push_back(before);
        else if (!jumped && !ended) outside = true;
        for (std::uint32_t b : pcs)
            if (branch_at(b) && !is_jump_register(lo(b)) && branch_target(lo(b), b, kMask) == pc && in.count((b + 8u) & kMask)) out.push_back((b + 8u) & kMask);
        return out;
    }

    std::optional<std::uint32_t> vi_constant(unsigned reg) const {
        std::optional<std::uint32_t> value;
        for (std::uint32_t pc : pcs) {
            if (vi_written_reg(lo(pc), hi(pc)) != reg) continue;
            const std::uint32_t w = lo(pc);
            if ((w >> 25) != 0x08u || ((w >> 11) & 15u) != 0) return std::nullopt;
            const std::uint32_t imm = ((w >> 10) & 0x7800u) | (w & 0x7FFu);
            if (value && *value != imm) return std::nullopt;
            value = imm;
        }
        return value;
    }

    bool analyse() {
        for (std::uint32_t pc : pcs) {
            if (branch_at(pc)) {
                if (branch_in_delay_slot(code.data(), kMask, pc)) return fail(pc, "a branch in a delay slot");
                if (links(lo(pc))) return_points.insert((pc + 16u) & kMask);
            }
            if (hi(pc) & 0x40000000u) after_e.insert((pc + 8u) & kMask);
        }
        // the MAC flags: each reader's sources, readers that share a source share a variable
        std::vector<std::uint32_t> readers;
        for (std::uint32_t pc : pcs) {
            if (immediate(pc)) continue;
            const std::uint32_t op = lo(pc) >> 25;
            if (op == 0x18 || op == 0x1A || op == 0x1B) readers.push_back(pc);
            if (op == 0x14 || op == 0x15 || op == 0x16 || op == 0x17) return fail(pc, "a status flag read or write");
            if (op == 0x10 || op == 0x12 || op == 0x13 || op == 0x1C) {
                // the clip flags as they were before the CLIPs of this instruction and the three before it
                unsigned back = 0;
                for (std::uint32_t k = 0; k < 4; ++k) {
                    const std::uint32_t at = (pc - 8u * k) & kMask;
                    if (!in.count(at)) break;
                    if (decode_upper(hi(at)).op == Op::Clip) ++back;
                }
                clip_back[pc] = back;
                clip_history = std::max(clip_history, back);
                clip_used = true;
            }
            if (op == 0x11) clip_used = true;
        }
        std::vector<int> parent(readers.size());
        for (std::size_t i = 0; i < readers.size(); ++i) parent[i] = static_cast<int>(i);
        const auto find = [&](int x) {
            while (parent[x] != x) x = parent[x] = parent[parent[x]];
            return x;
        };
        std::map<std::uint32_t, int> owner;
        std::vector<unsigned> bits(readers.size(), 0);
        for (std::size_t i = 0; i < readers.size(); ++i) {
            const std::uint32_t w = lo(readers[i]);
            const auto mask = (w >> 25) == 0x1Au ? vi_constant((w >> 11) & 15u) : std::nullopt;
            bits[i] = mask ? (*mask & 0xFFu) : 0xFFu;
            // back along every path: three instructions whose flags are not out yet, then the first one that sets flags
            std::set<std::pair<std::uint32_t, unsigned>> seen;
            std::vector<std::pair<std::uint32_t, unsigned>> work{{readers[i], 0}};
            while (!work.empty()) {
                const auto [pc, depth] = work.back();
                work.pop_back();
                if (!seen.insert({pc, std::min(depth, 4u)}).second) continue;
                if (depth >= 4 && decode_upper(hi(pc)).mac()) {
                    if (const auto it = owner.find(pc); it != owner.end()) parent[find(static_cast<int>(i))] = find(it->second);
                    else owner[pc] = static_cast<int>(i);
                    continue;
                }
                bool outside = false;
                for (std::uint32_t before : preds(pc, outside)) work.push_back({before, depth + 1});
            }
        }
        for (std::size_t i = 0; i < readers.size(); ++i) {
            mac_reader[readers[i]] = find(static_cast<int>(i));
            mac_bits[find(static_cast<int>(i))] |= bits[i];
        }
        for (const auto &[pc, reader] : owner) mac_sources[pc].push_back(find(reader));
        // a branch reads an integer register as it was before the instruction right before it wrote it (and before the ones
        // before that, while they wrote the same register): the value is kept where that run of writes begins
        for (std::uint32_t pc : pcs) {
            if (!branch_at(pc)) continue;
            const std::uint32_t before = (pc - 8u) & kMask;
            if (!in.count(before)) continue;
            const unsigned reg = vi_written_reg(lo(before), hi(before));
            if (!reg || branch_delay_exempt(lo(before))) continue;
            const std::uint32_t w = lo(pc), op = w >> 25;
            const unsigned it = (w >> 16) & 15u, is = (w >> 11) & 15u;
            const bool reads = op == 0x24 || op == 0x25 ? is == reg : (op == 0x28 || op == 0x29) ? (it == reg || is == reg) : op >= 0x2C ? is == reg : false;
            if (!reads) continue;
            std::uint32_t first = before;
            for (int k = 0; k < 3; ++k) {
                const std::uint32_t earlier = (first - 8u) & kMask;
                if (!in.count(earlier) || vi_written_reg(lo(earlier), hi(earlier)) != reg || branch_delay_exempt(lo(earlier))) break;
                first = earlier;
            }
            if (hazard_save.count(first) && hazard_save[first] != reg) return fail(pc, "two kept integer registers at one instruction");
            hazard_save[first] = reg;
            hazard_use[pc] = reg;
        }
        return true;
    }

    bool fail(std::uint32_t pc, const char *what) {
        why = std::format("{} at {:04X}", what, pc);
        return false;
    }

    // ---- one instruction -------------------------------------------------------------------------------------------

    std::string second(const Upper &u, unsigned lane, std::uint32_t pc) {
        switch (u.src) {
        case Src::Reg: return vf(u.ft, lane);
        case Src::Bc: return vf(u.ft, u.bc);
        case Src::I: i_used = true; return "I";
        default: {
            q_used = true;
            const QRead kind = q_read_kind(code.data(), kMask, pcs, entry, pc);
            if (kind == kQDynamic) why = std::format("a Q read whose timing depends on the path at {:04X}", pc);
            return kind == kQOld ? "qp" : "q";
        }
        }
    }

    void use_vf(unsigned reg, bool write) {
        if (!reg) return;
        vf_used.insert(reg);
        if (write) vf_written.insert(reg);
    }
    void use_vi(unsigned reg, bool write) {
        if (!reg) return;
        vi_used.insert(reg);
        if (write) vi_written.insert(reg);
    }

    // The upper instruction in two parts: its results into temporaries (before the lower instruction runs: both read the
    // registers as they were), and the temporaries into the registers (after it: the upper instruction's write wins).
    void upper(std::uint32_t pc, std::string &before, std::string &after) {
        const Upper u = decode_upper(hi(pc));
        if (u.op == Op::Nop) return;
        if (u.op == Op::Bad) {
            why = std::format("an upper instruction the generator does not know at {:04X}", pc);
            return;
        }
        if (u.op == Op::Clip) {
            use_vf(u.fs, false);
            use_vf(u.ft, false);
            clip_used = true;
            before += std::format("const std::uint32_t cb = clip_bits({}, {}, {}, {}); ", vf(u.fs, 0), vf(u.fs, 1), vf(u.fs, 2), vf(u.ft, 3));
            for (unsigned k = clip_history; k > 1; --k) after += std::format("clip{} = clip{}; ", k, k - 1);
            if (clip_history) after += "clip1 = clip; ";
            after += "clip = ((clip << 6) | cb) & 0xFFFFFFu; ";
            return;
        }
        use_vf(u.fs, false);
        if (u.src == Src::Reg || u.src == Src::Bc)
            if (u.op != Op::Ftoi && u.op != Op::Itof && u.op != Op::Abs) use_vf(u.ft, false);
        if (u.to_acc || u.reads_acc()) acc_used = true;
        if (!u.to_acc) use_vf(u.fd, true);
        const auto acc = [](unsigned lane) { return std::format("a{}", kLane[lane]); };
        std::string flags_zero, flags_sign;
        for (unsigned lane = 0; lane < 4; ++lane) {
            if (!(u.dest & (8u >> lane))) continue;
            std::string value;
            const std::string a = vf(u.fs, lane);
            switch (u.op) {
            case Op::Add: value = std::format("{} + {}", a, second(u, lane, pc)); break;
            case Op::Sub: value = std::format("{} - {}", a, second(u, lane, pc)); break;
            case Op::Mul: value = std::format("{} * {}", a, second(u, lane, pc)); break;
            case Op::Madd: value = std::format("{} + {} * {}", acc(lane), a, second(u, lane, pc)); break;
            case Op::Msub: value = std::format("{} - {} * {}", acc(lane), a, second(u, lane, pc)); break;
            case Op::Max: value = std::format("vmax({}, {})", a, second(u, lane, pc)); break;
            case Op::Mini: value = std::format("vmin({}, {})", a, second(u, lane, pc)); break;
            case Op::Opmula: value = std::format("{} * {}", vf(u.fs, (lane + 1) % 3), vf(u.ft, (lane + 2) % 3)); break;
            case Op::Opmsub: value = std::format("{} - {} * {}", acc(lane), vf(u.fs, (lane + 1) % 3), vf(u.ft, (lane + 2) % 3)); break;
            case Op::Ftoi:
                if (u.fd) int_lanes[u.fd] |= static_cast<std::uint8_t>(8u >> lane);
                if (!collecting && u.fd && (tracked[u.fd] & (8u >> lane))) {
                    before += std::format("std::uint32_t w{}; ", kLane[lane]);
                    value = std::format("ftoi_both({}, {}.0f, w{})", a, 1u << u.fraction, kLane[lane]);
                    after += std::format("n{}{} = w{}; ", u.fd, kLane[lane], kLane[lane]);
                } else {
                    value = std::format("ftoi({}, {}.0f)", a, 1u << u.fraction);
                }
                break;
            case Op::Itof: value = std::format("itof({}, {})", a, std::array<const char *, 16>{"1.0f", "", "", "", "0.0625f", "", "", "", "", "", "", "", "0.000244140625f", "", "", "3.0517578125e-05f"}[u.fraction]); break;
            case Op::Abs: value = std::format("magnitude({})", a); break;
            default: break;
            }
            before += std::format("const Real u{} = {}; ", kLane[lane], value);
            const std::string target = u.to_acc ? acc(lane) : (u.fd ? vf(u.fd, lane) : std::string());
            if (!target.empty()) after += std::format("{} = u{}; ", target, kLane[lane]);
            flags_zero += std::format(" | (zero_flag(u{}) << {})", kLane[lane], 3 - lane);
            flags_sign += std::format(" | (negative_flag(u{}) << {})", kLane[lane], 7 - lane);
        }
        if (!u.to_acc && u.fd) {
            // (a sum or a product is a number of its own; anything else may be bits carried along: see store_lanes)
            const bool sum = u.op == Op::Add || u.op == Op::Sub || u.op == Op::Mul || u.op == Op::Madd || u.op == Op::Msub || u.op == Op::Opmsub || u.op == Op::Itof;
            upper_writes = {u.fd, u.dest, sum};
            after += kind_update(u.fd, u.dest, sum ? 1u : u.op == Op::Ftoi ? 2u : 0u);
        }
        if (const auto it = mac_sources.find(pc); it != mac_sources.end() && u.mac()) {
            std::set<int> variables(it->second.begin(), it->second.end());
            for (int variable : variables) {
                const unsigned bits = mac_bits[variable];
                after += std::format("m{} = 0u{}{}; ", variable, (bits & 0x0Fu) ? flags_zero : "", (bits & 0xF0u) ? flags_sign : "");
            }
        }
    }

    std::string address(unsigned reg, std::int32_t imm) {
        if (!reg) return std::format("{}u", (static_cast<std::uint32_t>(imm) & (kQwords - 1)) * 16u);
        if (!imm) return std::format("(({} & {}u) * 16u)", vi(reg), kQwords - 1);
        return std::format("((({} + {}u) & {}u) * 16u)", vi(reg), static_cast<std::uint32_t>(imm) & 0xFFFFu, kQwords - 1);
    }

    // The lower instruction. `taken` gets what a branch decides (run after its delay slot).
    std::string lower(std::uint32_t pc, std::string &taken) {
        const std::uint32_t w = lo(pc);
        if (immediate(pc)) {
            i_used = true;
            return std::format("I = from_bits(0x{:08X}u); ", w);
        }
        const std::uint32_t op = w >> 25;
        const unsigned dest = (w >> 21) & 15u, ft = (w >> 16) & 31u, fs = (w >> 11) & 31u;
        const unsigned it = ft & 15u, is = fs & 15u, id = (w >> 6) & 15u;
        const std::int32_t imm11 = static_cast<std::int32_t>(w << 21) >> 21;
        const std::uint32_t imm15 = ((w >> 10) & 0x7800u) | (w & 0x7FFu);
        const std::uint32_t target = branch_target(w, pc, kMask);
        std::string out;
        const auto set = [&](unsigned reg, const std::string &value) {
            if (!reg) return std::string();
            use_vi(reg, true);
            return std::format("{} = ({}) & 0xFFFFu; ", vi(reg), value);
        };
        // what a branch compares: the value kept before the writes right before it, when that is the rule
        const auto seen = [&](unsigned reg) {
            use_vi(reg, false);
            const auto h = hazard_use.find(pc);
            return h != hazard_use.end() && h->second == reg ? std::format("h{}", reg) : vi(reg);
        };
        const auto signed16 = [&](unsigned reg) { return std::format("static_cast<std::int16_t>({})", seen(reg)); };
        const auto load_lanes = [&](unsigned reg, const std::string &at) {
            if (!reg) return std::string();
            use_vf(reg, true);
            computed[reg] &= static_cast<std::uint8_t>(~dest);
            std::string s = std::format("{{ const std::uint8_t *at_ = mem + {}; ", at);
            // (a lane that is stored again as it is, a tag or a header passed on, also keeps the word it was loaded
            // from, and is stored from that: kind 2, as FTOI's integers)
            for (unsigned lane = 0; lane < 4; ++lane)
                if (dest & (8u >> lane)) {
                    s += std::format("{} = ldf(at_ + {}); ", vf(reg, lane), lane * 4);
                    int_lanes[reg] |= static_cast<std::uint8_t>(8u >> lane);
                    if (!collecting && (tracked[reg] & (8u >> lane))) s += std::format("n{}{} = ldw(at_ + {}); ", reg, kLane[lane], lane * 4);
                }
            return s + "} " + kind_update(reg, dest, 2);
        };
        const auto store_lanes = [&](unsigned reg, const std::string &at) {
            use_vf(reg, false);
            std::string s = std::format("{{ std::uint8_t *at_ = mem + {}; ", at);
            for (unsigned lane = 0; lane < 4; ++lane)
                if (dest & (8u >> lane)) {
                    const std::uint8_t bit = static_cast<std::uint8_t>(8u >> lane);
                    if (!reg || (computed[reg] & bit)) {
                        s += std::format("stfa(at_ + {}, {}); ", lane * 4, vf(reg, lane));
                    } else if (collecting) {
                        tracked[reg] |= bit;
                    } else {
                        s += std::format("stk(at_ + {}, {}, (k{} >> {}) & 3u, {}); ", lane * 4, vf(reg, lane), reg, lane * 2,
                                         (int_lanes[reg] & bit) ? std::format("n{}{}", reg, kLane[lane]) : std::string("0u"));
                    }
                }
            return s + "} ";
        };
        const auto first_lane = [&] {
            for (unsigned lane = 0; lane < 4; ++lane)
                if (dest & (8u >> lane)) return lane;
            return 0u;
        };
        const auto clip_seen = [&] {
            const unsigned back = clip_back[pc];
            return back ? std::format("clip{}", back) : std::string("clip");
        };
        switch (op) {
        case 0x00: use_vi(is, false); return load_lanes(ft, address(is, imm11));
        case 0x01: use_vi(it, false); return store_lanes(fs, address(it, imm11));
        case 0x04:
            use_vi(is, false);
            if (!dest) return "";
            return set(it, std::format("ld16(mem + {} + {}u)", address(is, imm11), first_lane() * 4));
        case 0x05: {
            use_vi(is, false);
            use_vi(it, false);
            std::string s = std::format("{{ std::uint8_t *at_ = mem + {}; ", address(is, imm11));
            for (unsigned lane = 0; lane < 4; ++lane)
                if (dest & (8u >> lane)) s += std::format("st32(at_ + {}, {}); ", lane * 4, vi(it));
            return s + "} ";
        }
        case 0x08: use_vi(is, false); return set(it, std::format("{} + {}u", vi(is), imm15));
        case 0x09: use_vi(is, false); return set(it, std::format("{} - {}u", vi(is), imm15));
        case 0x10: return set(1, std::format("({} & 0xFFFFFFu) == 0x{:06X}u ? 1u : 0u", clip_seen(), w & 0xFFFFFFu));
        case 0x11: return std::format("clip = 0x{:06X}u; ", w & 0xFFFFFFu);
        case 0x12: return set(1, std::format("({} & 0x{:06X}u) ? 1u : 0u", clip_seen(), w & 0xFFFFFFu));
        case 0x13: return set(1, std::format("(({} | 0x{:06X}u) & 0xFFFFFFu) == 0xFFFFFFu ? 1u : 0u", clip_seen(), w & 0xFFFFFFu));
        case 0x18: use_vi(is, false); return set(it, std::format("({} == (m{} & 0xFFFFu)) ? 1u : 0u", vi(is), mac_reader[pc]));
        case 0x1A: use_vi(is, false); return set(it, std::format("{} & m{}", vi(is), mac_reader[pc]));
        case 0x1B: use_vi(is, false); return set(it, std::format("{} | m{}", vi(is), mac_reader[pc]));
        case 0x1C: return set(it, std::format("{} & 0xFFFu", clip_seen()));
        case 0x20: taken = "true"; return "";
        case 0x21: taken = "true"; return set(it, std::format("{} / 8u", addr((pc + 16u) & kMask)));
        case 0x24: taken = "jr"; return std::format("jpc = ({} * 8u) & {}u; ", seen(is), kMask);
        case 0x25: taken = "jr"; return std::format("jpc = ({} * 8u) & {}u; ", seen(is), kMask) + set(it, std::format("{} / 8u", addr((pc + 16u) & kMask)));
        case 0x28: taken = std::format("{} == {}", seen(it), seen(is)); return "";
        case 0x29: taken = std::format("{} != {}", seen(it), seen(is)); return "";
        case 0x2C: taken = std::format("{} < 0", signed16(is)); return "";
        case 0x2D: taken = std::format("{} > 0", signed16(is)); return "";
        case 0x2E: taken = std::format("{} <= 0", signed16(is)); return "";
        case 0x2F: taken = std::format("{} >= 0", signed16(is)); return "";
        case 0x40: break;
        default:
            why = std::format("a lower instruction the generator does not know ({:08X}) at {:04X}", w, pc);
            return "";
        }
        const unsigned funct = w & 63u;
        (void)target;
        if (funct < 0x3C) {
            use_vi(is, false);
            switch (funct) {
            case 0x30: use_vi(it, false); return set(id, std::format("{} + {}", vi(is), vi(it)));
            case 0x31: use_vi(it, false); return set(id, std::format("{} - {}", vi(is), vi(it)));
            case 0x32: return set(it, std::format("{} + {}u", vi(is), static_cast<std::uint32_t>(static_cast<std::int32_t>((w >> 6) << 27) >> 27) & 0xFFFFu));
            case 0x34: use_vi(it, false); return set(id, std::format("{} & {}", vi(is), vi(it)));
            case 0x35: use_vi(it, false); return set(id, std::format("{} | {}", vi(is), vi(it)));
            default:
                why = std::format("a lower instruction the generator does not know ({:08X}) at {:04X}", w, pc);
                return "";
            }
        }
        const unsigned ix = ((w >> 4) & 0x7Cu) | (w & 3u);
        const unsigned fsf = (w >> 21) & 3u, ftf = (w >> 23) & 3u;
        switch (ix) {
        case 0x30: {  // MOVE
            if (!ft) return "";
            use_vf(fs, false);
            use_vf(ft, true);
            computed[ft] &= static_cast<std::uint8_t>(~dest);
            std::string s = "{ ";
            for (unsigned lane = 0; lane < 4; ++lane)
                if (dest & (8u >> lane)) s += std::format("const Real t{} = {}; ", kLane[lane], vf(fs, lane));
            for (unsigned lane = 0; lane < 4; ++lane)
                if (dest & (8u >> lane)) s += std::format("{} = t{}; ", vf(ft, lane), kLane[lane]);
            return s + "} " + kind_update(ft, dest, 0);
        }
        case 0x31: {  // MR32
            if (!ft) return "";
            use_vf(fs, false);
            use_vf(ft, true);
            computed[ft] &= static_cast<std::uint8_t>(~dest);
            std::string s = "{ ";
            for (unsigned lane = 0; lane < 4; ++lane)
                if (dest & (8u >> lane)) s += std::format("const Real t{} = {}; ", kLane[lane], vf(fs, (lane + 1) & 3u));
            for (unsigned lane = 0; lane < 4; ++lane)
                if (dest & (8u >> lane)) s += std::format("{} = t{}; ", vf(ft, lane), kLane[lane]);
            return s + "} " + kind_update(ft, dest, 0);
        }
        case 0x34: use_vi(is, true); return load_lanes(ft, address(is, 0)) + (is ? std::format("{} = ({} + 1u) & 0xFFFFu; ", vi(is), vi(is)) : "");
        case 0x35: use_vi(it, true); return store_lanes(fs, address(it, 0)) + (it ? std::format("{} = ({} + 1u) & 0xFFFFu; ", vi(it), vi(it)) : "");
        case 0x36: use_vi(is, true); return (is ? std::format("{} = ({} - 1u) & 0xFFFFu; ", vi(is), vi(is)) : "") + load_lanes(ft, address(is, 0));
        case 0x37: use_vi(it, true); return (it ? std::format("{} = ({} - 1u) & 0xFFFFu; ", vi(it), vi(it)) : "") + store_lanes(fs, address(it, 0));
        case 0x38: q_used = true; use_vf(fs, false); use_vf(ft, false); return std::format("qp = q; q = div({}, {}); ", vf(fs, fsf), vf(ft, ftf));
        case 0x39: q_used = true; use_vf(ft, false); return std::format("qp = q; q = sqrt_abs({}); ", vf(ft, ftf));
        case 0x3A: q_used = true; use_vf(fs, false); use_vf(ft, false); return std::format("qp = q; q = rsqrt({}, {}); ", vf(fs, fsf), vf(ft, ftf));
        case 0x3B: return "";  // WAITQ
        case 0x3C: use_vf(fs, false); return set(it, std::format("to_bits({})", vf(fs, fsf)));
        case 0x3D: {
            if (!ft) return "";
            use_vi(is, false);
            use_vf(ft, true);
            computed[ft] &= static_cast<std::uint8_t>(~dest);
            std::string s = std::format("{{ const std::uint32_t tw = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>({}))); const Real t = from_bits(tw); ", vi(is));
            for (unsigned lane = 0; lane < 4; ++lane)
                if (dest & (8u >> lane)) {
                    s += std::format("{} = t; ", vf(ft, lane));
                    int_lanes[ft] |= static_cast<std::uint8_t>(8u >> lane);
                    if (!collecting && (tracked[ft] & (8u >> lane))) s += std::format("n{}{} = tw; ", ft, kLane[lane]);
                }
            return s + "} " + kind_update(ft, dest, 2);
        }
        case 0x3E:
            use_vi(is, false);
            if (!dest) return "";
            return set(it, std::format("ld16(mem + {} + {}u)", address(is, 0), first_lane() * 4));
        case 0x3F: {
            use_vi(is, false);
            use_vi(it, false);
            std::string s = std::format("{{ std::uint8_t *at_ = mem + {}; ", address(is, 0));
            for (unsigned lane = 0; lane < 4; ++lane)
                if (dest & (8u >> lane)) s += std::format("st32(at_ + {}, {}); ", lane * 4, vi(it));
            return s + "} ";
        }
        case 0x64: {  // MFP
            if (!ft) return "";
            p_used = true;
            use_vf(ft, true);
            computed[ft] &= static_cast<std::uint8_t>(~dest);
            std::string s;
            for (unsigned lane = 0; lane < 4; ++lane)
                if (dest & (8u >> lane)) s += std::format("{} = p; ", vf(ft, lane));
            return s + kind_update(ft, dest, 0);
        }
        case 0x68: return set(it, unit == 1 ? "ps2::vu::top()" : "0u");
        case 0x69: return set(it, unit == 1 ? "ps2::vu::itop()" : "ps2::vu::itop(0)");
        case 0x6C: use_vi(is, false); return unit == 1 ? std::format("ps2::vu::kick(1, {}); ", vi(is)) : std::string();
        case 0x70: p_used = true; use_vf(fs, false); return std::format("p = {0} * {0} + {1} * {1} + {2} * {2}; ", vf(fs, 0), vf(fs, 1), vf(fs, 2));
        case 0x71: p_used = true; use_vf(fs, false); return std::format("p = recip({0} * {0} + {1} * {1} + {2} * {2}); ", vf(fs, 0), vf(fs, 1), vf(fs, 2));
        case 0x72: p_used = true; use_vf(fs, false); return std::format("p = sqrt_abs({0} * {0} + {1} * {1} + {2} * {2}); ", vf(fs, 0), vf(fs, 1), vf(fs, 2));
        case 0x73: p_used = true; use_vf(fs, false); return std::format("p = rsqrt(Real(1.0f), {0} * {0} + {1} * {1} + {2} * {2}); ", vf(fs, 0), vf(fs, 1), vf(fs, 2));
        case 0x74: p_used = true; use_vf(fs, false); return std::format("p = eatan2({}, {}); ", vf(fs, 1), vf(fs, 0));  // EATANxy
        case 0x75: p_used = true; use_vf(fs, false); return std::format("p = eatan2({}, {}); ", vf(fs, 2), vf(fs, 0));  // EATANxz
        case 0x76: p_used = true; use_vf(fs, false); return std::format("p = {} + {} + {} + {}; ", vf(fs, 0), vf(fs, 1), vf(fs, 2), vf(fs, 3));
        case 0x78: p_used = true; use_vf(fs, false); return std::format("p = sqrt_abs({}); ", vf(fs, fsf));
        case 0x79: p_used = true; use_vf(fs, false); return std::format("p = rsqrt(Real(1.0f), {}); ", vf(fs, fsf));
        case 0x7A: p_used = true; use_vf(fs, false); return std::format("p = recip({}); ", vf(fs, fsf));
        case 0x7B: return "";  // WAITP
        case 0x7C: p_used = true; use_vf(fs, false); return std::format("p = esin({}); ", vf(fs, fsf));  // ESIN
        case 0x7D: p_used = true; use_vf(fs, false); return std::format("p = eatan2({}, Real(1.0f)); ", vf(fs, fsf));  // EATAN
        case 0x7E: p_used = true; use_vf(fs, false); return std::format("p = eexp({}); ", vf(fs, fsf));  // EEXP
        default:
            why = std::format("a lower instruction the generator does not know ({:08X}) at {:04X}", w, pc);
            return "";
        }
    }

    // A game's larger programs call each other, and one is entered again where a call comes back to: what runs then may be a few
    // integer instructions up to the next call, for which all of its vector registers used to be read and written back (Tekken 5's
    // kernel: 132 numbers, three thousand times a second). So where no vector register is needed from the entry to some way out,
    // those instructions are written once more (`light`, labels S_), in front, with the integer registers alone. Where one
    // needs more, the code goes on in the whole program (`full`), which reads the rest first.
    std::set<std::uint32_t> light;
    std::string light_label(std::uint32_t pc) const { return std::format("S_{:04X}", pc); }

    unsigned written_by(std::uint32_t pc) const { return immediate(pc) ? 0u : vi_written_reg(lo(pc), hi(pc)); }

    void light_start(const std::map<std::uint32_t, std::string> &lines) {
        static const std::regex vector("\\b(f\\d+[xyzw]|a[xyzw]|q|qp|p|I|clip\\d*|m\\d+|k\\d+|n\\d+[xyzw])\\b");
        bool leaves = false;
        std::vector<std::uint32_t> work{entry};
        while (!work.empty()) {
            const std::uint32_t pc = work.back();
            work.pop_back();
            if (!in.count(pc)) {
                leaves = true;
                continue;
            }
            if (light.count(pc) || std::regex_search(lines.at(pc), vector)) continue;
            light.insert(pc);
            if (after_e.count(pc)) {
                leaves = true;
                continue;
            }
            const std::uint32_t before = (pc - 8u) & kMask;
            bool goes_on = true;
            if (branch_at(before)) {
                const std::uint32_t w = lo(before);
                if (is_jump_register(w)) {
                    leaves = true;
                    for (std::uint32_t point : return_points)
                        if (in.count(point)) work.push_back(point);
                } else {
                    work.push_back(branch_target(w, before, kMask));
                }
                goes_on = !is_jump_register(w) && !is_unconditional(w);
            }
            if (goes_on) work.push_back((pc + 8u) & kMask);
        }
        if (!leaves || !light.count(entry)) light.clear();
    }

    // An instruction's line, and what follows it: in the whole program, or (`first`) in the light start.
    std::string instruction(std::uint32_t pc, const std::string &line, bool first, std::set<std::uint32_t> &gone_to) {
        const auto to = [&](std::uint32_t target) {
            if (!first) return std::format("goto {};", label(target));
            if (light.count(target)) return std::format("goto {};", light_label(target));
            gone_to.insert(target);
            return std::format("{{ full_at = {}u; goto full; }}", target);
        };
        const char *const jump = first ? "light_jump" : "leave_jump";
        std::string body = std::format("{}: {}\n", first ? light_label(pc) : label(pc), line);
        // what the instruction before this one asked for, now that this one (its delay slot) has run
        if (after_e.count(pc)) body += std::format("    if (ending) goto {};\n", first ? "light_end" : "leave_end");
        const std::uint32_t before_pc = (pc - 8u) & kMask, next = (pc + 8u) & kMask;
        if (branch_at(before_pc)) {
            const std::uint32_t w = lo(before_pc);
            if (is_jump_register(w)) {
                body += unit == 1 ? std::format("    if (tj) {{ tj = false; switch ((jpc - sh) & {}u) {{", kMask) : std::string("    if (tj) { tj = false; switch (jpc) {");
                for (std::uint32_t point : return_points)
                    if (in.count(point)) body += std::format(" case {}u: {}", point, to(point));
                body += std::format(" default: goto {}; }} }}\n", jump);
            } else {
                const std::uint32_t target = branch_target(w, before_pc, kMask);
                if (in.count(target)) body += std::format("    if (t{:04X}) {{ t{:04X} = false; {} }}\n", before_pc, before_pc, to(target));
                else body += std::format("    if (t{:04X}) {{ jpc = {}; goto {}; }}\n", before_pc, addr(target), jump);
            }
        }
        // the code goes on elsewhere (after an unconditional jump's delay slot nothing falls through: unreachable then)
        if (!in.count(next)) body += std::format("    jpc = {}; goto {};\n", addr(next), jump);
        else if (first) body += std::format("    {}\n", to(next));
        return body;
    }

    std::string run(const std::string &name) {
        if (!analyse()) return "";
        std::string body;
        std::map<std::uint32_t, std::string> lines;
        std::vector<std::string> branch_flags;
        for (int pass = 0; pass < 2; ++pass) {
        // (the first pass only finds the lanes that are stored without their kind being known: `tracked`)
        collecting = pass == 0;
        body.clear();
        branch_flags.clear();
        computed.fill(0);
        // where the code can be entered from elsewhere: nothing is known there of what the registers hold
        std::set<std::uint32_t> joins(return_points.begin(), return_points.end());
        joins.insert(entry);
        for (std::uint32_t pc : pcs)
            if (branch_at(pc) && !is_jump_register(lo(pc))) joins.insert(branch_target(lo(pc), pc, kMask));
        for (std::uint32_t pc : pcs) {
            std::string before, after, taken;
            if (joins.count(pc)) computed.fill(0);
            upper_writes = {};
            upper(pc, before, after);
            const std::string low = lower(pc, taken);
            if (upper_writes.reg) {  // (after the lower instruction: the upper one's write is the one that stays)
                if (upper_writes.sum) computed[upper_writes.reg] |= static_cast<std::uint8_t>(upper_writes.lanes);
                else computed[upper_writes.reg] &= static_cast<std::uint8_t>(~upper_writes.lanes);
            }
            if (!why.empty()) return "";
            std::string line = "{ ";
            if (const auto h = hazard_save.find(pc); h != hazard_save.end()) {
                use_vi(h->second, false);
                line += std::format("h{} = {}; ", h->second, vi(h->second));
            }
            line += before + low + after;
            if (hi(pc) & 0x40000000u) line += std::format("ending = true; tpc = {}; ", addr((pc + 16u) & kMask));
            if (taken == "true") line += std::format("t{:04X} = true; ", pc);
            else if (taken == "jr") line += "tj = true; ";
            else if (!taken.empty()) line += std::format("t{:04X} = {}; ", pc, taken);
            if (!taken.empty() && taken != "jr") branch_flags.push_back(std::format("t{:04X}", pc));
            line += "}";
            lines[pc] = line;
        }
        }
        light_start(lines);
        std::string front;
        std::set<std::uint32_t> gone_to;  // the instructions the light start hands over at
        if (!light.empty()) {
            for (std::uint32_t pc : light) front += instruction(pc, lines[pc], true, gone_to);
        }
        for (std::uint32_t pc : pcs) body += instruction(pc, lines[pc], false, gone_to);
        std::string text = std::format("void {}(Vu0Regs &r, std::uint8_t *mem) {{\n", name);
        if (light.empty()) text += std::format("    enter{}(r);\n", unit);
        if (unit == 1) text += std::format("    const std::uint32_t sh = (vu::entry() - {}u) & {}u;\n    (void)sh;\n", entry & kMask, kMask);
        // (the light start's own integer registers; the others are read with the rest)
        std::set<unsigned> vi_light, vi_light_written;
        for (std::uint32_t pc : light) {
            static const std::regex integer("\\bi(\\d+)\\b");
            for (std::sregex_iterator it(lines[pc].begin(), lines[pc].end(), integer), end; it != end; ++it) vi_light.insert(static_cast<unsigned>(std::stoul((*it)[1].str())));
            if (const unsigned reg = written_by(pc)) vi_light_written.insert(reg);
        }
        std::set<unsigned> kept;
        for (const auto &[pc, reg] : hazard_save) kept.insert(reg);
        std::string flags;
        for (const std::string &flag : branch_flags) flags += std::format("    bool {} = false;\n", flag);
        flags += "    bool tj = false, ending = false;\n    std::uint32_t jpc = 0, tpc = 0;\n    (void)tj; (void)ending; (void)jpc; (void)tpc; (void)mem;\n";
        const auto integers = [&](const std::set<unsigned> &which) {
            std::string s;
            for (unsigned reg : which) s += std::format("    r.vi[{0}] = static_cast<std::uint16_t>(i{0});\n", reg);
            return s;
        };
        if (!light.empty()) {
            for (unsigned reg : vi_used) text += vi_light.count(reg) ? std::format("    std::uint32_t i{0} = r.vi[{0}];\n", reg) : std::format("    std::uint32_t i{};\n", reg);
            for (unsigned reg : kept) text += std::format("    std::uint32_t h{0} = r.vi[{0}];\n", reg);
            text += flags + "    std::uint32_t full_at = 0;\n" + std::format("    goto {};\n", light_label(entry)) + front;
            text += "light_end:\n" + integers(vi_light_written) + "    r.tpc = tpc;\n    return;\n";
            text += "light_jump:\n" + integers(vi_light_written) + std::format("    ps2::vu::interpret({}, jpc);\n    return;\n", unit);
            text += std::format("full: {{\n    enter{}(r);\n", unit);
            for (unsigned reg : vi_used)
                if (!vi_light.count(reg)) text += std::format("    i{0} = r.vi[{0}];\n", reg);
        }
        for (unsigned reg : vf_used)
            text += std::format("    Real f{0}x = in{1}(r, {0}, 0), f{0}y = in{1}(r, {0}, 1), f{0}z = in{1}(r, {0}, 2), f{0}w = in{1}(r, {0}, 3);\n", reg, unit);
        if (acc_used) text += std::format("    Real ax = in{0}(r, 32, 0), ay = in{0}(r, 32, 1), az = in{0}(r, 32, 2), aw = in{0}(r, 32, 3);\n", unit);
        if (q_used) text += "    Real q = from_bits(r.q), qp = q;\n";
        if (p_used) text += "    Real p = from_bits(r.p);\n";
        if (i_used) text += "    Real I = from_bits(r.i);\n";
        if (light.empty()) {
            for (unsigned reg : vi_used) text += std::format("    std::uint32_t i{0} = r.vi[{0}];\n", reg);
            for (unsigned reg : kept) text += std::format("    std::uint32_t h{0} = i{0};\n", reg);
        }
        if (clip_used) {
            text += "    std::uint32_t clip = r.clip;\n";
            for (unsigned k = 1; k <= clip_history; ++k) text += std::format("    std::uint32_t clip{} = clip;\n", k);
        }
        for (unsigned reg = 1; reg < 32; ++reg) {
            if (!tracked[reg]) continue;
            text += std::format("    std::uint32_t k{} = 0;\n", reg);
            for (unsigned lane = 0; lane < 4; ++lane)
                if (tracked[reg] & int_lanes[reg] & (8u >> lane)) text += std::format("    std::uint32_t n{}{} = 0;\n", reg, kLane[lane]);
        }
        for (const auto &[variable, bits] : mac_bits) text += std::format("    std::uint32_t m{} = r.mac;\n", variable);
        if (light.empty()) {
            text += flags + std::format("    goto {};\n", label(entry));
        } else {
            text += "    switch (full_at) {";
            for (std::uint32_t point : gone_to) text += std::format(" case {}u: goto {};", point, label(point));
            text += " default: break; }\n";
        }
        text += body;
        std::string save;
        for (unsigned reg : vf_written)
            save += std::format("    out{1}(r, {0}, 0, f{0}x); out{1}(r, {0}, 1, f{0}y); out{1}(r, {0}, 2, f{0}z); out{1}(r, {0}, 3, f{0}w);\n", reg, unit);
        if (acc_used) save += std::format("    out{0}(r, 32, 0, ax); out{0}(r, 32, 1, ay); out{0}(r, 32, 2, az); out{0}(r, 32, 3, aw);\n", unit);
        if (q_used) save += "    r.q = to_bits(q);\n";
        if (p_used) save += "    r.p = to_bits(p);\n";
        if (i_used) save += "    r.i = to_bits(I);\n";
        save += integers(vi_written);
        if (clip_used) save += "    r.clip = clip;\n";
        text += "    goto leave_end;\nleave_end:\n" + save + "    r.tpc = tpc;\n    return;\n";
        text += "leave_jump:\n" + save + std::format("    ps2::vu::interpret({}, jpc);\n    return;\n", unit);
        text += light.empty() ? "}\n\n" : "}\n}\n\n";
        return text;
    }
};

}  // namespace

bool g_fast = false;

std::string generate_fast(const std::vector<std::uint8_t> &code, std::uint32_t entry, std::uint64_t key, int unit, std::string &name, std::string &why) {
    const std::uint32_t mask = unit == 0 ? 4095u : 16383u;
    Generator g{code, entry, unit, mask, unit == 0 ? 256u : 1024u, reachable(code.data(), mask, entry), {}, {}};
    g.in.insert(g.pcs.begin(), g.pcs.end());
    const std::string wanted = std::format("vu{}_{:016X}", unit, key);
    const std::string text = g.run(wanted);
    why = g.why;
    name = text.empty() ? std::string() : wanted;
    return text;
}

}  // namespace ps2::vurecomp
