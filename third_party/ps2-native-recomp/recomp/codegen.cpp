#include "codegen.hpp"

#include "ps2/os.hpp"

#include <array>
#include <bit>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace recomp {

namespace {

namespace fs = std::filesystem;
using enum Op;

std::string hex(std::uint32_t v) { return std::format("0x{:08X}u", v); }
std::string label(std::uint32_t v) { return std::format("L_{:08X}", v); }
std::string f(std::uint32_t r) { return std::format("c.f[{}]", r); }
std::string vf(std::uint32_t r) { return std::format("c.vu0.vf[{}]", r); }
std::string vi(std::uint32_t r) { return std::format("c.vu0.vi[{}]", r); }

std::string offset(std::int32_t imm) {
    if (imm < 0) return std::format(" - {}u", -static_cast<std::int64_t>(imm));
    if (imm > 0) return std::format(" + {}u", imm);
    return "";
}

class Layout {
public:
    Layout(const Program &p, std::uint32_t bits) : bits_(bits) {
        origin_ = p.base & ~(size() - 1);
        count_ = ((p.end - origin_) + size() - 1) >> bits;
    }

    std::uint32_t size() const { return 1u << bits_; }
    std::uint32_t origin() const { return origin_; }
    std::uint32_t count() const { return count_; }
    std::uint32_t unit_of(std::uint32_t a) const { return (a - origin_) >> bits_; }
    std::uint32_t base_of(std::uint32_t u) const { return origin_ + (u << bits_); }

private:
    std::uint32_t bits_;
    std::uint32_t origin_{};
    std::uint32_t count_{};
};

void write_if_changed(const fs::path &path, const std::string &text) {
    std::ifstream in(path, std::ios::binary);
    if (in) {
        std::string old((std::istreambuf_iterator<char>(in)), {});
        if (old == text) return;
    }
    std::ofstream(path, std::ios::binary) << text;
}

struct UnitRow {
    std::uint32_t base;
    std::uint32_t size;
    std::string function;
    std::string table;
    bool cold = false;  // (with a cover: none of its stretches began in a run)
};

constexpr unsigned kMaxNesting = 8;

class Generator {
public:
    // `flag_setters`: with CodegenOptions::vu0_flags_readers, the COP2 instructions of this translation whose flags a
    // CFC2 reads (flag_setters_read below); null: each instruction is judged by the straight line after it.
    Generator(const Translation &t, const CodegenOptions &options, const std::set<std::uint32_t> *flag_setters = nullptr)
        : image_(*t.image), p_(*t.program), links_(t.links), prefix_(t.prefix), relocatable_(t.relocatable), options_(options),
          layout_(*t.program, options.unit_bits), flag_setters_(flag_setters) {
        if (options.cover_known) {
            const auto it = options.cover.find(t.prefix);
            cover_ = it != options.cover.end() ? &it->second : &no_cover_;
        }
        if (options.far_known) {
            const auto ran = options.ran.find(t.prefix), far = options.far.find(t.prefix);
            ran_ = ran != options.ran.end() ? &ran->second : &no_cover_;
            far_ = far != options.far.end() ? &far->second : &no_cover_;
        }
    }

    std::vector<UnitRow> run() {
        for (std::uint32_t a = p_.base; a < p_.end; a += 4) {
            if (!p_.is_code(a)) continue;
            const Insn i = at(a);
            if ((i.op == Jal || i.op == Bltzal || i.op == Bgezal || i.op == Bltzall || i.op == Bgezall) && !dynamic_jump(a)) call_targets_.insert(i.branch_target_of());
        }
        if (!options_.quiet && !options_.hot_entries.empty()) {
            std::uint64_t all = 0, mine = 0, leaf[4] = {}, small[4] = {};
            static const std::uint32_t kMost[4] = {12, 24, 48, 96};
            for (const auto &[a, n] : options_.hot_entries) {
                all += n;
                if (a < p_.base || a >= p_.end || !p_.is_code(a)) continue;
                mine += n;
                for (int k = 0; k < 4; ++k) {
                    if (leaf_end(a, kMost[k])) leaf[k] += n;
                    if (leaf_end(a, kMost[k], true)) small[k] += n;
                }
            }
            if (mine)
                std::printf("%s: %llu of the %llu counted calls are of its functions; of functions that call nothing, of at most 12, 24, 48, 96 instructions: %llu, %llu, %llu, %llu\n",
                            prefix_.empty() ? "the program" : prefix_.c_str(), static_cast<unsigned long long>(mine), static_cast<unsigned long long>(all),
                            static_cast<unsigned long long>(leaf[0]), static_cast<unsigned long long>(leaf[1]), static_cast<unsigned long long>(leaf[2]), static_cast<unsigned long long>(leaf[3]));
            if (mine)
                std::printf("  of functions of those sizes that may call: %llu, %llu, %llu, %llu\n", static_cast<unsigned long long>(small[0]),
                            static_cast<unsigned long long>(small[1]), static_cast<unsigned long long>(small[2]), static_cast<unsigned long long>(small[3]));
        }
        for (const auto &[a, n] : options_.hot_entries) hot_calls_ += n;
        add_required_entries();
        assign_ids();
        std::vector<UnitRow> rows;
        for (std::uint32_t u = 0; u < layout_.count(); ++u)
            if (has_code_[u]) {
                const bool cold = write_unit(u);
                rows.push_back({layout_.base_of(u), layout_.size(), unit_name(u), table_name(u), cold});
            }
        if (unserved_ && !options_.quiet)
            std::fprintf(stderr, "eerecomp: note: %zu branch targets of %s had no label in their unit and leave through the dispatcher\n", unserved_,
                         prefix_.empty() ? "the program" : prefix_.c_str());
        if (cover_ && !options_.quiet)
            std::printf("%s: %llu of %llu stretches of straight code began in no run of the cover\n", prefix_.empty() ? "the program" : prefix_.c_str(),
                        static_cast<unsigned long long>(cold_stretches_), static_cast<unsigned long long>(stretches_));
        return rows;
    }

private:
    std::string unit_name(std::uint32_t u) const { return std::format("{}unit_{:04X}", prefix_, u); }
    std::string table_name(std::uint32_t u) const { return std::format("{}entries_{:04X}", prefix_, u); }
    std::string pc(std::uint32_t a) const { return relocatable_ ? std::format("(B + {})", hex(a)) : hex(a); }
    std::string rebase() const { return relocatable_ ? "c.base = B; " : ""; }

    const Link *link_at(std::uint32_t a) const {
        if (!links_) return nullptr;
        const auto it = links_->find(a);
        return it == links_->end() ? nullptr : &it->second;
    }

    bool dynamic_jump(std::uint32_t a) const {
        const Link *l = link_at(a);
        return l && l->kind == Fix::Jump && (l->external || !relocatable_);
    }

    std::optional<std::string> field(const Insn &i) const {
        const Link *l = link_at(i.pc);
        if (!l || (l->kind != Fix::High && l->kind != Fix::Low)) return std::nullopt;
        if (l->external || !relocatable_) return std::format("static_cast<std::uint32_t>(ld16({}))", pc(i.pc));
        if (l->kind == Fix::High) return std::format("((B + {}) >> 16)", hex(l->value + 0x8000u));
        return std::format("(B + {})", hex(i.uimm()));
    }

    std::string imm(const Insn &i) const {
        if (const auto e = field(i)) return " + static_cast<std::uint32_t>(static_cast<std::int16_t>(" + *e + "))";
        return offset(i.simm());
    }

    std::string address(const Insn &i) const { return "(" + w(i.rs()) + imm(i) + ")"; }
    // The name of a load or store: one whose address is made of the stack pointer or the global pointer ends in `s`
    // (ps2/unit_memory.hpp: those two point into main memory, and nothing else is asked of the address).
    // (and `n`, near, in a stretch that ran in the runs of --far and never left main memory and the scratchpad)
    std::string mem(const char *name, const Insn &i) const {
        if (i.rs() == 29 || i.rs() == 28) return std::string(name) + "s";
        return std::string(name) + (near_ ? "n" : "");
    }

    std::string uimm(const Insn &i) const {
        if (const auto e = field(i)) return "(static_cast<std::uint64_t>(" + *e + ") & 0xFFFFull)";
        return std::format("{}ull", i.uimm());
    }

    Insn at(std::uint32_t a) const { return decode(*image_.word(a), a); }

    // The instruction at a that is executed there even if analysis never walked it: a branch in a delay slot sends
    // the fetch to the target of the branch before it, which can be the first instruction of unwalked code.
    Insn fetch(std::uint32_t a) const {
        if (p_.is_code(a)) return at(a);
        if ((a & 3u) == 0 && a >= p_.base && a < p_.end)
            if (const auto word = image_.word(a)) return decode(*word, a);
        return Insn{a, 0, Invalid};
    }

    void add_required_entries() {
        for (std::uint32_t a = p_.base; a < p_.end; a += 4) {
            if (!p_.is_code(a)) continue;
            const Insn i = at(a);
            const Flow fl = flow(i.op);
            if ((fl == Flow::Branch || fl == Flow::BranchLikely || fl == Flow::Jump || i.op == Jal) && !dynamic_jump(a)) {
                const std::uint32_t t = i.branch_target_of();
                if (p_.is_code(t) && layout_.unit_of(t) != layout_.unit_of(a)) p_.entries.insert(t);
            }
            const std::uint32_t next = a + 4;
            if (layout_.unit_of(next) != layout_.unit_of(a) && p_.is_code(next)) p_.entries.insert(next);
            if (has_delay_slot(i.op) && layout_.unit_of(a + 8) != layout_.unit_of(a) && p_.is_code(a + 8))
                p_.entries.insert(a + 8);
            if (has_delay_slot(i.op) && p_.is_code(a + 4) && complex_slot(at(a + 4))) {
                reach_of(i);
                for (const std::uint32_t t : reached_)
                    if (p_.is_code(t) && layout_.unit_of(t) != layout_.unit_of(a)) p_.entries.insert(t);
                for (const std::uint32_t t : called_)
                    if (p_.is_code(t)) p_.entries.insert(t);
                for (const std::uint32_t t : resumes_)
                    if (p_.is_code(t)) p_.entries.insert(t);
            }
        }
    }

    void assign_ids() {
        ids_.assign(layout_.count(), {});
        has_code_.assign(layout_.count(), false);
        for (std::uint32_t a = p_.base; a < p_.end; a += 4)
            if (p_.is_code(a)) has_code_[layout_.unit_of(a)] = true;
        for (std::uint32_t a : p_.entries) {
            if (!p_.is_code(a)) continue;
            auto &unit = ids_[layout_.unit_of(a)];
            const auto id = static_cast<std::uint16_t>(unit.size() + 1);
            unit.emplace(a, id);
        }
    }

    std::uint16_t id_of(std::uint32_t a) const {
        const auto &unit = ids_[layout_.unit_of(a)];
        const auto it = unit.find(a);
        if (it == unit.end()) throw std::runtime_error(std::format("no entry for {:08X}", a));
        return it->second;
    }

    // (for a function written again where it is called, copy(): inside that function)
    bool in_unit(std::uint32_t a) const { return a >= lo_ && a < hi_; }
    // A label's name, and the number note() knows it by: a copy's labels are its own.
    std::string lab(std::uint32_t a) const { return copy_ ? std::format("I{}_{:08X}", copy_id_, a) : label(a); }
    std::uint32_t key(std::uint32_t a) const { return copy_ ? 0x80000000u | (copy_id_ << 8) | ((a - lo_) >> 2) : a; }

    // A function that calls nothing, as code that can be written again where it is called: the address after its last
    // instruction, or 0. It is one stretch of code from `t` that stays in one unit and ends with a JR RA that no branch
    // of it goes past; nothing in it calls, traps, or has a branch in a delay slot; its branches stay inside it.
    // (`calls`: one that calls is taken too; what it calls is called from the copy)
    std::uint32_t leaf_end(std::uint32_t t, std::uint32_t most, bool calls = false) const {
        std::uint32_t furthest = t;
        for (std::uint32_t a = t; a < t + 4 * most; a += 4) {
            if (!p_.is_code(a) || layout_.unit_of(a) != layout_.unit_of(t) || !p_.is_code(a + 4) || layout_.unit_of(a + 4) != layout_.unit_of(t)) return 0;
            if (options_.probes.count(a) || options_.toggles.count(a) || dynamic_jump(a) || link_at(a)) return 0;
            const Insn i = at(a);
            const Flow fl = flow(i.op);
            if (i.op == Invalid || i.op == Syscall || i.op == Break || i.op == Eret || fl == Flow::Stop) return 0;
            if (!calls && (fl == Flow::Call || fl == Flow::CallRegister)) return 0;
            if (i.op == Bltzal || i.op == Bgezal || i.op == Bltzall || i.op == Bgezall) return 0;
            if (fl == Flow::None) continue;
            if (complex_slot(at(a + 4))) return 0;
            if (fl == Flow::Call || fl == Flow::CallRegister) continue;
            if (fl == Flow::JumpRegister) {
                if (i.rs() != 31) return 0;
                if (a >= furthest) return a + 8;
                continue;
            }
            const std::uint32_t to = i.branch_target_of();
            if (to < t || to >= t + 4 * most) return 0;
            furthest = std::max(furthest, to);
            if (fl == Flow::Jump && a >= furthest) return 0;  // (it ends by jumping somewhere else)
        }
        return 0;
    }

    // A unit is written twice when the register cache is on: the first time only for what its labels are found to
    // know (held: the registers that hold a sign-extended 32-bit value on every path into a label), which the second
    // time starts each label with (emit), so that the lines after a label compare, test and combine those registers
    // as 32-bit values, not as 64-bit ones made of two of the PowerPC's registers each. (PS2_EE_SEED=0: not so.)
    // True: a cover was given and none of the unit's stretches began in its runs.
    bool write_unit(std::uint32_t u) {
        seed_sx_.clear();
        const std::uint64_t stretches = stretches_, cold = cold_stretches_;
        if (cache_on_ && narrow_on_ && seed_on_) {
            const std::size_t unserved = unserved_;
            (void)held(unit_text(u));
            seed_sx_ = found_sx_;
            unserved_ = unserved;
            stretches_ = stretches;
            cold_stretches_ = cold;
        }
        const std::string text = unit_text(u);
        write_if_changed(ps2::os::path(options_.output) / std::format("{}.cpp", unit_name(u)), budget_synced(cache_on_ ? held(text) : text));
        return cover_ && stretches_ - stretches == cold_stretches_ - cold;
    }
    std::string unit_text(std::uint32_t u) {
        base_ = layout_.base_of(u);
        lo_ = base_;
        hi_ = base_ + layout_.size();
        copy_ = false;
        copies_ = 0;
        copy_deep_ = 0;
        copied_words_ = 0;
        labels_.clear();
        for (const auto &[a, id] : ids_[u]) labels_.insert(a);
        direct_ = false;
        local_ = local_always_ || (!options_.held_units.empty() && !options_.held_units.count(unit_name(u)));
        forget();
        plan_threads();
        const std::uint32_t end = base_ + layout_.size();
        for (std::uint32_t a = base_; a < end; a += 4) {
            if (!p_.is_code(a)) continue;
            const Insn i = at(a);
            const Flow fl = flow(i.op);
            if ((fl == Flow::Branch || fl == Flow::BranchLikely || fl == Flow::Jump) && !dynamic_jump(a)) {
                const std::uint32_t t = i.branch_target_of();
                if (in_unit(t) && p_.is_code(t)) labels_.insert(t);
            }
            if (has_delay_slot(i.op) && p_.is_code(a + 4) && complex_slot(at(a + 4))) {
                reach_of(i);
                for (const std::uint32_t t : reached_)
                    if (in_unit(t) && p_.is_code(t)) labels_.insert(t);
            }
            if (has_delay_slot(i.op) && labels_.count(a + 4) && in_unit(a + 8)) labels_.insert(a + 8);
        }
        label_after_slots();

        out_.str({});
        if (options_.vu0_flags_readers) out_ << "#define PS2_VU0_STICKY 0\n";  // (ps2/vu.hpp)
        out_ << "#define PS2_IMAGE_NAME \"" << (prefix_.empty() ? "main" : prefix_) << "\"\n#include \"units.hpp\"\n#include \"ps2/unit_memory.hpp\"\n\n";
        if (cache_on_) out_ << "#if defined(__GNUC__) && !defined(__clang__)\n#pragma GCC diagnostic ignored \"-Wmaybe-uninitialized\"\n#endif\n\n";
        out_ << "#if defined(PS2WII_BOOT_DIAGNOSTICS)\n"
                "extern \"C\" void ps2wii_generated_unit_enter(std::uint32_t unit_base);\n"
                "#endif\n\n";
        if (mix_on_ && cache_on_) out_ << "namespace ps2 { extern std::uint64_t g_held[8]; }\n";
        out_ << "namespace gen {\n\nusing namespace ps2;\n\n";
        forget();
        events_.clear();
        stubs_.clear();
        backs_ = agains_ = edges_ = 0;
        // (ps2/generated.hpp, UnitInfo::entries: a bit an instruction, then the entries before each word of bits; the
        // numbers go up with the addresses, assign_ids)
        {
            const std::size_t words = layout_.size() / 128;
            std::vector<std::uint32_t> bits(words, 0), before(words, 0);
            std::uint32_t expected = 0;
            for (const auto &[a, id] : ids_[u]) {
                if (id != ++expected) throw std::logic_error("a unit's entries are not numbered in the order of their addresses");
                const std::uint32_t k = (a - base_) >> 2;
                bits[k >> 5] |= 0x80000000u >> (k & 31u);
                for (std::size_t w = (k >> 5) + 1; w < words; ++w) ++before[w];
            }
            out_ << "const std::uint32_t " << table_name(u) << "[" << (2 * words) << "] = {";
            for (std::size_t k = 0; k < words; ++k) out_ << (k % 8 ? " " : "\n    ") << std::format("{:#010x}u,", bits[k]);
            for (std::size_t k = 0; k < words; ++k) out_ << (k % 16 ? " " : "\n    ") << before[k] << ",";
            out_ << "\n};\n\n";
        }
        out_ << "void " << unit_name(u) << "(Cpu &c, std::uint32_t entry, std::uint32_t depth) {\n";
        if (relocatable_) out_ << "    [[maybe_unused]] const std::uint32_t B = c.base;\n";
        out_ << "#if defined(PS2WII_BOOT_DIAGNOSTICS)\n"
                "    ps2wii_generated_unit_enter(" << hex(base_) << ");\n"
                "#endif\n";
        out_ << "    PS2_UNIT_MEMORY;\n";
        if (cache_on_) {
            out_ << "    [[maybe_unused]] std::uint64_t g1";
            for (int r = 2; r < 32; ++r) out_ << ", g" << r;
            out_ << ";\n";
        }
        out_ << "dispatch_entry:\n";
        {
            // (CodegenOptions::hot_entries: this unit's, the most called first, six at most and none below a
            // two-thousandth of all calls)
            std::uint64_t all = 0;
            for (const auto &[a, n] : options_.hot_entries) all += n;
            std::vector<std::pair<std::uint64_t, std::uint32_t>> mine;
            for (const auto &[a, id] : ids_[u])
                if (const auto it = options_.hot_entries.find(a); it != options_.hot_entries.end() && it->second * 2000u >= all) mine.push_back({it->second, a});
            std::sort(mine.rbegin(), mine.rend());
            for (std::size_t k = 0; k < mine.size() && k < 6; ++k)
                out_ << "    if (entry == " << id_of(mine[k].second) << "u) goto " << entered(mine[k].second) << ";\n";
        }
        out_ << "    switch (entry) {\n";
        for (const auto &[a, id] : ids_[u]) out_ << "    case " << id << "u: goto " << entered(a) << ";\n";
        out_ << "    default: bad_entry(c, " << pc(base_) << "); return;\n    }\n";
        if (cache_on_) out_ << "/*@STUBS@*/\n";

        pending_ = 0;
        emit(base_, end);
        out_ << "}\n\n}\n";
        return out_.str();
    }

    // Calls that stay in the unit's function. In a unit that holds its registers, a JAL to a function of the same unit
    // is a goto to its label, and the function's JR RA a goto to the label after the call when RA says so (a switch
    // over the places it is called from here; anything else returns as before). The registers stay in their locals
    // across both, where a call through the unit's function writes them all back, enters, reads them, and the same
    // again on the way back: a hundred instructions for the two. Which calls: those the cache takes (no branch in
    // the delay slot, nothing in it that needs the Cpu) and that are not written as a copy of the function. A
    // function's returns are the JR RAs its code reaches inside the unit (calls stepped over), and those up to the
    // next function's start. PS2_EE_THREADS=1 turns it on (see threads_on_).
    void plan_threads() {
        threaded_.clear();
        thread_targets_.clear();
        thread_returns_.clear();
        if (!cache_on_ || local_ || !threads_on_) return;
        // (PS2_EE_THREAD_UNITS=<first>-<last>: only in those of the units that hold their registers, counted from 0,
        // to find the unit something goes wrong in)
        {
            static const char *const only = std::getenv("PS2_EE_THREAD_UNITS");
            static std::uint32_t units = 0;
            const std::uint32_t mine = units++;
            std::uint32_t first = 0, last = ~0u;
            if (only && std::sscanf(only, "%u-%u", &first, &last) >= 1 && (mine < first || mine > last)) return;
        }
        struct Calls {
            std::vector<std::uint32_t> from, back;  // the JALs, and where each comes back to
        };
        std::map<std::uint32_t, Calls> sites;  // by the function's start
        for (std::uint32_t a = lo_; a < hi_; a += 4) {
            if (!p_.is_code(a) || !p_.is_code(a + 4)) continue;
            const Insn i = at(a);
            if (i.op != Jal || dynamic_jump(a)) continue;
            const std::uint32_t t = i.branch_target_of(), ret = a + 8;
            if (!in_unit(t) || !p_.is_code(t) || !in_unit(ret) || !p_.is_code(ret)) continue;
            const Insn ds = at(a + 4);
            if (complex_slot(ds) || !cacheable(ds) || copyable_end(t)) continue;
            // (PS2_EE_THREAD_SITES=<first>-<last>: only those of the calls, counted from 0 over the units)
            {
                static const char *const only = std::getenv("PS2_EE_THREAD_SITES");
                static std::uint32_t calls = 0;
                const std::uint32_t mine = calls++;
                if (only) {
                    bool in = false;
                    for (const char *p = only; *p;) {
                        std::uint32_t first = 0, last = 0;
                        const int got = std::sscanf(p, "%u-%u", &first, &last);
                        if (got == 1) last = first;
                        if (got >= 1 && mine >= first && mine <= last) in = true;
                        while (*p && *p != ',') ++p;
                        if (*p) ++p;
                    }
                    if (!in) continue;
                    std::fprintf(stderr, "[thread] call %u: %08X to %08X\n", mine, a, t);
                }
            }
            sites[t].from.push_back(a);
            sites[t].back.push_back(ret);
        }
        // A function's JR RAs: what its code reaches inside the unit, calls stepped over. One whose code leaves the
        // unit (it runs off its end, jumps out of it) returns from somewhere this unit's function is not: its calls
        // stay calls. (A return that is not caught goes back to whoever called the unit's function, and from there
        // to the loop that runs the machine's events: one more look at them than the game got before.)
        std::map<std::uint32_t, std::set<std::uint32_t>> returns;
        for (auto it = sites.begin(); it != sites.end();) {
            std::set<std::uint32_t> seen, found;
            std::vector<std::uint32_t> todo{it->first};
            bool stays = true;
            while (stays && !todo.empty()) {
                std::uint32_t a = todo.back();
                todo.pop_back();
                for (;;) {
                    if (!in_unit(a) || !p_.is_code(a)) {
                        stays = false;
                        break;
                    }
                    if (!seen.insert(a).second) break;
                    const Insn i = at(a);
                    const Flow fl = flow(i.op);
                    if (fl == Flow::None) {
                        a += 4;
                        continue;
                    }
                    if (i.op == Eret || fl == Flow::Stop) break;
                    if (!in_unit(a + 4) || !p_.is_code(a + 4) || complex_slot(at(a + 4)) || dynamic_jump(a)) {
                        stays = false;
                        break;
                    }
                    if (fl == Flow::JumpRegister) {
                        // (a jump through a table goes to the function's own code: its returns are found by their place)
                        if (i.rs() == 31) found.insert(a);
                        break;
                    }
                    if (fl == Flow::Call || fl == Flow::CallRegister) {
                        a += 8;
                        continue;
                    }
                    todo.push_back(i.branch_target_of());
                    if (fl == Flow::Jump) break;
                    a += 8;
                }
            }
            if (!stays) {
                it = sites.erase(it);
                continue;
            }
            for (const std::uint32_t a : found) returns[a].insert(it->second.back.begin(), it->second.back.end());
            ++it;
        }
        // (by its place too: a return behind a jump through a table is not reached by the walk)
        for (std::uint32_t a = lo_; a < hi_; a += 4) {
            if (!p_.is_code(a)) continue;
            const Insn i = at(a);
            if (flow(i.op) != Flow::JumpRegister || i.rs() != 31) continue;
            std::uint32_t start = 0;
            if (auto it = p_.functions.upper_bound(a); it != p_.functions.begin()) start = *--it;
            if (auto it = call_targets_.upper_bound(a); it != call_targets_.begin()) start = std::max(start, *--it);
            if (const auto it = sites.find(start); it != sites.end()) returns[a].insert(it->second.back.begin(), it->second.back.end());
        }
        for (const auto &[t, calls] : sites) {
            thread_targets_.insert(t);
            labels_.insert(t);
            for (const std::uint32_t a : calls.from) threaded_.insert(a);
            for (const std::uint32_t r : calls.back) labels_.insert(r);
        }
        for (const auto &[a, rets] : returns) thread_returns_[a].assign(rets.begin(), rets.end());
    }

    // A stretch of straight code begins at `a` (a label, or the instruction a branch that was not taken goes on with):
    // its name for a cover (CodegenOptions::cover), and whether a cover has it.
    // (`labelled`: code jumps here. A stretch without a label is only run into from the one before it: after a cold
    // one it needs no word of its own, the compiler counts it as never run too.)
    void stretch(std::uint32_t a, bool labelled) {
        const bool cold = cover_ && !cover_->count(a);
        if (cold) ++cold_stretches_;
        ++stretches_;
        out_ << "    " << (cold && (labelled || !after_cold_) ? "PS2_COLD_AT" : "PS2_AT") << std::format("({:#010x}u);\n", a);
        after_cold_ = cold;
        near_ = ran_ && ran_->count(a) && !far_->count(a);
        if (near_) ++near_stretches_;
    }

    // The code of [first, end): a unit's, or a function's written again where it is called (copy()).
    void emit(std::uint32_t first, std::uint32_t end) {
        bool falls = false, skip = false, opens = true;
        after_cold_ = false;
        near_ = false;
        quad_reset();
        for (std::uint32_t a = first; a < end; a += 4) {
            if (!p_.is_code(a)) {
                if (falls) exit_to(a);
                falls = skip = false;
                continue;
            }
            const bool labelled = labels_.count(a) != 0;
            if (skip && !labelled) {
                skip = false;
                continue;
            }
            skip = false;
            if (labelled) {
                flush();
                put(edge(Ev::Label, key(a), false));
                forget();
                if (const auto it = seed_sx_.find(key(a)); it != seed_sx_.end())
                    for (std::uint32_t r = 1; r < 32; ++r) sx_[r] = (it->second >> r & 1u) != 0;
                out_ << lab(a) << ":\n";
                if (cache_on_ && local_) put(again(kAllRegs));
            }
            if (labelled || opens) stretch(a, labelled);
            opens = false;
            if (options_.probes.count(a)) line(std::format("probe(c, {});", pc(a)));
            const Insn i = at(a);
            const Flow fl = flow(i.op);
            if (fl == Flow::None) {
                if (const auto t = options_.toggles.find(a); t != options_.toggles.end()) {
                    const Barrier direct(*this);
                    toggled(i, t->second);
                } else {
                    flags_dead_ = vu0_flags_unseen(i);
                    // (a run of the vector unit's sums: one line for all of them, vu_run)
                    if (unaligned_pair(i, end)) {
                        mix_note(at(a + 4u));
                        ++pending_;
                        a += 4u;
                    } else if (const std::uint32_t run = vu_run(i, end)) {
                        for (std::uint32_t k = 1; k < run; ++k) {
                            mix_note(at(a + 4u * k));
                            ++pending_;
                        }
                        a += 4u * (run - 1u);
                    } else if (!quad(i, end)) {
                        simple(i);
                    }
                    flags_dead_ = false;
                }
                mix_note(i);
                ++pending_;
                quad_after(a);
                falls = true;
            } else if (i.op == Eret) {
                flush();
                line("{ PS2_OUT; const std::uint32_t t = eret(c); PS2_IN; c.pc = t; [[clang::musttail]] return dispatch(c, 0u, depth); }");
                note(Ev::End);
                falls = false;
            } else if (fl == Flow::Stop) {
                flush();
                line(std::format("stop(c, {}, \"{}\"); return;", pc(a), name(i.op)));
                note(Ev::End);
                falls = false;
            } else {
                const Insn ds = p_.is_code(a + 4) ? at(a + 4) : Insn{a + 4, 0, Invalid};
                const bool copied = control(i, ds);
                falls = !copied && !complex_slot(ds) && fl != Flow::Jump && fl != Flow::JumpRegister;
                skip = true;
                opens = true;
                if (falls && (labels_.count(a + 4) || !in_unit(a + 4))) {
                    if (in_unit(a + 8) && p_.is_code(a + 8) && have_label(a + 8)) {
                        line(go(a + 8, false), true);
                        forget();
                    }
                    else if (in_unit(a + 8) && p_.is_code(a + 8)) leave_by_dispatch(a + 8);
                    else exit_to(a + 8);
                    falls = false;
                }
            }
        }
        if (falls) {
            if (copy_) throw std::logic_error("a copied function that runs off its end");
            exit_to(end);
        }
    }

    // An LDL and an LDR of one register at offsets 7 and 0 from one base, one right after the other in either order
    // and the second no place a branch comes to: the doubleword at the lower address, whatever its alignment, one
    // load (ps2/memory.hpp ld64u) where the pair was two calls; the same for SDL/SDR (st64u) and the words' LWL/LWR,
    // SWL/SWR (ld32u, st32u). A compiler's copy of a structure that is not aligned is made of them. True: written,
    // the next instruction with it. PS2_EE_UNALIGNED_PAIRS=0: never.
    bool unaligned_pair(const Insn &i, std::uint32_t end) {
        static const bool on = [] {
            const char *v = std::getenv("PS2_EE_UNALIGNED_PAIRS");
            return !v || std::string(v) != "0";
        }();
        if (!on || trial_ || collecting_ || capture_) return false;
        const std::uint32_t b = i.pc + 4u;
        if (b >= end || !p_.is_code(b) || labels_.count(b) || options_.probes.count(b) || options_.toggles.count(b)) return false;
        if (link_at(i.pc) || link_at(b)) return false;  // (an offset the module's relocation sets: not known here)
        const Insn j = at(b);
        if (flow(j.op) != Flow::None || i.rt() != j.rt() || i.rs() != j.rs()) return false;
        const auto pair_of = [&](Op left, Op right, std::int32_t span) -> const Insn * {
            // (the one at the lower address, or nothing)
            if (i.op == left && j.op == right && i.simm() == j.simm() + span) return &j;
            if (i.op == right && j.op == left && j.simm() == i.simm() + span) return &i;
            return nullptr;
        };
        const std::uint32_t rt = i.rt();
        if (const Insn *low = pair_of(Ldl, Ldr, 7)) {
            if (rt == i.rs()) return false;  // (the first would change the second's base)
            if (rt) set_d(rt, std::format("ld64u({})", address(*low)));
            else line(std::format("(void)ld64u({});", address(*low)));
            return true;
        }
        if (const Insn *low = pair_of(Lwl, Lwr, 3)) {
            if (rt == i.rs()) return false;
            if (rt) set_sd(rt, std::format("static_cast<std::int32_t>(ld32u({}))", address(*low)));
            else line(std::format("(void)ld32u({});", address(*low)));
            return true;
        }
        if (const Insn *low = pair_of(Sdl, Sdr, 7)) {
            line(std::format("st64u({}, {});", address(*low), d(rt)));
            return true;
        }
        if (const Insn *low = pair_of(Swl, Swr, 3)) {
            line(std::format("st32u({}, {});", address(*low), w(rt)));
            return true;
        }
        return false;
    }

    // A run of the first vector unit's sums (add, sub, mul, madd, msub on any of a register's lanes, to a register or
    // the accumulator, with a register or one of its lanes) and its moves of a register (MOVE, MR32), one after the
    // other with nothing between them: on the Wii
    // each is paired singles already (ps2/vu.hpp, ps::op), but as a call of its own it loads its registers from the Cpu
    // and stores its result there, eight to ten instructions around two. Here the run is one piece of them: a register
    // is loaded where the run first reads it, stays in two of the processor's float registers, and is stored once at
    // the end if the run wrote it. The same instructions on the same numbers, so the same bits. PS2_VU0_RUN (ps2/vu.hpp)
    // takes that text and the calls the instructions are otherwise; a build that is not the Wii's runs the calls.
    // Five registers at most (fr0 to fr9; fr10 to fr13 are for the look at the results, a lane spread out and a result
    // on its way): a run that needs a sixth ends before it. Only where the flags the instructions set are seen by nothing. Returns how many
    // instructions the run took (0: none, the instruction goes the usual way). PS2_EE_VU0_RUNS=0: never.
    // (A run is not written into a delay slot: that is a single line of the branch's making.)
    std::uint32_t vu_run(const Insn &first, std::uint32_t end) {
        if (!vu_runs_on_ || vu0_old_ || trial_ || collecting_ || capture_) return 0;
        struct Form {
            int kind;  // 0 add, 1 sub, 2 mul, 3 madd, 4 msub; 5 move, 6 mr32 (a register's lanes copied or turned)
            bool lane, acc;
        };
        const auto form_of = [](Op op, Form &f) {
            switch (op) {
            case Vadd: f = {0, false, false}; return true;
            case Vsub: f = {1, false, false}; return true;
            case Vmul: f = {2, false, false}; return true;
            case Vmadd: f = {3, false, false}; return true;
            case Vmsub: f = {4, false, false}; return true;
            case Vaddbc: f = {0, true, false}; return true;
            case Vsubbc: f = {1, true, false}; return true;
            case Vmulbc: f = {2, true, false}; return true;
            case Vmaddbc: f = {3, true, false}; return true;
            case Vmsubbc: f = {4, true, false}; return true;
            case Vadda: f = {0, false, true}; return true;
            case Vsuba: f = {1, false, true}; return true;
            case Vmula: f = {2, false, true}; return true;
            case Vmadda: f = {3, false, true}; return true;
            case Vmsuba: f = {4, false, true}; return true;
            case Vaddabc: f = {0, true, true}; return true;
            case Vsubabc: f = {1, true, true}; return true;
            case Vmulabc: f = {2, true, true}; return true;
            case Vmaddabc: f = {3, true, true}; return true;
            case Vmsubabc: f = {4, true, true}; return true;
            case Vmove: f = {5, false, false}; return true;
            case Vmr32: f = {6, false, false}; return true;
            default: return false;
            }
        };
        const auto takes = [&](const Insn &i, Form &f) {
            if (!form_of(i.op, f) || !i.dest()) return false;
            if (f.kind >= 5) return true;  // (they set no flags)
            return flag_setters_ ? !flag_setters_->count(i.pc) : vu0_flags_unseen(i);
        };
        constexpr std::uint32_t kAcc = 32, kMost = 5;
        bool settled = false;  // a sum of single lanes is in the run: its results are looked at (below)
        std::vector<std::uint32_t> held;       // the registers of the run, in the order they got their places
        std::uint32_t dirty = 0;               // bit k: the register at place k was written
        std::string text;
        const auto place_of = [&](std::uint32_t reg) -> int {
            for (std::size_t k = 0; k < held.size(); ++k)
                if (held[k] == reg) return static_cast<int>(k);
            return -1;
        };
        // (a register's lanes lie w, z, y, x in the Cpu: the pair at +8 is (y, x), the one at +0 is (w, z))
        const auto offset = [](std::uint32_t reg) { return reg * 16u; };
        std::uint32_t count = 0;
        std::string calls;
        for (std::uint32_t a = first.pc; a < end; a += 4) {
            if (!p_.is_code(a) || (a != first.pc && (labels_.count(a) || options_.probes.count(a) || options_.toggles.count(a)))) break;
            const Insn i = at(a);
            Form f;
            if (!takes(i, f)) break;
            // (a move's result is the register the sums call ft, and it has one source)
            const bool moves = f.kind >= 5;
            const std::uint32_t fs = i.fs(), ft = moves ? i.fs() : i.ft(), fd = f.acc ? kAcc : moves ? i.ft() : i.fd();
            // the places it needs that the run does not have yet
            std::vector<std::uint32_t> need;
            const auto want = [&](std::uint32_t reg) {
                if (place_of(reg) < 0 && std::find(need.begin(), need.end(), reg) == need.end()) need.push_back(reg);
            };
            const bool writes = f.acc || fd != 0;
            if (writes) {
                want(fs);
                want(ft);
                if (f.kind == 3 || f.kind == 4) want(kAcc);
                want(fd);
            }
            if (held.size() + need.size() > kMost) break;
            if (writes) {
                const std::uint32_t dest = i.dest();
                const bool whole = dest == 15u;
                // (whole registers and their xyz are fused where they multiply and add, as ps::op has them; the other
                // lanes are what the lane-by-lane helpers make of them: a product and a sum, each rounded. A fused
                // difference would also leave -0 where the two are equal.)
                const bool fused = dest == 15u || dest == 14u || moves;
                // (what is read is loaded; the result's register too where its w stays)
                for (const std::uint32_t reg : need) {
                    const bool read = reg == fs || reg == ft || ((f.kind == 3 || f.kind == 4) && reg == kAcc) || !whole;
                    const std::uint32_t k = static_cast<std::uint32_t>(held.size());
                    held.push_back(reg);
                    if (read) text += std::format("psq_l {},{}(%[v]),0,0\\n\\tpsq_l {},{}(%[v]),0,0\\n\\t", 2 * k, offset(reg) + 8, 2 * k + 1, offset(reg));
                }
                const std::uint32_t s = static_cast<std::uint32_t>(place_of(fs)), t = static_cast<std::uint32_t>(place_of(ft)), d = static_cast<std::uint32_t>(place_of(fd));
                const std::uint32_t acc = f.kind == 3 || f.kind == 4 ? static_cast<std::uint32_t>(place_of(kAcc)) : 0u;
                // the two pairs' sums: pair 0 is (y, x), pair 1 is (w, z); `to` is where the pair's result goes
                const auto sum = [&](std::uint32_t pair, std::uint32_t to) {
                    const std::uint32_t sr = 2 * s + pair, tr = 2 * t + pair, ar = 2 * acc + pair;
                    // (the lane: x and y are the second and the first of pair 0, z and w of pair 1)
                    const std::uint32_t bc = i.bc(), lane_reg = 2 * t + (bc >= 2 ? 1u : 0u);
                    const int second = bc == 0 || bc == 2 ? 1 : 0;
                    if (f.kind >= 3 && !fused) {
                        // (the product, rounded, then the sum: fr13 is free until the result goes to its place)
                        if (f.lane) text += std::format("ps_muls{} 13,{},{}\\n\\t", second, sr, lane_reg);
                        else text += std::format("ps_mul 13,{},{}\\n\\t", sr, tr);
                        text += std::format("{} {},{},13\\n\\t", f.kind == 3 ? "ps_add" : "ps_sub", to, ar);
                        return;
                    }
                    if (!f.lane) {
                        switch (f.kind) {
                        case 0: text += std::format("ps_add {},{},{}\\n\\t", to, sr, tr); break;
                        case 1: text += std::format("ps_sub {},{},{}\\n\\t", to, sr, tr); break;
                        case 2: text += std::format("ps_mul {},{},{}\\n\\t", to, sr, tr); break;
                        case 3: text += std::format("ps_madd {},{},{},{}\\n\\t", to, sr, tr, ar); break;
                        default: text += std::format("ps_nmsub {},{},{},{}\\n\\t", to, sr, tr, ar); break;
                        }
                        return;
                    }
                    switch (f.kind) {
                    case 2: text += std::format("ps_muls{} {},{},{}\\n\\t", second, to, sr, lane_reg); break;
                    case 3: text += std::format("ps_madds{} {},{},{},{}\\n\\t", second, to, sr, lane_reg, ar); break;
                    case 0: text += std::format("ps_add {},{},12\\n\\t", to, sr); break;
                    case 1: text += std::format("ps_sub {},{},12\\n\\t", to, sr); break;
                    default: text += std::format("ps_nmsub {},{},12,{}\\n\\t", to, sr, ar); break;
                    }
                };
                // (a lane spread out for the sums that have no form with a lane; a product and a sum does not need it)
                if (f.lane && (f.kind < 2 || (f.kind == 4 && fused))) {
                    const std::uint32_t bc = i.bc(), lane_reg = 2 * t + (bc >= 2 ? 1u : 0u);
                    text += std::format("ps_merge{} 12,{},{}\\n\\t", (bc == 0 || bc == 2) ? "11" : "00", lane_reg, lane_reg);
                }
                // (with a lane of the result's own register, the pair that holds the lane is written last)
                const std::uint32_t first_pair = f.lane && fd == ft && i.bc() < 2 ? 1u : 0u;
                // (a register turned by a lane: x from y, y from z, z from w, w from x; both pairs before either is written)
                if (f.kind == 6) text += std::format("ps_merge10 12,{},{}\\n\\tps_merge10 13,{},{}\\n\\t", 2 * s + 1, 2 * s, 2 * s, 2 * s + 1);
                for (std::uint32_t n = 0; n < 2; ++n) {
                    const std::uint32_t pair = first_pair ^ n;
                    // which of the pair's two lanes are written: pair 0 is (y, x), pair 1 is (w, z)
                    const bool one = pair ? (dest & 1u) != 0 : (dest & 4u) != 0, two = pair ? (dest & 2u) != 0 : (dest & 8u) != 0;
                    const std::uint32_t to = 2 * d + pair;
                    if (!one && !two) continue;
                    if (moves) {
                        const std::uint32_t from = f.kind == 6 ? 12u + pair : 2 * s + pair;
                        if (one && two) {
                            if (from != to) text += std::format("ps_mr {},{}\\n\\t", to, from);
                        } else if (one) {
                            text += std::format("ps_merge01 {},{},{}\\n\\t", to, from, to);
                        } else {
                            text += std::format("ps_merge01 {},{},{}\\n\\t", to, to, from);
                        }
                        continue;
                    }
                    const std::uint32_t made = one && two ? to : 13u;
                    sum(pair, made);
                    // (the helpers these lanes went through cut an infinity back and make a NaN zero: what the run
                    // makes of them is added up, and a sum that is not a number at the end leaves the run to the calls)
                    if (!fused) {
                        text += settled ? std::format("ps_add 10,10,{}\\n\\t", made) : std::format("ps_mr 10,{}\\n\\t", made);
                        settled = true;
                    }
                    if (one && !two) text += std::format("ps_merge01 {},13,{}\\n\\t", to, to);
                    else if (two && !one) text += std::format("ps_merge01 {},{},13\\n\\t", to, to);
                }
                dirty |= 1u << d;
            }
            // the instruction as the calls have it
            {
                std::string one;
                capture_ = &one;
                flags_dead_ = true;
                simple(i);
                capture_ = nullptr;
                calls += one;
            }
            ++count;
        }
        flags_dead_ = vu0_flags_unseen(first);
        // (one sum is a run too: its lanes cost the helper more than the loads and stores here; but not one that
        // writes nothing)
        if (!count || !dirty) return 0;
        // (x - x is zero for a number; the two lanes' are added and compared with themselves)
        if (settled) text += "ps_sub 11,10,10\\n\\tps_sum0 11,11,11,11\\n\\tli %[odd],1\\n\\tfcmpu 0,11,11\\n\\tbun- 1f\\n\\tli %[odd],0\\n\\t";
        for (std::size_t k = 0; k < held.size(); ++k)
            if (dirty >> k & 1u) text += std::format("psq_st {},{}(%[v]),0,0\\n\\tpsq_st {},{}(%[v]),0,0\\n\\t", 2 * k, offset(held[k]) + 8, 2 * k + 1, offset(held[k]));
        if (settled) text += "1:";
        else if (text.size() >= 4) text.resize(text.size() - 4);  // (the last line's end)
        while (!calls.empty() && calls.back() == ' ') calls.pop_back();
        if (!calls.empty() && calls.back() == ';') calls.pop_back();
        line(std::format("{}({}, \"{}\", {});", settled ? "PS2_VU0_RUN_SETTLED" : "PS2_VU0_RUN", pc(first.pc), text, calls));
        return count;
    }

    // A quadword that is loaded only to be stored again: lq X ... sq X ..., with X loaded anew by another lq before
    // anything else reads it, all in one block (how a compiler copies a matrix, a quadword at a time through one
    // register). Its bytes go from memory to memory as they lie (ps2/memory.hpp, Quad): the register in the Cpu is not
    // written and the words are not turned round twice. In the units built for speed only, between instructions that
    // are known not to touch X. PS2_EE_QUADS=0: none.
    static bool quad_passes(const Insn &n, std::uint32_t x) {
        switch (n.op) {
        // (a base register and a register of the processor's)
        case Addi: case Addiu: case Slti: case Sltiu: case Andi: case Ori: case Xori: case Lui: case Daddi: case Daddiu:
        case Lb: case Lh: case Lw: case Lbu: case Lhu: case Lwu: case Ld: case Sb: case Sh: case Sw: case Sd: case Lq: case Sq:
            return n.rs() != x && n.rt() != x;
        // (a base register; the other is a coprocessor's)
        case Lwc1: case Swc1: case Lqc2: case Sqc2:
            return n.rs() != x;
        case Add: case Addu: case Sub: case Subu: case And: case Or: case Xor: case Nor: case Slt: case Sltu:
        case Dadd: case Daddu: case Dsub: case Dsubu: case Sllv: case Srlv: case Srav: case Dsllv: case Dsrlv: case Dsrav:
        case Sll: case Srl: case Sra: case Dsll: case Dsrl: case Dsra: case Dsll32: case Dsrl32: case Dsra32:
            return n.rs() != x && n.rt() != x && n.rd() != x;
        default:
            return false;
        }
    }
    bool quad(const Insn &i, std::uint32_t end) {
        if (local_ || !quads_on_) return false;
        const std::uint32_t x = i.rt();
        if (i.op == Sq) {
            if (!x || !quad_last_[x]) return false;
            line(std::format("{}({} & ~15u, ps2_q{});", mem("stq", i), address(i), x));
            if (i.pc == quad_last_[x]) quad_last_[x] = 0;
            return true;
        }
        if (i.op != Lq || !x || i.rs() == x || quad_last_[x]) return false;
        std::uint32_t last = 0;
        bool found = false;
        for (std::uint32_t b = i.pc + 4; b < end; b += 4) {
            if (!p_.is_code(b) || labels_.count(b) || options_.probes.count(b) || options_.toggles.count(b)) break;
            const Insn n = at(b);
            if (flow(n.op) != Flow::None) break;
            if (n.op == Lq && n.rt() == x) {
                found = n.rs() != x && last != 0;
                break;
            }
            if (n.op == Sq && n.rt() == x) {
                if (n.rs() == x) break;
                last = b;
                continue;
            }
            if (!quad_passes(n, x)) break;
        }
        if (!found) return false;
        if (!quad_scope_end_) {
            line("{");
            quad_declared_ = 0;
        }
        if (!(quad_declared_ & (1u << x))) {
            line(std::format("ps2::Quad ps2_q{};", x));
            quad_declared_ |= 1u << x;
        }
        quad_scope_end_ = std::max(quad_scope_end_, last);
        quad_last_[x] = last;
        line(std::format("{}({} & ~15u, ps2_q{});", mem("ldq", i), address(i), x));
        return true;
    }
    // (after the instruction at a: the quadwords' scope ends with the last store of them)
    void quad_after(std::uint32_t a) {
        if (quad_scope_end_ && a >= quad_scope_end_) {
            line("}");
            quad_scope_end_ = 0;
        }
    }
    void quad_reset() {
        if (quad_scope_end_) throw std::logic_error("a quadword's copy left open");
        for (std::uint32_t &q : quad_last_) q = 0;
    }

    // The unit's time left (Cpu::budget) is a local of its function (ps2/unit_memory.hpp, PS2_SPEND): a block's
    // instructions come off a register, not off the Cpu in memory with a load and a store. The Cpu's own number is what
    // everything outside the function goes by, so the local is written out (PS2_OUT) before every way out of the
    // function and before every call that is handed the Cpu, and read back (PS2_IN) after such a call. They are put
    // around what the unit's text has of those, once it is all written: every return, and every statement that calls
    // with `c` as its first argument, except the helpers that neither look at the time nor change it. (A load or
    // store that is not main memory's does the same inside its helper; PS2_LATE inside its own.)
    static std::string budget_synced(const std::string &text) {
        std::string out;
        out.reserve(text.size() + text.size() / 8);
        std::size_t line_start = 0;
        while (line_start < text.size()) {
            std::size_t line_end = text.find('\n', line_start);
            if (line_end == std::string::npos) line_end = text.size();
            std::string l = text.substr(line_start, line_end - line_start);
            if (l.find("(c") != std::string::npos || l.find("return") != std::string::npos) {
                // (a statement that returns a call's value, `return f(c, ...);`, is a way out: the call is not wrapped again)
                std::string done;
                std::size_t at = 0;
                while (at < l.size()) {
                    const std::size_t ret = l.find("return", at);
                    const std::size_t semi = ret == std::string::npos ? std::string::npos : l.find(';', ret);
                    const std::string piece = l.substr(at, ret == std::string::npos ? std::string::npos : ret - at);
                    done += wrap_calls(piece);
                    if (ret == std::string::npos) break;
                    // back over an attribute that belongs to the return
                    static const std::string tail = "[[clang::musttail]] ";
                    std::string attr;
                    if (done.size() >= tail.size() && done.compare(done.size() - tail.size(), tail.size(), tail) == 0) {
                        done.erase(done.size() - tail.size());
                        attr = tail;
                    }
                    const std::size_t stop = semi == std::string::npos ? l.size() : semi + 1;
                    done += "{ PS2_OUT; " + attr + l.substr(ret, stop - ret) + " }";
                    at = stop;
                }
                l = done;
            }
            out += l;
            if (line_end < text.size()) out += '\n';
            line_start = line_end + 1;
        }
        return out;
    }
    // (the calls of a piece of a line that holds no return)
    static std::string wrap_calls(const std::string &piece) {
        static const char *const quiet[] = {"fpu_compare", "mmi::mult", "mmi::multu", "mmi::div", "mmi::divu", "mmi::madd", "mmi::maddu", "lqc2_vu", "sqc2_vu",
                                            "cfc1",        "cfc2",      "cpcond0",    "vu0_busy", "bad_entry"};
        std::string out;
        std::size_t at = 0;
        for (;;) {
            // the next "name(c," or "name(c)" that starts a statement
            std::size_t open = std::string::npos;
            for (std::size_t k = piece.find("(c", at); k != std::string::npos; k = piece.find("(c", k + 1)) {
                const char next = k + 2 < piece.size() ? piece[k + 2] : '\0';
                if (next == ',' || next == ')') {
                    open = k;
                    break;
                }
            }
            if (open == std::string::npos) break;
            std::size_t name = open;
            while (name > at && (std::isalnum(static_cast<unsigned char>(piece[name - 1])) || piece[name - 1] == '_' || piece[name - 1] == ':')) --name;
            const std::string called = piece.substr(name, open - name);
            // the statement: the call must be what the statement starts with and end it (its value unused); anything
            // else (a call inside an expression) is one of the quiet ones or does not occur
            std::size_t close = open, depth = 0;
            for (; close < piece.size(); ++close) {
                if (piece[close] == '(') ++depth;
                else if (piece[close] == ')' && --depth == 0) break;
            }
            // (what a statement can come after: another's end, a block's start or end, an if's condition, an else)
            std::size_t before = name;
            while (before > 0 && piece[before - 1] == ' ') --before;
            const bool starts = before == 0 || piece[before - 1] == ';' || piece[before - 1] == '{' || piece[before - 1] == '}' || piece[before - 1] == ')' ||
                                (before >= 4 && piece.compare(before - 4, 4, "else") == 0);
            const bool statement = starts && close + 1 < piece.size() && piece[close + 1] == ';';
            bool is_quiet = called.empty();
            for (const char *q : quiet) is_quiet = is_quiet || called == q;
            if (is_quiet || called == "eret") {  // (eret's line has its own)
                out += piece.substr(at, close + 1 - at);
                at = close + 1;
                continue;
            }
            if (!statement) {
                // (a call inside an expression, MFC0's of the count: it sees the time; none of them changes it)
                out += piece.substr(at, name - at) + "(PS2_OUT, " + piece.substr(name, close + 1 - name) + ")";
                at = close + 1;
                continue;
            }
            out += piece.substr(at, name - at) + "{ PS2_OUT; " + piece.substr(name, close + 2 - name) + " PS2_IN; }";
            at = close + 2;
        }
        out += piece.substr(at);
        return out;
    }

    // A labelled delay slot is something the code can be entered at, so the branch in front of it skips it with a goto to the
    // instruction after it (see write_unit). That instruction needs its label even when the slot only got its label later in the
    // scan, from a branch further down that goes back to the slot: the first pass over the unit has passed the branch by then.
    // A label that is new here can be the label of another delay slot, so the pass runs until nothing is added.
    void label_after_slots() {
        const std::uint32_t end = base_ + layout_.size();
        for (bool added = true; added;) {
            added = false;
            for (std::uint32_t a = base_; a < end; a += 4) {
                if (!p_.is_code(a) || !p_.is_code(a + 4) || !labels_.count(a + 4) || labels_.count(a + 8) || !in_unit(a + 8) || !p_.is_code(a + 8)) continue;
                const Insn i = at(a);
                const Flow fl = flow(i.op);
                if (!has_delay_slot(i.op) || fl == Flow::Jump || fl == Flow::JumpRegister || complex_slot(at(a + 4))) continue;
                labels_.insert(a + 8);
                added = true;
            }
        }
    }

    // Both versions of a switched instruction, chosen by the game variable when it runs. Only plain instructions can be
    // switched (no branch, no delay slot).
    void toggled(const Insn &i, const Toggle &t) {
        const Insn alt = decode(t.word, i.pc);
        if (flow(alt.op) != Flow::None || alt.op == Invalid) throw std::runtime_error(std::format("toggle at {:08X}: the other version is not a plain instruction", i.pc));
        line(std::format("if (ld16({}) == {}u) {{", hex(t.cond_addr), t.value));
        simple(alt);
        line("} else {");
        simple(i);
        line("}");
    }

    // ---- the register cache -----------------------------------------------------------------------------------------------
    // The low 64 bits of the general registers are kept in locals of the unit's function (g1 to g31) for as long as the code
    // stays inside the function: a local is written back to the Cpu only where something else can look at the Cpu (a call,
    // a helper that is handed the Cpu, a way out of the function), and read from the Cpu only where the function is entered
    // and after such a call. Between those the C++ compiler has plain locals to work with, across blocks and around loops:
    // it cannot keep a field of the Cpu in a host register across a store to guest memory, which may alias anything, and a
    // 32-bit host pays that with a load, a store and a store of the sign extension for every instruction.
    //
    // Which registers to write back and which to read is not known while the text is written, so the text gets marks
    // (back(), again(), edge()) and what the code does to the registers is noted beside it (note()): reads, writes, labels,
    // jumps, ends, the pieces that run on a condition. held() works the marks out once the unit is whole:
    //  - a register is read after a call, or where the unit is entered, if some path from there reads it before writing it;
    //  - a register is written back, where the code leaves or calls, if its local was written since the last time;
    //  - a label has the set of registers its code takes in their locals: the ones read after it, and the ones worth
    //    keeping (written on a path into it and held on every path; for the head of a loop, written on a path round the
    //    loop). Every jump to the label and the code that runs into it get a mark for what differs on that path: a
    //    register the label does not take is written back there if its local was written, one it takes is read there
    //    if the path does not hold it.
    // A label the unit can be entered at from outside (and from code written on the Cpu's fields) has an entry beside it
    // that reads the label's registers and goes to it (E_...).
    //
    // What an instruction writes is also known to be a sign-extended 32-bit value or not, as far as the straight line shows,
    // so a compare of two such values is one of 32 bits. A register used whole (c.r[n]: the 128-bit instructions, the
    // unaligned loads) is written back before the line and read again after it. In the environment: PS2_EE_REGCACHE=0 writes
    // every access as a Cpu field; PS2_EE_HELD=0 holds nothing across a label (to tell a fault of the above from another).
    // With CodegenOptions::held_units only the units named there hold registers across labels: the entries and the paths
    // that leave make the code larger, which a unit that is seldom run does not pay back.
    bool cached() const { return cache_on_ && !direct_ && !collecting_; }

    enum class Ev : std::uint8_t { Use, Def, Label, Goto, End, Sync, Inval, Open, Close };
    struct Event {
        Ev kind;
        std::uint32_t arg;   // Use, Def: the register; Label, Goto: the address; Sync, Inval: the number of the mark
        std::uint32_t mask;  // Sync, Inval: the registers it is about; Label, Goto: the number of the path's mark
        bool clears;         // Sync: the code goes on after it with those registers written back; Goto: a jump backwards;
                             // Def: what is written is a sign-extended 32-bit value
    };
    static constexpr std::uint32_t kAllRegs = 0xFFFFFFFEu;

    bool noting() const { return cache_on_ && !collecting_ && !trial_; }
    void note(Ev kind, std::uint32_t arg = 0, std::uint32_t mask = 0, bool clears = false) const {
        if (noting()) events_.push_back({kind, arg, mask, clears});
    }
    // A mark where registers are written back to the Cpu. `clears`: the code goes on from here (a call follows); otherwise
    // the mark is on a path that leaves.
    std::string back(std::uint32_t mask, bool clears) const {
        if (!noting()) return {};
        note(Ev::Sync, backs_, mask, clears);
        return std::format("/*@W{}@*/", backs_++);
    }
    // A mark where the Cpu's registers are read into the locals again: the locals of `mask` are stale before it.
    std::string again(std::uint32_t mask) const {
        if (!noting()) return {};
        note(Ev::Inval, agains_, mask);
        return std::format("/*@R{}@*/", agains_++);
    }
    std::string leave() const { return cached() ? back(kAllRegs, false) : std::string(); }
    // The mark of a path into a label: a jump to it, or the code in front of it running into it.
    std::string edge(Ev kind, std::uint32_t a, bool backwards) const {
        if (!noting()) return {};
        note(kind, a, edges_, backwards);
        return std::format("/*@G{}@*/", edges_++);
    }
    void put(const std::string &text) {
        if (!text.empty()) out_ << "    " << text << "\n";
    }
    // The label to enter the unit at `a` with nothing in the locals.
    std::string entered(std::uint32_t a) {
        if (!cache_on_) return label(a);
        stubs_.insert(a);
        return std::format("E_{:08X}", a);
    }
    // A goto to a label of this unit.
    std::string go(std::uint32_t t, bool backwards) {
        if (!cached()) return "goto " + entered(t) + ";";
        const std::string before = edge(Ev::Goto, key(t), backwards);
        note(Ev::End);
        return before + "goto " + lab(t) + ";";
    }

    void need(std::uint32_t r) const { note(Ev::Use, r); }

    std::string w(std::uint32_t r) const {
        if (!r) return "0u";
        if (!cached()) return std::format("c.r[{}].w[0]", r);
        need(r);
        return std::format("static_cast<std::uint32_t>(g{})", r);
    }
    std::string d(std::uint32_t r) const {
        if (!r) return "0ull";
        if (!cached()) return std::format("c.r[{}].d[0]", r);
        need(r);
        return std::format("g{}", r);
    }
    std::string sd(std::uint32_t r) const {
        if (!r) return "0ll";
        if (!cached()) return std::format("c.r[{}].sd[0]", r);
        need(r);
        return std::format("static_cast<std::int64_t>(g{})", r);
    }
    std::string reg(std::uint32_t r) const {
        if (cached() && r) whole_.insert(r);
        return std::format("c.r[{}]", r);
    }
    // The register holds a sign-extended 32-bit value, as far as this stretch of code shows.
    bool sx(std::uint32_t r) const { return r == 0 || (cached() && sx_[r]); }

    void wrote(std::uint32_t r, bool sign_extended) {
        if (in_cond_ && !cond_saved_.count(r)) cond_saved_[r] = sx_[r];
        sx_[r] = sign_extended;
        note(Ev::Def, r, 0, sign_extended);
    }

    // Nothing is known of the registers' values from here (a label, a call).
    void forget() {
        sx_.fill(false);
        whole_.clear();
    }

    // A piece of code that runs on a condition and always leaves (the delay slot and the jump of a branch-likely): after it
    // the registers it wrote are what they were before.
    void begin_cond() {
        in_cond_ = true;
        cond_saved_.clear();
        note(Ev::Open);
    }
    void end_cond() {
        for (const auto &[r, was] : cond_saved_) sx_[r] = was;
        cond_saved_.clear();
        in_cond_ = false;
        note(Ev::Close);
    }

    // Code written the old way, on the Cpu's fields, with nothing held in locals around it.
    struct Barrier {
        Generator &g;
        bool was;
        explicit Barrier(Generator &gen) : g(gen), was(gen.direct_) {
            if (!was && g.cache_on_ && !g.collecting_) {
                g.put(g.back(kAllRegs, true));
                g.forget();
            }
            g.direct_ = true;
        }
        ~Barrier() {
            g.direct_ = was;
            if (!was && g.cache_on_ && !g.collecting_) g.put(g.again(kAllRegs));
        }
    };

    // The unit's text with its marks worked out (see the register cache above). What note() wrote down is cut into
    // pieces of straight code; a piece ends at a label, a jump, an end and where a conditional piece opens.
    std::string held(const std::string &text) const {
        struct Node {
            std::vector<std::uint32_t> events;
            std::vector<std::uint32_t> next;   // the pieces that go on from this one as it ends (not through a label)
            std::vector<std::uint32_t> paths;  // the paths into labels that leave from its end
            std::uint32_t live_in{}, valid{}, dirty{};
            bool label{}, reached{};
            std::uint32_t address{};
        };
        struct Path {
            std::uint32_t to{};
            bool backwards{}, reached{};
            std::uint32_t valid{}, dirty{};
        };
        struct Label {
            std::uint32_t node{};
            std::vector<std::uint32_t> paths;
            std::uint32_t takes{}, dirty{};
            bool loop{};
            bool called{};  // a function that is called: its entry is run every time, an entry to go on at is not
        };
        std::vector<Node> nodes(1);
        std::vector<Path> paths(edges_);
        std::map<std::uint32_t, Label> labels;
        std::vector<std::uint32_t> open;
        std::uint32_t cur = 0;
        bool ended = true;
        const auto fresh = [&] {
            nodes.emplace_back();
            return static_cast<std::uint32_t>(nodes.size() - 1);
        };
        for (std::uint32_t k = 0; k < events_.size(); ++k) {
            const Event &e = events_[k];
            switch (e.kind) {
            case Ev::Label: {
                const std::uint32_t n = fresh();
                paths[e.mask].to = e.arg;
                if (!ended) nodes[cur].paths.push_back(e.mask);
                nodes[n].label = true;
                nodes[n].address = e.arg;
                labels[e.arg].node = n;
                cur = n;
                ended = false;
                break;
            }
            case Ev::Goto: {
                paths[e.mask].to = e.arg;
                paths[e.mask].backwards = e.clears;
                if (!ended) nodes[cur].paths.push_back(e.mask);
                const std::uint32_t n = fresh();
                if (!ended) nodes[cur].next.push_back(n);
                cur = n;
                break;
            }
            case Ev::End:
                cur = fresh();
                ended = true;
                break;
            case Ev::Open: {
                const std::uint32_t inside = fresh(), after = fresh();
                if (!ended) {
                    nodes[cur].next.push_back(inside);
                    nodes[cur].next.push_back(after);
                }
                open.push_back(after);
                open.push_back(ended);
                cur = inside;
                break;
            }
            case Ev::Close: {
                if (open.empty()) throw std::logic_error("register cache: a conditional piece closed that was not open");
                if (!ended) throw std::logic_error("register cache: a conditional piece that goes on into the code after it");
                ended = open.back() != 0;
                open.pop_back();
                cur = open.back();
                open.pop_back();
                break;
            }
            default:
                nodes[cur].events.push_back(k);
                break;
            }
        }
        if (!open.empty()) throw std::logic_error("register cache: a conditional piece left open");
        for (std::uint32_t k = 0; k < paths.size(); ++k) {
            const auto it = labels.find(paths[k].to);
            if (it == labels.end()) throw std::logic_error(std::format("register cache: a goto to {:08X}, which has no label", paths[k].to));
            it->second.paths.push_back(k);
            if (paths[k].backwards) it->second.loop = true;
        }
        // (what can be reached from the entries)
        {
            std::vector<std::uint32_t> todo;
            for (const std::uint32_t a : stubs_) {
                const auto it = labels.find(a);
                if (it == labels.end()) throw std::logic_error(std::format("register cache: an entry at {:08X}, which has no label", a));
                it->second.called = call_targets_.count(a) != 0 && !thread_targets_.count(a);
                nodes[it->second.node].reached = true;
                todo.push_back(it->second.node);
            }
            while (!todo.empty()) {
                const std::uint32_t j = todo.back();
                todo.pop_back();
                const auto reach = [&](std::uint32_t s) {
                    if (nodes[s].reached) return;
                    nodes[s].reached = true;
                    todo.push_back(s);
                };
                for (const std::uint32_t s : nodes[j].next) reach(s);
                for (const std::uint32_t p : nodes[j].paths) {
                    paths[p].reached = true;
                    reach(labels[paths[p].to].node);
                }
            }
        }

        // backwards: the registers that may be read before they are written
        std::vector<std::uint32_t> written(backs_, 0), read(agains_, 0);
        for (bool changed = true; changed;) {
            changed = false;
            for (std::size_t j = nodes.size(); j-- > 0;) {
                Node &n = nodes[j];
                std::uint32_t live = 0;
                for (const std::uint32_t s : n.next) live |= nodes[s].live_in;
                for (const std::uint32_t p : n.paths) live |= nodes[labels[paths[p].to].node].live_in;
                for (std::size_t q = n.events.size(); q-- > 0;) {
                    const Event &e = events_[n.events[q]];
                    if (e.kind == Ev::Def) live &= ~(1u << e.arg);
                    else if (e.kind == Ev::Use) live |= 1u << e.arg;
                    else if (e.kind == Ev::Inval) {
                        read[e.arg] = live & e.mask;
                        live &= ~e.mask;
                    }
                }
                if (live != n.live_in) {
                    n.live_in = live;
                    changed = true;
                }
            }
        }
        // forwards: the registers a piece holds in their locals (valid) and the ones of them whose local was written
        // since it was last written back (dirty); what the labels take grows until nothing changes
        const auto run = [&](Node &n, std::uint32_t &valid, std::uint32_t &dirty, bool last) {
            for (const std::uint32_t k : n.events) {
                const Event &e = events_[k];
                if (e.kind == Ev::Def) {
                    valid |= 1u << e.arg;
                    dirty |= 1u << e.arg;
                } else if (e.kind == Ev::Sync) {
                    if (last) written[e.arg] = dirty & e.mask;
                    if (e.clears) dirty &= ~e.mask;
                } else if (e.kind == Ev::Inval) {
                    valid = (valid & ~e.mask) | read[e.arg];
                    dirty &= ~e.mask;
                } else if (e.kind == Ev::Use && last && !(valid >> e.arg & 1u)) {
                    throw std::logic_error(std::format("register cache: r{} is read where its local does not hold it", e.arg));
                }
            }
        };
        // (the labels' sets grow from pass to pass; for the sets as they are, what is dirty is worked out from nothing)
        for (bool grew = true; grew;) {
            for (Node &n : nodes) n.dirty = 0;
            for (Path &p : paths) p.dirty = 0;
            for (auto &[a, l] : labels) l.dirty = 0;
            for (bool changed = true; changed;) {
                changed = false;
                for (Node &n : nodes) {
                    if (!n.reached) continue;
                    std::uint32_t valid = n.valid, dirty = n.dirty;
                    if (n.label) {
                        const Label &l = labels[n.address];
                        valid = l.takes;
                        dirty = l.dirty;
                    }
                    run(n, valid, dirty, false);
                    for (const std::uint32_t s : n.next) {
                        Node &to = nodes[s];
                        if (to.valid != valid || to.dirty != dirty) changed = true;
                        to.valid = valid;
                        to.dirty = dirty;
                    }
                    for (const std::uint32_t p : n.paths) {
                        Path &path = paths[p];
                        if (path.valid != valid || path.dirty != dirty) changed = true;
                        path.valid = valid;
                        path.dirty = dirty;
                    }
                }
                // what is dirty at a label: what is on every path into it; for the head of a loop also what is on a
                // path round the loop. (The rest is written back on the path it is dirty on.)
                for (auto &[a, l] : labels) {
                    if (!nodes[l.node].reached) continue;
                    std::uint32_t every = ~0u, round = 0;
                    bool some = false;
                    for (const std::uint32_t p : l.paths) {
                        if (!paths[p].reached) continue;
                        some = true;
                        every &= paths[p].dirty;
                        if (paths[p].backwards) round |= paths[p].dirty;
                    }
                    if (!some || (l.called && !l.loop)) every = 0;
                    const std::uint32_t dirty = (every | round) & l.takes;
                    if (dirty != l.dirty) {
                        l.dirty = dirty;
                        changed = true;
                    }
                }
            }
            grew = false;
            for (auto &[a, l] : labels) {
                if (!nodes[l.node].reached) continue;
                std::uint32_t takes = l.takes | nodes[l.node].live_in;
                if (!local_) {
                    std::uint32_t all = ~0u, any = 0, round = 0;
                    bool some = false;
                    for (const std::uint32_t p : l.paths) {
                        if (!paths[p].reached) continue;
                        some = true;
                        all &= paths[p].valid;
                        any |= paths[p].dirty;
                        if (paths[p].backwards) round |= paths[p].dirty;
                    }
                    if (some && (l.loop || !l.called)) takes |= all & any;
                    if (l.loop) takes |= round;
                }
                if (takes != l.takes) {
                    l.takes = takes;
                    grew = true;
                }
            }
        }
        for (Node &n : nodes) {
            if (!n.reached) continue;
            std::uint32_t valid = n.valid, dirty = n.dirty;
            if (n.label) {
                const Label &l = labels[n.address];
                valid = l.takes;
                dirty = l.dirty;
            }
            run(n, valid, dirty, true);
        }
        // The registers that hold a sign-extended 32-bit value, by where the code is (not only along one straight line,
        // which is what the lines themselves know, sx_): one written so on every path into a label is so at the label.
        // A register written back where it is such a value is written from its low half: the compiler then need not
        // keep its upper half from where it was made, across the blocks between, in a register of its own or on the
        // stack. (Assumed of every label that is not entered from outside, and taken back until nothing changes.)
        // PS2_EE_NARROW=0: every register is written back whole.
        std::vector<std::uint32_t> narrow(backs_, 0), node_sx(nodes.size(), 0), path_sx(paths.size(), 0);
        if (narrow_on_) {
            std::map<std::uint32_t, std::uint32_t> label_sx;
            for (const auto &[a, l] : labels) label_sx[a] = stubs_.count(a) ? 0u : ~0u;
            for (std::size_t j = 1; j < nodes.size(); ++j) node_sx[j] = ~0u;
            const auto pass = [&](const Node &n, std::uint32_t sx, bool last) {
                std::uint32_t dirty = n.label ? labels[n.address].dirty : n.dirty;
                for (const std::uint32_t k : n.events) {
                    const Event &e = events_[k];
                    if (e.kind == Ev::Def) {
                        sx = e.clears ? sx | (1u << e.arg) : sx & ~(1u << e.arg);
                        dirty |= 1u << e.arg;
                    } else if (e.kind == Ev::Sync) {
                        if (last) narrow[e.arg] = sx & dirty & e.mask;
                        if (e.clears) dirty &= ~e.mask;
                    } else if (e.kind == Ev::Inval) {
                        sx &= ~e.mask;
                        dirty &= ~e.mask;
                    }
                }
                return sx;
            };
            for (bool changed = true; changed;) {
                changed = false;
                for (std::size_t j = 0; j < nodes.size(); ++j) {
                    const Node &n = nodes[j];
                    if (!n.reached) continue;
                    const std::uint32_t sx = pass(n, n.label ? label_sx[n.address] : node_sx[j], false);
                    for (const std::uint32_t t : n.next)
                        if (node_sx[t] != sx) {
                            node_sx[t] = sx;
                            changed = true;
                        }
                    for (const std::uint32_t p : n.paths) {
                        // (a register the path does not hold is read from the Cpu where the label takes it: not known)
                        const std::uint32_t known = sx & paths[p].valid;
                        if (path_sx[p] != known) {
                            path_sx[p] = known;
                            changed = true;
                        }
                    }
                }
                for (auto &[a, l] : labels) {
                    if (!nodes[l.node].reached || stubs_.count(a)) continue;
                    std::uint32_t every = ~0u;
                    bool some = false;
                    for (const std::uint32_t p : l.paths) {
                        if (!paths[p].reached) continue;
                        some = true;
                        every &= path_sx[p];
                    }
                    if (!some) every = 0;
                    every &= label_sx[a];
                    if (every != label_sx[a]) {
                        label_sx[a] = every;
                        changed = true;
                    }
                }
            }
            for (std::size_t j = 0; j < nodes.size(); ++j)
                if (nodes[j].reached) pass(nodes[j], nodes[j].label ? label_sx[nodes[j].address] : node_sx[j], true);
            found_sx_.clear();
            for (const auto &[a, l] : labels)
                if (nodes[l.node].reached && label_sx[a]) found_sx_[a] = label_sx[a];
        }
        // (an Inval in a piece nothing reaches reads nothing)
        {
            std::vector<bool> seen(agains_, false);
            for (const Node &n : nodes)
                if (n.reached)
                    for (const std::uint32_t k : n.events)
                        if (events_[k].kind == Ev::Inval) seen[events_[k].arg] = true;
            for (std::uint32_t k = 0; k < agains_; ++k)
                if (!seen[k]) read[k] = 0;
        }

        // (PS2_EE_MIX: the code counts the registers it writes back, reads after a call and reads where it is entered,
        // and the times it is entered: ps2::g_held)
        // (PS2_EE_MIX=call, leave, edge or whole: only the registers written back before a call, where the code leaves,
        // on a path into a label, or around a line that uses registers whole)
        static const std::string only = [] { const char *e = std::getenv("PS2_EE_MIX"); return std::string(e ? e : ""); }();
        std::vector<char> kinds(backs_, 'l');
        for (const Event &e : events_)
            if (e.kind == Ev::Sync) kinds[e.arg] = !e.clears ? 'l' : e.mask == kAllRegs ? 'c' : 'w';
        const auto backs = [&](std::uint32_t mask, char kind, std::uint32_t low = 0) {
            std::string out;
            for (std::uint32_t r = 1; r < 32; ++r)
                if (mask >> r & 1u)
                    out += low >> r & 1u ? std::format("c.r[{0}].sd[0] = static_cast<std::int32_t>(static_cast<std::uint32_t>(g{0})); ", r)
                                         : std::format("c.r[{0}].d[0] = g{0}; ", r);
            const bool counted = only == "1" || (only == "call" && kind == 'c') || (only == "leave" && kind == 'l') || (only == "edge" && kind == 'e') || (only == "whole" && kind == 'w');
            if (mix_on_ && mask && counted) out += std::format("ps2::g_held[0] += {}; ", std::popcount(mask));
            return out;
        };
        const auto reads = [&](std::uint32_t mask, int which) {
            std::string out;
            for (std::uint32_t r = 1; r < 32; ++r)
                if (mask >> r & 1u) out += std::format("g{0} = c.r[{0}].d[0]; ", r);
            if (mix_on_ && mask) out += std::format("ps2::g_held[{}] += {}; ", which, std::popcount(mask));
            if (mix_on_ && which == 2) out += "++ps2::g_held[3]; ";
            return out;
        };
        std::string out;
        out.reserve(text.size() + text.size() / 4);
        std::size_t from = 0;
        for (std::size_t mark = text.find("/*@"); mark != std::string::npos; mark = text.find("/*@", from)) {
            out.append(text, from, mark - from);
            const std::size_t end = text.find("@*/", mark);
            const std::string name = text.substr(mark + 3, end - mark - 3);
            from = end + 3;
            if (name == "STUBS") {
                for (const std::uint32_t a : stubs_) out += std::format("E_{:08X}: {}goto {};\n", a, reads(labels[a].takes, 2), label(a));
                if (from < text.size() && text[from] == '\n') ++from;
            } else if (name[0] == 'W') {
                out += backs(written[std::stoul(name.substr(1))], kinds[std::stoul(name.substr(1))], narrow[std::stoul(name.substr(1))]);
            } else if (name[0] == 'R') {
                out += reads(read[std::stoul(name.substr(1))], 1);
            } else {
                const Path &path = paths[std::stoul(name.substr(1))];
                if (!path.reached) continue;
                const Label &to = labels[path.to];
                out += backs(path.dirty & ~to.dirty, 'e', path_sx[std::stoul(name.substr(1))]) + reads(to.takes & ~path.valid, 1);
            }
        }
        out.append(text, from, std::string::npos);
        return out;
    }

    // A call that is handed the Cpu can read and write any register. (A few that are known not to are let through.)
    static bool is_barrier(const std::string &t) {
        static const char *const safe[] = {"fpu_compare", "lqc2_vu", "sqc2_vu", "mmi::mult", "mmi::multu", "mmi::div", "mmi::divu", "mmi::madd", "mmi::maddu"};
        for (std::size_t at = t.find("(c"); at != std::string::npos; at = t.find("(c", at + 1)) {
            const char next = at + 2 < t.size() ? t[at + 2] : '\0';
            if (next != ',' && next != ')') continue;
            bool ok = false;
            for (const char *name : safe) {
                const std::size_t n = std::strlen(name);
                if (at >= n && t.compare(at - n, n, name) == 0) ok = true;
            }
            if (!ok) return true;
        }
        return false;
    }

    // Whether an instruction in a delay slot can go into the branch's line with the cache on: it hands the Cpu to nothing and
    // uses no register whole. (Found by writing it once into nothing.)
    bool cacheable(const Insn &ds) {
        if (ds.op == Invalid || !cached()) return false;
        const auto sign = sx_;
        const auto whole = whole_;
        const std::uint32_t pending = pending_;
        trial_ = true;
        trial_bad_ = false;
        simple(ds);
        trial_ = false;
        sx_ = sign;
        whole_ = whole;
        pending_ = pending;
        return !trial_bad_;
    }

    // `managed`: a line of control flow that writes the registers back itself where it leaves. True comes back for a line that
    // handed the Cpu to something: nothing is held after it.
    bool line(const std::string &text, bool managed = false) {
        if (collecting_) return false;
        if (!cache_on_ || direct_) {
            if (capture_) *capture_ += text + " ";
            else out_ << "    " << text << "\n";
            return false;
        }
        const bool barrier = !managed && is_barrier(text);
        if (trial_) {
            trial_bad_ = trial_bad_ || barrier || !whole_.empty();
            whole_.clear();
            return barrier;
        }
        if (capture_) {
            if (barrier || !whole_.empty()) throw std::logic_error("register cache: a delay slot that needs the Cpu: " + text);
            *capture_ += text + " ";
            return false;
        }
        std::string before, after;
        if (barrier) {
            before = back(kAllRegs, true);
            after = again(kAllRegs);
        } else if (!whole_.empty()) {
            std::uint32_t mask = 0;
            for (const std::uint32_t r : whole_) {
                mask |= 1u << r;
                sx_[r] = false;
            }
            before = back(mask, true);
            after = again(mask);
        }
        out_ << "    " << before << text << (after.empty() ? "" : " ") << after << "\n";
        whole_.clear();
        if (barrier) forget();
        return barrier;
    }

    // r31 (or a JALR's register) = the return address, as text for a line of control flow.
    std::string link_text(std::uint32_t r, std::uint32_t ret) {
        if (!cached()) return std::format("c.r[{}].sd[0] = static_cast<std::int32_t>({});", r, pc(ret));
        wrote(r, true);
        return std::format("g{} = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>({})));", r, pc(ret));
    }

    void flush() {
        if (pending_) line(std::format("PS2_SPEND({});", pending_) + mix_text());
        pending_ = 0;
    }

    // PS2_EE_MIX=1 (in eerecomp's environment): the code counts what kinds of instructions it runs (ps2::g_mix, printed as
    // the runner ends): 0 integer, 1 load/store, 2 FPU, 3 COP2, 4 128-bit, 5 multiply/divide, 6 branch, 7 call.
    void mix_note(const Insn &i) {
        if (!mix_on_) return;
        const std::string_view n = name(i.op);
        int k = 0;
        switch (i.op) {
        case Lb: case Lh: case Lwl: case Lw: case Lbu: case Lhu: case Lwr: case Lwu: case Sb: case Sh: case Swl: case Sw: case Sdl: case Sdr: case Swr:
        case Lwc1: case Lqc2: case Ld: case Swc1: case Sqc2: case Sd: case Ldl: case Ldr: case Lq: case Sq: k = 1; break;
        case Mult: case Multu: case Div: case Divu: case Mult1: case Multu1: case Div1: case Divu1: case Madd: case Maddu: case Madd1: case Maddu1: k = 5; break;
        case Jal: case Jalr: k = 7; break;
        case Mfc1: case Cfc1: case Mtc1: case Ctc1: k = 2; break;
        case Qmfc2: case Cfc2: case Qmtc2: case Ctc2: k = 3; break;
        default:
            if (flow(i.op) != Flow::None) k = 6;
            else if (n.size() > 1 && n[0] == 'V') k = 3;
            else if (n.size() > 1 && n[0] == 'P' && n != "Pref") k = 4;
            else if (n.ends_with("S") || n == "CF" || n == "CEq" || n == "CLt" || n == "CLe" || n == "CvtSW" || n == "CvtWS") k = 2;
            break;
        }
        ++mix_[k];
    }
    std::string mix_text() {
        std::string text;
        if (!mix_on_) return text;
        for (int k = 0; k < 8; ++k) {
            if (mix_[k]) text += std::format(" ps2::g_mix[{}] += {};", k, mix_[k]);
            mix_[k] = 0;
        }
        return text;
    }

    void exit_to(std::uint32_t a) {
        flush();
        if (p_.is_code(a)) {
            line(std::format("{}[[clang::musttail]] return {}(c, {}u, depth);", rebase(), unit_name(layout_.unit_of(a)), id_of(a)));
        } else {
            line(std::format("c.pc = {}; [[clang::musttail]] return dispatch(c, 0u, depth);", pc(a)));
        }
        note(Ev::End);
    }

    // The last line of defence against a goto to a label that the unit does not have, which the C++ compiler rejects and so
    // stops the build of the whole game (issue #55): code of this unit that no scan of write_unit labelled leaves through the
    // dispatcher, like any address the translation does not serve. Which one does shows in the note generate() prints.
    bool have_label(std::uint32_t a) const { return labels_.count(a) != 0; }

    std::string unserved(std::uint32_t t) {
        ++unserved_;
        return std::format("c.pc = {}; [[clang::musttail]] return dispatch(c, 0u, depth);", pc(t));
    }

    void leave_by_dispatch(std::uint32_t t) {
        flush();
        line(unserved(t));
        note(Ev::End);
    }

    // The text that goes to `t` and never comes back: a goto inside the unit, with the registers left in their locals, or
    // a way out of it with the registers written back first. A jump backwards looks at the time first, and leaves if
    // the time is up (the registers are written back on that path only).
    std::string jump(std::uint32_t t, std::uint32_t from) {
        const bool here = cached();
        std::string check;
        if (t <= from) {
            if (here) note(Ev::Open);
            const std::string out = leave();
            if (here) note(Ev::End);
            if (here) note(Ev::Close);
            check = std::format("if (PS2_LATE) {{ {}c.pc = {} | kUnwind; return; }} ", out, pc(t));
        }
        if (in_unit(t) && p_.is_code(t)) {
            if (have_label(t)) return check + go(t, t <= from);
            const std::string out = leave();
            if (here) note(Ev::End);
            return check + out + unserved(t);
        }
        const std::string out = leave();
        if (here) note(Ev::End);
        if (p_.is_code(t))
            return check + out + std::format("{}[[clang::musttail]] return {}(c, {}u, depth);", rebase(), unit_name(layout_.unit_of(t)), id_of(t));
        return out + std::format("c.pc = {}; [[clang::musttail]] return dispatch(c, 0u, depth);", pc(t));
    }

    std::string call_to(std::uint32_t t, std::uint32_t ret) {
        std::string invoke;
        if (p_.is_code(t))
            invoke = relocatable_ ? std::format("if (depth < kMaxDepth) {{ c.base = B; {}(c, {}u, depth + 1u); }} else {{ c.pc = {}; return; }}",
                                                unit_name(layout_.unit_of(t)), id_of(t), pc(t))
                                  : std::format("if (depth < kMaxDepth) {}(c, {}u, depth + 1u); else {{ c.pc = {}; return; }}",
                                                unit_name(layout_.unit_of(t)), id_of(t), pc(t));
        else
            invoke = std::format("call(c, {}, depth + 1u);", pc(t));
        if (options_.count_calls) invoke = std::format("count_call({}); ", pc(t)) + invoke;
        if (mix_on_ && cache_on_) invoke = std::format("++ps2::g_held[{}]; ", p_.is_code(t) && layout_.unit_of(t) == layout_.unit_of(base_) ? 4 : 5) + invoke;
        return invoke + std::format(" if (c.pc != {}) [[unlikely]] return;", pc(ret));
    }

    // The host's function for the game's function at t, if this image has one.
    const NativeFunction *native_of(std::uint32_t t) const {
        const auto n = options_.natives.find(t);
        if (n == options_.natives.end() || prefix_.compare(0, n->second.image.size(), n->second.image) != 0) return nullptr;
        return &n->second;
    }
    // The call of a function the host has its own code for, in place of call_to(): it counts the instructions the
    // game's function would have run.
    std::string native_call(const NativeFunction &n, std::uint32_t t, std::uint32_t ret) const {
        return std::format("PS2_SPEND(ps2::ee::native(c, ps2::native::{}, ps2::ee::NativeCall{{{}, {}, {:#x}u, {:#x}u, {:#x}u, {:#x}u, {:#x}u, {:#x}u}}, depth));",
                           n.name, pc(t), pc(ret), n.reads, n.writes, n.kills, n.vf_kills, n.f_kills, n.misc_kills);
    }

    // The register as a signed number: 32 bits of it when it is known to be sign-extended.
    std::string signed_of(std::uint32_t r) const { return r && sx(r) ? "static_cast<std::int32_t>(" + w(r) + ")" : sd(r); }

    std::string condition(const Insn &i) {
        switch (i.op) {
        case Beq: case Beql: return sx(i.rs()) && sx(i.rt()) ? w(i.rs()) + " == " + w(i.rt()) : d(i.rs()) + " == " + d(i.rt());
        case Bne: case Bnel: return sx(i.rs()) && sx(i.rt()) ? w(i.rs()) + " != " + w(i.rt()) : d(i.rs()) + " != " + d(i.rt());
        case Blez: case Blezl: return signed_of(i.rs()) + " <= 0";
        case Bgtz: case Bgtzl: return signed_of(i.rs()) + " > 0";
        case Bltz: case Bltzl: case Bltzal: case Bltzall: return signed_of(i.rs()) + " < 0";
        case Bgez: case Bgezl: case Bgezal: case Bgezall: return signed_of(i.rs()) + " >= 0";
        case Bc0f: case Bc0fl: return "!cpcond0(c)";
        case Bc0t: case Bc0tl: return "cpcond0(c)";
        case Bc1f: case Bc1fl: return "!(c.fcr31 & kFpuCondition)";
        case Bc1t: case Bc1tl: return "(c.fcr31 & kFpuCondition) != 0";
        case Bc2f: case Bc2fl: return "!vu0_busy(c)";
        case Bc2t: case Bc2tl: return "vu0_busy(c)";
        default: throw std::runtime_error(std::string("no condition for ") + name(i.op));
        }
    }

    std::string delay(const Insn &ds) {
        if (ds.op == Invalid) return std::format("stop(c, {}, \"unsupported delay slot\"); return;", pc(ds.pc));
        std::string text;
        capture_ = &text;
        simple(ds);
        capture_ = nullptr;
        return text;
    }

    // A branch or a syscall in a delay slot. The slot is not one instruction that can be pasted before the transfer
    // any more: what follows depends on the branch outcome, so slot_flow() writes the code of every path.
    static bool complex_slot(const Insn &ds) { return has_delay_slot(ds.op) || ds.op == Syscall; }

    // Where the flow of control goes once the instruction in hand has run.
    struct Next {
        enum Kind { Jump, Call, Return, Indirect, IndirectCall };
        Kind kind;
        std::uint32_t pc;   // Jump, Call: the target
        std::uint32_t ret;  // Call, IndirectCall: where the callee returns to
        std::string var;    // Return, Indirect, IndirectCall: the variable that holds the target
        bool known() const { return kind == Jump || kind == Call; }
    };

    std::string where(const Next &n) const { return n.known() ? pc(n.pc) : n.var; }

    // Collects the addresses slot_flow() reaches from a branch with a complex slot: labels and entries to provide.
    void reach_of(const Insn &branch) {
        collecting_ = true;
        reached_.clear();
        called_.clear();
        resumes_.clear();
        slot_flow(branch.pc, Next{Next::Jump, branch.pc + 4, 0, {}}, 0);
        collecting_ = false;
    }

    void transfer(const Next &n, std::uint32_t from) {
        if (collecting_) {
            if (n.known()) reached_.insert(n.pc);
            if (n.kind == Next::Call) called_.insert(n.pc);
            if (n.kind == Next::Call || n.kind == Next::IndirectCall) reached_.insert(n.ret);
            return;
        }
        switch (n.kind) {
        case Next::Jump:
            line(jump(n.pc, from));
            break;
        case Next::Call:
            line(call_to(n.pc, n.ret));
            line(jump(n.ret, from));
            break;
        case Next::Return:
            line(std::format("c.pc = {}; return;", n.var));
            break;
        case Next::Indirect:
            line(std::format("c.pc = {0}; if ({0} - {1} < {2}u) {{ entry = ps2::unit_entry({3}, {4}u, ({0} - {1}) >> 2); if (entry) goto dispatch_entry; }} [[clang::musttail]] return dispatch(c, 0u, depth);",
                             n.var, pc(base_), layout_.size(), table_name(layout_.unit_of(base_)), layout_.size() / 128));
            break;
        case Next::IndirectCall:
            line(std::format("c.pc = {0}; call(c, {0}, depth + 1u); if (c.pc != {1}) [[unlikely]] return;", n.var, pc(n.ret)));
            line(jump(n.ret, from));
            break;
        }
    }

    // Runs the instruction at p as the delay slot of the pending transfer `next`, then makes the transfer. A branch
    // there does what ps2autotests recorded on a console: the first branch has already sent the fetch to its target,
    // so the instruction at that target becomes the delay slot of the second branch, which then goes to its own
    // target ("beq: delay branch"). A branch-likely that is not taken drops that instruction instead. BC1T and BC1F
    // are the exception in the recording ("bc1t: delay branch"): the result is that of the last branch of the chain,
    // as if each one replaced the earlier target and took the instruction after it in memory as its delay slot.
    // A syscall in a delay slot resumes at the destination of the branch.
    void slot_flow(std::uint32_t p, const Next &next, unsigned depth) {
        const std::string unsupported = std::format("stop(c, {}, \"unsupported delay slot\"); return;", pc(p));
        const Insn x = fetch(p);
        if (x.op == Invalid || depth > kMaxNesting || dynamic_jump(p)) {
            line(unsupported);
            return;
        }
        if (!has_delay_slot(x.op)) {
            if (x.op != Syscall) {
                if (!collecting_) simple(x);
            } else if (collecting_) {
                if (next.known()) resumes_.insert(next.pc);
            } else {
                line(std::format("c.pc = {0}; syscall(c, {1}); if (c.pc != {0}) return;", where(next), pc(p)));
            }
            transfer(next, p);
            return;
        }

        const std::uint32_t ret = p + 8, target = x.branch_target_of();
        const std::string go = std::format("go{}", depth), dst = std::format("dst{}", depth);
        const std::string link = std::format("c.r[31].sd[0] = static_cast<std::int32_t>({});", pc(ret));
        const bool likely = flow(x.op) == Flow::BranchLikely || x.op == Bltzall || x.op == Bgezall;
        std::string cond, head;
        Next to{Next::Jump, target, 0, {}};
        switch (x.op) {
        case J:
            break;
        case Jal:
            head = link;
            to = Next{Next::Call, target, ret, {}};
            break;
        case Jr:
            head = std::format("const std::uint32_t {} = {};", dst, w(x.rs()));
            to = Next{x.rs() == 31 ? Next::Return : Next::Indirect, 0, 0, dst};
            break;
        case Jalr:
            head = std::format("const std::uint32_t {} = {};", dst, w(x.rs()));
            if (x.rd()) head += std::format(" c.r[{}].sd[0] = static_cast<std::int32_t>({});", x.rd(), pc(ret));
            to = Next{Next::IndirectCall, 0, ret, dst};
            break;
        case Bltzal: case Bgezal: case Bltzall: case Bgezall:
            cond = condition(x);
            head = link;
            to = Next{Next::Call, target, ret, {}};
            break;
        default:
            cond = condition(x);
            break;
        }

        line("{");
        if (!cond.empty()) line(std::format("const bool {} = {};", go, cond));
        if (!head.empty()) line(head);
        if (!cond.empty()) line(std::format("if ({}) {{", go));
        if (x.op == Bc1f || x.op == Bc1t) slot_flow(p + 4, to, depth + 1);
        else if (next.known()) slot_flow(next.pc, to, depth + 1);
        else line(unsupported);
        if (!cond.empty()) {
            line("} else {");
            if (!likely) {
                transfer(next, p);
            } else if (next.known()) {
                Next skipped = next;
                skipped.pc += 4;
                transfer(skipped, p);
            } else {
                line(unsupported);
            }
            line("}");
        }
        line("}");
    }

    // A delay loop: the branch at i goes back to t over nothing but one `addiu rX, rX, -1` and nops, its delay slot is a nop,
    // and it loops while rX is not zero. Returns X, or 0 when the branch is anything else. Such a loop only counts down and
    // uses up cycles; games wait in them (God of War: 2000 turns between two looks at a counter that an interrupt raises).
    std::uint32_t countdown_register(const Insn &i, const Insn &ds) {
        if (countdown_off_ || i.op != Bne || ds.word != 0u) return 0;
        const std::uint32_t x = i.rt() == 0 ? i.rs() : i.rs() == 0 ? i.rt() : 0u;
        const std::uint32_t t = i.branch_target(), a = i.pc;
        if (x == 0 || t >= a || !in_unit(t) || !have_label(t)) return 0;
        if (options_.probes.count(a) || options_.toggles.count(a) || options_.probes.count(a + 4) || options_.toggles.count(a + 4)) return 0;
        int counts = 0;
        for (std::uint32_t p = t; p < a; p += 4) {
            if (!p_.is_code(p) || (p != t && labels_.count(p)) || options_.probes.count(p) || options_.toggles.count(p)) return 0;
            const Insn s = at(p);
            if (s.word == 0u) continue;
            if ((s.op != Addiu && s.op != Addi) || s.rs() != x || s.rt() != x || s.simm() != -1) return 0;
            ++counts;
        }
        return counts == 1 ? x : 0u;
    }

    // True: a call whose function was written in its place (copy()); nothing runs on from the call's line.
    bool control(const Insn &i, const Insn &ds) {
        const std::uint32_t a = i.pc, ret = a + 8;
        mix_note(i);
        if (ds.op != Invalid) mix_note(ds);
        line(std::format("PS2_SPEND({});", pending_ + 2) + mix_text());
        // Turns of a delay loop (countdown_register) that end before the budget runs out are done at once: the loop takes
        // rX down by one and the budget by `cost` every turn and asks preempt() only once the budget is below zero, so
        // running s turns here, as long as rX does not reach zero and the budget stays at zero or above, leaves rX and the
        // budget as the turns would, and the loop goes on from there as before (the last turn, or the one that preempts).
        // A unit that keeps its registers in locals runs the turns one by one.
        const std::uint32_t cost = pending_ + 2;
        if (const std::uint32_t x = cached() ? 0u : countdown_register(i, ds))
            line(std::format("{{ PS2_OUT; const std::uint32_t n = c.r[{0}].w[0]; if (n > 1u && c.budget >= {1}) {{ const std::uint32_t q = static_cast<std::uint32_t>(c.budget) / {1}u, "
                             "s = n - 1u < q ? n - 1u : q; set32(c.r[{0}], n - s); c.budget -= static_cast<std::int32_t>(s * {1}u); }} PS2_IN; }}",
                             x, cost));
        pending_ = 0;
        const bool linked_branch = i.op == Bltzal || i.op == Bgezal || i.op == Bltzall || i.op == Bgezall;
        if (!cached() || complex_slot(ds) || dynamic_jump(a) || linked_branch || !cacheable(ds)) {
            if (!copy_ && threaded_.count(a)) throw std::logic_error("a call planned to stay in the unit's function that the cache does not take");
            {
                const Barrier direct(*this);
                control_direct(i, ds);
            }
            if (!complex_slot(ds) && (flow(i.op) == Flow::Jump || flow(i.op) == Flow::JumpRegister)) note(Ev::End);
            return false;
        }
        // With the register cache: what the branch tests is read before the delay slot writes anything, and the registers go
        // back to the Cpu where the line leaves (jump() and the calls put that in front of the transfer).
        const std::uint32_t t = i.branch_target_of();
        if (i.op == Jal && !copy_ && threaded_.count(a)) {
            // (plan_threads: a goto to the function, which comes back to the label after the call)
            const std::string link = link_text(31, ret);
            const std::string slot = delay(ds);
            const std::string to = go(t, false);
            line(std::format("{{ {} {} {}{} }}", link, slot, mix_on_ ? "++ps2::g_held[4]; " : "", to), true);
            forget();
            return true;
        }
        if (i.op == Jal && native_of(t)) {
            // (a function the host has its own code for, ps2/ee_native.hpp: the registers it reads go to the Cpu, the
            // ones it writes are read again; the others stay in their locals)
            const NativeFunction &n = *native_of(t);
            const std::string link = link_text(31, ret);
            const std::string slot = delay(ds);
            const std::string out = back(n.reads, true), in = again(n.writes | n.kills);
            line(std::format("{{ {} {} {}{} {} }}", link, slot, out, native_call(n, t, ret), in), true);
            for (std::uint32_t r = 1; r < 32; ++r)
                if ((n.writes | n.kills) >> r & 1u) sx_[r] = false;
            return false;
        }
        if (i.op == Jal) {
            const std::uint32_t end = copied_end(t, ret);
            const std::string link = link_text(31, ret);
            const std::string slot = delay(ds);
            if (end) {
                line(std::format("{{ {} {} {}}}", link, slot, mix_on_ ? "++ps2::g_held[7]; " : ""), true);
                copy(t, end, ret);
                return true;
            }
            const std::string out = back(kAllRegs, true), in = again(kAllRegs);
            line(std::format("{{ {} {} {}{} {} }}", link, slot, out, call_to(t, ret), in), true);
            forget();
            return false;
        }
        switch (flow(i.op)) {
        case Flow::Branch: {
            const std::string cond = condition(i);
            const std::string slot = delay(ds);
            note(Ev::Open);
            const std::string go = jump(t, a);
            note(Ev::Close);
            line(std::format("{{ const bool t = {}; {} if (t) {{ {} }} }}", cond, slot, go), true);
            break;
        }
        case Flow::BranchLikely: {
            const std::string cond = condition(i);
            begin_cond();
            const std::string slot = delay(ds);
            const std::string go = jump(t, a);
            end_cond();
            line(std::format("if ({}) {{ {} {} }}", cond, slot, go), true);
            break;
        }
        case Flow::Jump: {
            const std::string slot = delay(ds);
            line(std::format("{{ {} {} }}", slot, jump(t, a)), true);
            forget();
            break;
        }
        case Flow::JumpRegister: {
            const std::string target = w(i.rs());
            const std::string slot = delay(ds);
            if (copy_) {
                // (the copy's way back: to the code after the call, unless the function went somewhere else with RA)
                note(Ev::Open);
                const std::string home = edge(Ev::Goto, copy_ret_key_, false) + "goto " + copy_ret_name_ + ";";
                note(Ev::End);
                note(Ev::Close);
                const std::string out = leave();
                note(Ev::End);
                line(std::format("{{ const std::uint32_t t = {}; {} if (t == {}) [[likely]] {{ {} }} {}c.pc = t; return; }}", target, slot, pc(copy_ret_), home, out), true);
                forget();
                break;
            }
            // (a function called from this unit by a goto, plan_threads: back to the label after that call)
            std::string home;
            if (i.rs() == 31)
                if (const auto it = thread_returns_.find(a); it != thread_returns_.end()) {
                    home = std::format("switch (t - {}) {{ ", pc(base_));
                    for (const std::uint32_t r : it->second) {
                        note(Ev::Open);
                        const std::string to = go(r, false);
                        note(Ev::Close);
                        home += std::format("case {}u: {{ {} }} ", r - base_, to);
                    }
                    home += "default: break; } ";
                }
            const std::string out = leave();
            note(Ev::End);
            if (i.rs() == 31) {
                line(std::format("{{ const std::uint32_t t = {}; {} {}{}c.pc = t; return; }}", target, slot, home, out), true);
            } else {
                line(std::format("{{ const std::uint32_t t = {}; {} {}c.pc = t; if (t - {} < {}u) {{ entry = ps2::unit_entry({}, {}u, (t - {}) >> 2); if (entry) goto dispatch_entry; }} [[clang::musttail]] return dispatch(c, 0u, depth); }}",
                                 target, slot, out, pc(base_), layout_.size(), table_name(layout_.unit_of(base_)), layout_.size() / 128, pc(base_)), true);
            }
            forget();
            break;
        }
        case Flow::CallRegister: {
            const std::string target = w(i.rs());
            const std::string set = i.rd() ? link_text(i.rd(), ret) : "";
            const std::string slot = delay(ds);
            const std::string out = back(kAllRegs, true), in = again(kAllRegs);
            line(std::format("{{ const std::uint32_t t = {}; {} {} {}c.pc = t; {}call(c, t, depth + 1u); if (c.pc != {}) [[unlikely]] return; {} }}",
                             target, set, slot, out, mix_on_ ? "++ps2::g_held[6]; " : "", pc(ret), in), true);
            forget();
            break;
        }
        default:
            throw std::runtime_error("unexpected control flow");
        }
        return false;
    }

    // A small function can be written again where it is called (in a unit that holds its registers, for a function
    // that is called often): the call and the return cost more than a few instructions' work, and in its place the
    // function's registers are the caller's locals. Its address after the last instruction, or 0 for a call that is
    // made the usual way. The copy has labels of its own; where it would leave when the time is up it leaves to the
    // function proper, like any jump backwards; its JR RA goes to the code after the call. Only functions that call
    // nothing are taken: one that calls can be copied too (PS2_EE_COPY_CALLS=1; what it calls is called from the copy,
    // or copied into it in turn, kCopyDeep deep), but in Tekken 5 that is 1.7 MB more code for nothing: the registers
    // still go to the Cpu and back around the calls inside it, which is what a call costs.
    static constexpr std::uint32_t kCopyMost = 96, kCopyDeep = 2;
    std::uint32_t copied_end(std::uint32_t t, std::uint32_t ret) {
        if (local_ || copy_deep_ >= kCopyDeep || !cached() || !copies_on_ || !in_unit(ret) || !p_.is_code(ret)) return 0;
        if (!copy_ && !have_label(ret)) return 0;
        const std::uint32_t end = copyable_end(t);
        if (!end || copied_words_ + ((end - t) >> 2) > copy_room_) return 0;
        // (the copy comes back to a label: in a copy the code after a call gets one here)
        if (copy_) labels_.insert(ret);
        return end;
    }
    // (what of that is the function's own: whether it is one to copy at all, wherever it is called from)
    std::uint32_t copyable_end(std::uint32_t t) {
        if (!copies_on_) return 0;
        const auto hot = options_.hot_entries.find(t);
        if (hot == options_.hot_entries.end() || hot->second * 20000u < hot_calls_) return 0;
        const std::uint32_t end = leaf_end(t, kCopyMost, copy_calls_);
        if (!end) return 0;
        for (std::uint32_t a = t; a < end; a += 4) {
            const Insn i = at(a);
            if (!has_delay_slot(i.op)) continue;
            if (!cacheable(at(a + 4))) return 0;
            const Flow fl = flow(i.op);
            if (fl == Flow::JumpRegister || fl == Flow::Call || fl == Flow::CallRegister) continue;
            const std::uint32_t to = i.branch_target_of();
            // (a jump backwards leaves to the function proper when the time is up: it has to be an entry there; a
            // target that is a delay slot would need the label after it)
            if (to <= a && !p_.entries.count(to)) return 0;
            if (to > t && has_delay_slot(at(to - 4).op)) return 0;
        }
        return end;
    }

    void copy(std::uint32_t t, std::uint32_t end, std::uint32_t ret) {
        const std::uint32_t lo = lo_, hi = hi_, id = copy_id_, was_ret = copy_ret_, was_key = copy_ret_key_;
        const std::string was_name = copy_ret_name_;
        const bool was = copy_;
        const std::string name = lab(ret);
        const std::uint32_t home = key(ret);
        std::set<std::uint32_t> labels;
        for (std::uint32_t a = t; a < end; a += 4) {
            const Insn i = at(a);
            const Flow fl = flow(i.op);
            if (has_delay_slot(i.op) && fl != Flow::JumpRegister && fl != Flow::Call && fl != Flow::CallRegister) labels.insert(i.branch_target_of());
        }
        copied_words_ += (end - t) >> 2;
        labels.swap(labels_);
        lo_ = t;
        hi_ = end;
        copy_ = true;
        ++copy_deep_;
        copy_id_ = copies_++;
        copy_ret_ = ret;
        copy_ret_name_ = name;
        copy_ret_key_ = home;
        emit(t, end);
        --copy_deep_;
        copy_ = was;
        copy_id_ = id;
        copy_ret_ = was_ret;
        copy_ret_name_ = was_name;
        copy_ret_key_ = was_key;
        lo_ = lo;
        hi_ = hi;
        labels.swap(labels_);
        forget();
    }

    // The same on the Cpu's fields (and every form the cache does not take: a branch or a system call in the delay slot, a
    // jump whose target is read from memory, the branches that link).
    void control_direct(const Insn &i, const Insn &ds) {
        const std::uint32_t a = i.pc, ret = a + 8;
        if (complex_slot(ds)) {
            slot_flow(a, Next{Next::Jump, a + 4, 0, {}}, 0);
            return;
        }
        const std::string slot = delay(ds);
        const std::string link = std::format("c.r[31].sd[0] = static_cast<std::int32_t>({});", pc(ret));
        const std::uint32_t t = i.branch_target_of();
        if (dynamic_jump(a)) {
            const std::string target = std::format("const std::uint32_t t = (({} + 4u) & 0xF0000000u) | ((ld32({}) & 0x03FFFFFFu) << 2);", pc(a), pc(a));
            if (i.op == Jal)
                line(std::format("{{ {} {} {} call(c, t, depth + 1u); if (c.pc != {}) [[unlikely]] return; }}", target, link, slot, pc(ret)));
            else
                line(std::format("{{ {} {} c.pc = t; [[clang::musttail]] return dispatch(c, 0u, depth); }}", target, slot));
            return;
        }
        switch (i.op) {
        case Jal:
            if (const NativeFunction *n = native_of(t)) {
                line(std::format("{{ {} {} {} }}", link, slot, native_call(*n, t, ret)));
                return;
            }
            line(std::format("{{ {} {} {} }}", link, slot, call_to(t, ret)));
            return;
        case Bltzal: case Bgezal:
            line(std::format("{{ const bool t = {}; {} {} if (t) {{ {} }} }}", condition(i), link, slot, call_to(t, ret)));
            return;
        case Bltzall: case Bgezall:
            line(std::format("{{ const bool t = {}; {} if (t) {{ {} {} }} }}", condition(i), link, slot, call_to(t, ret)));
            return;
        default:
            break;
        }
        switch (flow(i.op)) {
        case Flow::Branch:
            line(std::format("{{ const bool t = {}; {} if (t) {{ {} }} }}", condition(i), slot, jump(t, a)));
            break;
        case Flow::BranchLikely:
            line(std::format("if ({}) {{ {} {} }}", condition(i), slot, jump(t, a)));
            break;
        case Flow::Jump:
            line(std::format("{{ {} {} }}", slot, jump(t, a)));
            break;
        case Flow::JumpRegister:
            if (i.rs() == 31) {
                line(std::format("{{ const std::uint32_t t = {}; {} c.pc = t; return; }}", w(31), slot));
            } else {
                line(std::format("{{ const std::uint32_t t = {}; {} c.pc = t; if (t - {} < {}u) {{ entry = ps2::unit_entry({}, {}u, (t - {}) >> 2); if (entry) goto dispatch_entry; }} [[clang::musttail]] return dispatch(c, 0u, depth); }}",
                                 w(i.rs()), slot, pc(base_), layout_.size(), table_name(layout_.unit_of(base_)), layout_.size() / 128, pc(base_)));
            }
            break;
        case Flow::CallRegister: {
            const std::string set = i.rd() ? std::format("c.r[{}].sd[0] = static_cast<std::int32_t>({});", i.rd(), pc(ret)) : "";
            line(std::format("{{ const std::uint32_t t = {}; {} {} c.pc = t; call(c, t, depth + 1u); if (c.pc != {}) [[unlikely]] return; }}",
                             w(i.rs()), set, slot, pc(ret)));
            break;
        }
        default:
            throw std::runtime_error("unexpected control flow");
        }
    }

    void set_cached(std::uint32_t r, const std::string &text, bool sign_extended) {
        const bool barrier = line(text);
        (void)barrier;
        wrote(r, sign_extended);
    }

    // `sign_extended`: the value is known to be a 32-bit one, sign-extended (the register cache's knowledge).
    void set_d(std::uint32_t r, const std::string &value, bool sign_extended = false) {
        if (!r) return;
        if (!cached()) line(std::format("c.r[{}].d[0] = {};", r, value));
        else set_cached(r, std::format("g{} = {};", r, value), sign_extended);
    }

    void set_w(std::uint32_t r, const std::string &value) {
        if (!r) return;
        if (!cached()) line(std::format("set32(c.r[{}], {});", r, value));
        else set_cached(r, std::format("g{} = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>({})));", r, value), true);
    }

    // (a value of a signed type of 32 bits or less)
    void set_sd(std::uint32_t r, const std::string &value) {
        if (!r) return;
        if (!cached()) line(std::format("c.r[{}].sd[0] = {};", r, value));
        else set_cached(r, std::format("g{} = static_cast<std::uint64_t>(static_cast<std::int64_t>({}));", r, value), true);
    }

    void mmi3(const char *op, const Insn &i) {
        if (i.rd()) line(std::format("mmi::{}({}, {}, {});", op, reg(i.rd()), reg(i.rs()), reg(i.rt())));
    }

    void mmi2(const char *op, const Insn &i) {
        if (i.rd()) line(std::format("mmi::{}({}, {});", op, reg(i.rd()), reg(i.rt())));
    }

    std::string dest_reg(const Insn &i) { return i.rd() ? reg(i.rd()) : "scratch"; }

    // True when nothing can see the MAC register and the low status bits that this instruction of the first vector unit
    // sets: on the straight line after it, inside this unit, another instruction sets them again before anything that
    // could read them (recomp::vu0_flags_dead). The line ends at everything the code can be entered at or leaves through,
    // at a probe and at a switched instruction. Only write_unit asks, for an instruction it writes in its place: a delay
    // slot keeps its flags, the branch it belongs to comes between it and whatever follows.
    bool vu0_flags_unseen(const Insn &i) {
        if (vu0_old_ || vu0_flag_effect(i) != Vu0Flags::Sets) return false;
        return vu0_flags_dead(i.pc, [&](std::uint32_t a, Insn &next) {
            if (!in_unit(a) || !p_.is_code(a) || labels_.count(a) || options_.probes.count(a) || options_.toggles.count(a)) return false;
            next = at(a);
            return flow(next.op) == Flow::None;
        });
    }

    // "Known flushed" (recomp::vu0_known_flushed, vu.hpp fl<K>): the lanes `lanes` (dest bits, x = 8) of vf[reg] (reg 32:
    // ACC), as the instruction at `pc` reads them, are results of the unit's own arithmetic. The straight line ends, here,
    // at anything the code can be entered at (a label, a probe, a switched instruction), at the start of the unit, and at
    // a branch, jump or call or the delay slot of one. PS2_VU0_KNOWN=0 in the environment writes every call without it.
    bool vu0_known_flushed(std::uint32_t pc, unsigned reg, unsigned lanes) const {
        if (vu0_old_ || known_off_) return false;
        return recomp::vu0_known_flushed(pc, reg, lanes, [&](std::uint32_t a, Insn &prev) {
            if (labels_.count(a) || options_.probes.count(a) || options_.toggles.count(a)) return false;
            if (a < base_ + 8u || !in_unit(a - 4u) || !p_.is_code(a - 4u) || !p_.is_code(a - 8u)) return false;
            prev = at(a - 4u);
            if (flow(prev.op) != Flow::None || flow(at(a - 8u).op) != Flow::None) return false;  // a jump, or the delay slot of one
            return !options_.probes.count(a - 4u) && !options_.toggles.count(a - 4u);
        });
    }
    // The K arguments for a call: "<F, KS, KT, KA>" when any is known, else "" (the call stays as it was).
    std::string known_args(const char *name, const Insn &i, bool flagged, unsigned fs, unsigned fs_lanes, int ft, unsigned ft_lanes, unsigned acc_lanes) const {
        const bool ks = vu0_known_flushed(i.pc, fs, fs_lanes), kt = ft >= 0 && vu0_known_flushed(i.pc, static_cast<unsigned>(ft), ft_lanes),
                   ka = acc_lanes && vu0_known_flushed(i.pc, 32u, acc_lanes);
        if (!ks && !kt && !ka) return "";
        (void)name;
        return std::format("<{}, {}, {}, {}>", flagged ? (flags_dead_ ? 0 : 1) : 1, ks, kt, ka);
    }

    // The name of a helper of the first vector unit (runtime/include/ps2/vu.hpp). The four-lane forms end in 4; the ones
    // that set flags take whether the flags are wanted as a template argument. PS2_VU0_HELPERS=old in the environment
    // writes the calls of the one-lane helpers as before (to compare the two, or to rule the new ones out).
    std::string vu_name(const char *op, bool sets_flags = true) const {
        if (vu0_old_) return op;
        const std::string_view o = op;
        const std::string name = o == "mr32" ? "mr32_4" : std::string(o) + "4";
        return sets_flags ? name + (flags_dead_ ? "<0>" : "<1>") : name;
    }
    static bool vu_sets_flags(const char *op) {
        const std::string_view o = op;
        return !o.starts_with("max") && !o.starts_with("mini");
    }

    // The name with its K arguments (known_args) for a flag-setting four-lane helper; reads_acc: madd/msub forms.
    std::string vu_name_k(const char *op, const Insn &i, int ft, unsigned ft_lanes) const {
        if (vu0_old_ || !vu_sets_flags(op)) return vu_name(op, vu_sets_flags(op));
        const std::string_view o = op;
        const bool reads_acc = o.starts_with("madd") || o.starts_with("msub");
        const std::string k = known_args(op, i, true, i.fs(), i.dest(), ft, ft_lanes, reads_acc ? i.dest() : 0u);
        if (k.empty()) return vu_name(op, true);
        return std::string(o) + "4" + k;
    }
    static unsigned bc_lane(const Insn &i) { return 8u >> i.bc(); }
    bool bc_of_vf(const std::string &t, const Insn &i) { return t == bcv(i); }

    void vec(const char *op, const Insn &i) {
        line(std::format("vu::{}(c.vu0, {}u, {}u, {}u, {}u);", vu_name_k(op, i, static_cast<int>(i.ft()), i.dest()), i.dest(), i.fd(), i.fs(), i.ft()));
    }

    void vecbc(const char *op, const Insn &i, const std::string &t) {
        const bool lane = bc_of_vf(t, i);
        line(std::format("vu::{}(c.vu0, {}u, {}u, {}u, {});", vu_name_k(op, i, lane ? static_cast<int>(i.ft()) : -1, lane ? bc_lane(i) : 0u), i.dest(), i.fd(), i.fs(), t));
    }

    void vacc(const char *op, const Insn &i) {
        line(std::format("vu::{}(c.vu0, {}u, {}u, {}u);", vu_name_k(op, i, static_cast<int>(i.ft()), i.dest()), i.dest(), i.fs(), i.ft()));
    }

    void vaccbc(const char *op, const Insn &i, const std::string &t) {
        const bool lane = bc_of_vf(t, i);
        line(std::format("vu::{}(c.vu0, {}u, {}u, {});", vu_name_k(op, i, lane ? static_cast<int>(i.ft()) : -1, lane ? bc_lane(i) : 0u), i.dest(), i.fs(), t));
    }

    std::string bcv(const Insn &i) { return std::format("{}.w[{}]", vf(i.ft()), i.bc()); }

    void simple(const Insn &i) {
        if (flag_setters_ && !vu0_old_ && vu0_flag_effect(i) == Vu0Flags::Sets) flags_dead_ = !flag_setters_->count(i.pc);
        const std::uint32_t rs = i.rs(), rt = i.rt(), rd = i.rd(), sa = i.sa();
        const std::uint32_t fsf = (i.word >> 21) & 3u, ftf = (i.word >> 23) & 3u;
        switch (i.op) {
        case Sll: if (i.word) set_w(rd, std::format("{} << {}", w(rt), sa)); break;
        case Srl: set_w(rd, std::format("{} >> {}", w(rt), sa)); break;
        case Sra: set_w(rd, std::format("static_cast<std::uint32_t>(static_cast<std::int32_t>({}) >> {})", w(rt), sa)); break;
        case Sllv: set_w(rd, std::format("{} << ({} & 31u)", w(rt), w(rs))); break;
        case Srlv: set_w(rd, std::format("{} >> ({} & 31u)", w(rt), w(rs))); break;
        case Srav: set_w(rd, std::format("static_cast<std::uint32_t>(static_cast<std::int32_t>({}) >> ({} & 31u))", w(rt), w(rs))); break;
        case Movz: case Movn: {
            if (!rd) break;
            const char *test = i.op == Movz ? "==" : "!=";
            if (!cached()) {
                line(std::format("if ({} {} 0) c.r[{}].d[0] = {};", d(rt), test, rd, d(rs)));
                break;
            }
            (void)d(rd);  // (the register keeps its value when the test fails: it has to be in its local)
            const bool keeps = sx(rd) && sx(rs);
            const std::string cond = d(rt), value = d(rs);
            line(std::format("if ({} {} 0) g{} = {};", cond, test, rd, value));
            wrote(rd, keeps);
            break;
        }
        case Syscall:
            flush();
            line(std::format("c.pc = {}; syscall(c, {}); if (c.pc != {}) return;", pc(i.pc + 4), pc(i.pc), pc(i.pc + 4)));
            break;
        case Break: line(std::format("breakpoint(c, {});", pc(i.pc))); break;
        case Sync: case Cache: case Pref: break;
        case Mfhi: set_d(rd, "c.hi.d[0]"); break;
        case Mflo: set_d(rd, "c.lo.d[0]"); break;
        case Mfhi1: set_d(rd, "c.hi.d[1]"); break;
        case Mflo1: set_d(rd, "c.lo.d[1]"); break;
        case Mthi: line("c.hi.d[0] = " + d(rs) + ";"); break;
        case Mtlo: line("c.lo.d[0] = " + d(rs) + ";"); break;
        case Mthi1: line("c.hi.d[1] = " + d(rs) + ";"); break;
        case Mtlo1: line("c.lo.d[1] = " + d(rs) + ";"); break;
        case Dsllv: set_d(rd, std::format("{} << ({} & 63u)", d(rt), w(rs))); break;
        case Dsrlv: set_d(rd, std::format("{} >> ({} & 63u)", d(rt), w(rs))); break;
        case Dsrav: set_d(rd, std::format("static_cast<std::uint64_t>({} >> ({} & 63u))", sd(rt), w(rs))); break;
        case Mult: case Multu: case Mult1: case Multu1: case Madd: case Maddu: case Madd1: case Maddu1: {
            const bool one = i.op == Mult1 || i.op == Multu1 || i.op == Madd1 || i.op == Maddu1;
            const char *fn = (i.op == Mult || i.op == Mult1) ? "mult" : (i.op == Multu || i.op == Multu1) ? "multu"
                           : (i.op == Madd || i.op == Madd1) ? "madd" : "maddu";
            line(std::format("mmi::{}(c, {}, {}, {});", fn, one ? 1 : 0, w(rs), w(rt)));
            set_d(rd, std::format("c.lo.d[{}]", one ? 1 : 0), true);  // (mmi.hpp, set_hilo: both halves are sign-extended)
            break;
        }
        case Div: line(std::format("mmi::div(c, 0, {}, {});", w(rs), w(rt))); break;
        case Divu: line(std::format("mmi::divu(c, 0, {}, {});", w(rs), w(rt))); break;
        case Div1: line(std::format("mmi::div(c, 1, {}, {});", w(rs), w(rt))); break;
        case Divu1: line(std::format("mmi::divu(c, 1, {}, {});", w(rs), w(rt))); break;
        case Add: case Addu: set_w(rd, w(rs) + " + " + w(rt)); break;
        case Sub: case Subu: set_w(rd, w(rs) + " - " + w(rt)); break;
        // (of two sign-extended values the result is one too: 32 bits of work)
        case And: if (cached() && sx(rs) && sx(rt)) set_w(rd, w(rs) + " & " + w(rt)); else set_d(rd, d(rs) + " & " + d(rt)); break;
        case Or: if (cached() && sx(rs) && sx(rt)) set_w(rd, w(rs) + " | " + w(rt)); else set_d(rd, d(rs) + " | " + d(rt)); break;
        case Xor: if (cached() && sx(rs) && sx(rt)) set_w(rd, w(rs) + " ^ " + w(rt)); else set_d(rd, d(rs) + " ^ " + d(rt)); break;
        case Nor: if (cached() && sx(rs) && sx(rt)) set_w(rd, "~(" + w(rs) + " | " + w(rt) + ")"); else set_d(rd, "~(" + d(rs) + " | " + d(rt) + ")"); break;
        case Mfsa: set_d(rd, "c.sa"); break;
        case Mtsa: line(std::format("c.sa = {} & 15u;", w(rs))); break;
        case Mtsab: line(std::format("c.sa = ({} ^ {}u) & 15u;", w(rs), i.uimm())); break;
        case Mtsah: line(std::format("c.sa = (({} ^ {}u) & 7u) * 2u;", w(rs), i.uimm())); break;
        case Slt:
            if (cached() && sx(rs) && sx(rt)) set_d(rd, std::format("static_cast<std::int32_t>({}) < static_cast<std::int32_t>({}) ? 1ull : 0ull", w(rs), w(rt)), true);
            else set_d(rd, std::format("{} < {} ? 1ull : 0ull", sd(rs), sd(rt)), true);
            break;
        case Sltu:
            if (cached() && sx(rs) && sx(rt)) set_d(rd, std::format("{} < {} ? 1ull : 0ull", w(rs), w(rt)), true);
            else set_d(rd, std::format("{} < {} ? 1ull : 0ull", d(rs), d(rt)), true);
            break;
        case Dadd: case Daddu:
            // (with r0 it is the compilers' move: what is known of the source goes with it)
            if (cached() && (!rs || !rt)) {
                const std::uint32_t from = rs ? rs : rt;
                const std::string value = d(from);
                set_d(rd, value, sx(from));
            } else {
                set_d(rd, d(rs) + " + " + d(rt));
            }
            break;
        case Dsub: case Dsubu: set_d(rd, d(rs) + " - " + d(rt)); break;
        case Tge: line(std::format("if ({} >= {}) trap(c, {});", sd(rs), sd(rt), pc(i.pc))); break;
        case Tgeu: line(std::format("if ({} >= {}) trap(c, {});", d(rs), d(rt), pc(i.pc))); break;
        case Tlt: line(std::format("if ({} < {}) trap(c, {});", sd(rs), sd(rt), pc(i.pc))); break;
        case Tltu: line(std::format("if ({} < {}) trap(c, {});", d(rs), d(rt), pc(i.pc))); break;
        case Teq: line(std::format("if ({} == {}) trap(c, {});", d(rs), d(rt), pc(i.pc))); break;
        case Tne: line(std::format("if ({} != {}) trap(c, {});", d(rs), d(rt), pc(i.pc))); break;
        case Tgei: line(std::format("if ({} >= {}ll) trap(c, {});", sd(rs), i.simm(), pc(i.pc))); break;
        case Tgeiu: line(std::format("if ({} >= static_cast<std::uint64_t>({}ll)) trap(c, {});", d(rs), i.simm(), pc(i.pc))); break;
        case Tlti: line(std::format("if ({} < {}ll) trap(c, {});", sd(rs), i.simm(), pc(i.pc))); break;
        case Tltiu: line(std::format("if ({} < static_cast<std::uint64_t>({}ll)) trap(c, {});", d(rs), i.simm(), pc(i.pc))); break;
        case Teqi: line(std::format("if ({} == {}ll) trap(c, {});", sd(rs), i.simm(), pc(i.pc))); break;
        case Tnei: line(std::format("if ({} != {}ll) trap(c, {});", sd(rs), i.simm(), pc(i.pc))); break;
        case Dsll: set_d(rd, std::format("{} << {}", d(rt), sa)); break;
        case Dsrl: set_d(rd, std::format("{} >> {}", d(rt), sa)); break;
        case Dsra: set_d(rd, std::format("static_cast<std::uint64_t>({} >> {})", sd(rt), sa)); break;
        case Dsll32: set_d(rd, std::format("{} << {}", d(rt), sa + 32)); break;
        case Dsrl32: set_d(rd, std::format("{} >> {}", d(rt), sa + 32)); break;
        case Dsra32: set_d(rd, std::format("static_cast<std::uint64_t>({} >> {})", sd(rt), sa + 32)); break;
        case Addi: case Addiu: set_w(rt, w(rs) + imm(i)); break;
        case Slti:
            if (cached() && sx(rs)) set_d(rt, std::format("static_cast<std::int32_t>({}) < {} ? 1ull : 0ull", w(rs), i.simm()), true);
            else set_d(rt, std::format("{} < {}ll ? 1ull : 0ull", sd(rs), i.simm()), true);
            break;
        case Sltiu:
            if (cached() && sx(rs)) set_d(rt, std::format("{} < static_cast<std::uint32_t>({}) ? 1ull : 0ull", w(rs), i.simm()), true);
            else set_d(rt, std::format("{} < static_cast<std::uint64_t>({}ll) ? 1ull : 0ull", d(rs), i.simm()), true);
            break;
        case Andi: set_d(rt, std::format("{} & {}", d(rs), uimm(i)), true); break;  // (16 bits: the upper half is 0)
        case Ori:
            if (cached() && sx(rs)) set_w(rt, std::format("{} | static_cast<std::uint32_t>({})", w(rs), uimm(i)));
            else set_d(rt, std::format("{} | {}", d(rs), uimm(i)));
            break;
        case Xori:
            if (cached() && sx(rs)) set_w(rt, std::format("{} ^ static_cast<std::uint32_t>({})", w(rs), uimm(i)));
            else set_d(rt, std::format("{} ^ {}", d(rs), uimm(i)));
            break;
        case Lui:
            if (const auto e = field(i)) set_sd(rt, std::format("static_cast<std::int32_t>({} << 16)", *e));
            else set_sd(rt, std::format("static_cast<std::int32_t>({})", hex(i.uimm() << 16)));
            break;
        case Daddi: case Daddiu:
            if (const auto e = field(i)) set_d(rt, std::format("{} + static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int16_t>({})))", d(rs), *e));
            else set_d(rt, std::format("{} + static_cast<std::uint64_t>({}ll)", d(rs), i.simm()));
            break;
        case Ldl: if (rt) line(std::format("ldl({}, {});", reg(rt), address(i))); break;
        case Ldr: if (rt) line(std::format("ldr({}, {});", reg(rt), address(i))); break;
        case Lwl: if (rt) line(std::format("lwl({}, {});", reg(rt), address(i))); break;
        case Lwr: if (rt) line(std::format("lwr({}, {});", reg(rt), address(i))); break;
        case Sdl: line(std::format("sdl({}, {});", reg(rt), address(i))); break;
        case Sdr: line(std::format("sdr({}, {});", reg(rt), address(i))); break;
        case Swl: line(std::format("swl({}, {});", reg(rt), address(i))); break;
        case Swr: line(std::format("swr({}, {});", reg(rt), address(i))); break;
        case Lq:
            if (rt) line(std::format("{}({} & ~15u, {});", mem("ld128", i), address(i), reg(rt)));
            else line(std::format("{{ Reg128 scratch; {}({} & ~15u, scratch); }}", mem("ld128", i), address(i)));
            break;
        case Sq: line(std::format("{}({} & ~15u, {});", mem("st128", i), address(i), reg(rt))); break;
        case Lb: if (rt) set_sd(rt, std::format("static_cast<std::int8_t>({}({}))", mem("ld8", i), address(i))); else line(std::format("(void){}({});", mem("ld8", i), address(i))); break;
        case Lbu: if (rt) set_d(rt, std::format("{}({})", mem("ld8", i), address(i)), true); else line(std::format("(void){}({});", mem("ld8", i), address(i))); break;
        case Lh: if (rt) set_sd(rt, std::format("static_cast<std::int16_t>({}({}))", mem("ld16", i), address(i))); else line(std::format("(void){}({});", mem("ld16", i), address(i))); break;
        case Lhu: if (rt) set_d(rt, std::format("{}({})", mem("ld16", i), address(i)), true); else line(std::format("(void){}({});", mem("ld16", i), address(i))); break;
        case Lw: if (rt) set_w(rt, std::format("{}({})", mem("ld32", i), address(i))); else line(std::format("(void){}({});", mem("ld32", i), address(i))); break;
        case Lwu: if (rt) set_d(rt, std::format("{}({})", mem("ld32", i), address(i))); else line(std::format("(void){}({});", mem("ld32", i), address(i))); break;
        case Ld: if (rt) set_d(rt, std::format("{}({})", mem("ld64", i), address(i))); else line(std::format("(void){}({});", mem("ld64", i), address(i))); break;
        case Sb: line(std::format("{}({}, static_cast<std::uint8_t>({}));", mem("st8", i), address(i), w(rt))); break;
        case Sh: line(std::format("{}({}, static_cast<std::uint16_t>({}));", mem("st16", i), address(i), w(rt))); break;
        case Sw: line(std::format("{}({}, {});", mem("st32", i), address(i), w(rt))); break;
        case Sd: line(std::format("{}({}, {});", mem("st64", i), address(i), d(rt))); break;
        case Lwc1: line(std::format("{} = {}({});", f(i.ft()), mem("ld32", i), address(i))); break;
        case Swc1: line(std::format("{}({}, {});", mem("st32", i), address(i), f(i.ft()))); break;
        case Lqc2:
            if (i.ft()) line(std::format("{}({} & ~15u, {});", mem("ld128", i), address(i), vf(i.ft())));
            else line(std::format("{{ Reg128 scratch; {}({} & ~15u, scratch); }}", mem("ld128", i), address(i)));
            break;
        case Sqc2: line(std::format("{}({} & ~15u, {});", mem("st128", i), address(i), vf(i.ft()))); break;

        case Plzcw: if (rd) line(std::format("mmi::plzcw({}, {});", reg(rd), reg(rs))); break;
        case Pmfhl: if (rd) line(std::format("mmi::pmfhl(c, {}, {}u);", reg(rd), sa)); break;
        case Pmthl: line(std::format("mmi::pmthl(c, {});", reg(rs))); break;
        case Psllh: if (rd) line(std::format("mmi::psllh({}, {}, {}u);", reg(rd), reg(rt), sa)); break;
        case Psrlh: if (rd) line(std::format("mmi::psrlh({}, {}, {}u);", reg(rd), reg(rt), sa)); break;
        case Psrah: if (rd) line(std::format("mmi::psrah({}, {}, {}u);", reg(rd), reg(rt), sa)); break;
        case Psllw: if (rd) line(std::format("mmi::psllw({}, {}, {}u);", reg(rd), reg(rt), sa)); break;
        case Psrlw: if (rd) line(std::format("mmi::psrlw({}, {}, {}u);", reg(rd), reg(rt), sa)); break;
        case Psraw: if (rd) line(std::format("mmi::psraw({}, {}, {}u);", reg(rd), reg(rt), sa)); break;
        case Paddw: mmi3("paddw", i); break;
        case Psubw: mmi3("psubw", i); break;
        case Pcgtw: mmi3("pcgtw", i); break;
        case Pmaxw: mmi3("pmaxw", i); break;
        case Paddh: mmi3("paddh", i); break;
        case Psubh: mmi3("psubh", i); break;
        case Pcgth: mmi3("pcgth", i); break;
        case Pmaxh: mmi3("pmaxh", i); break;
        case Paddb: mmi3("paddb", i); break;
        case Psubb: mmi3("psubb", i); break;
        case Pcgtb: mmi3("pcgtb", i); break;
        case Paddsw: mmi3("paddsw", i); break;
        case Psubsw: mmi3("psubsw", i); break;
        case Pextlw: mmi3("pextlw", i); break;
        case Ppacw: mmi3("ppacw", i); break;
        case Paddsh: mmi3("paddsh", i); break;
        case Psubsh: mmi3("psubsh", i); break;
        case Pextlh: mmi3("pextlh", i); break;
        case Ppach: mmi3("ppach", i); break;
        case Paddsb: mmi3("paddsb", i); break;
        case Psubsb: mmi3("psubsb", i); break;
        case Pextlb: mmi3("pextlb", i); break;
        case Ppacb: mmi3("ppacb", i); break;
        case Pext5: mmi2("pext5", i); break;
        case Ppac5: mmi2("ppac5", i); break;
        case Pabsw: mmi2("pabsw", i); break;
        case Pceqw: mmi3("pceqw", i); break;
        case Pminw: mmi3("pminw", i); break;
        case Padsbh: mmi3("padsbh", i); break;
        case Pabsh: mmi2("pabsh", i); break;
        case Pceqh: mmi3("pceqh", i); break;
        case Pminh: mmi3("pminh", i); break;
        case Pceqb: mmi3("pceqb", i); break;
        case Padduw: mmi3("padduw", i); break;
        case Psubuw: mmi3("psubuw", i); break;
        case Pextuw: mmi3("pextuw", i); break;
        case Padduh: mmi3("padduh", i); break;
        case Psubuh: mmi3("psubuh", i); break;
        case Pextuh: mmi3("pextuh", i); break;
        case Paddub: mmi3("paddub", i); break;
        case Psubub: mmi3("psubub", i); break;
        case Pextub: mmi3("pextub", i); break;
        case Qfsrv: if (rd) line(std::format("mmi::qfsrv({}, {}, {}, c.sa);", reg(rd), reg(rs), reg(rt))); break;
        case Psllvw: mmi3("psllvw", i); break;
        case Psrlvw: mmi3("psrlvw", i); break;
        case Psravw: mmi3("psravw", i); break;
        case Pmaddw: case Pmsubw:
            line(std::format("{{ Reg128 scratch; mmi::pmaddw(c, {}, {}, {}, {}); }}", dest_reg(i), reg(rs), reg(rt), i.op == Pmsubw ? "true" : "false"));
            break;
        case Pmadduw: line(std::format("{{ Reg128 scratch; mmi::pmadduw(c, {}, {}, {}); }}", dest_reg(i), reg(rs), reg(rt))); break;
        case Pmultw: line(std::format("{{ Reg128 scratch; mmi::pmultw(c, {}, {}, {}); }}", dest_reg(i), reg(rs), reg(rt))); break;
        case Pmultuw: line(std::format("{{ Reg128 scratch; mmi::pmultuw(c, {}, {}, {}); }}", dest_reg(i), reg(rs), reg(rt))); break;
        case Pmulth: case Pmaddh: case Pmsubh:
            line(std::format("{{ Reg128 scratch; mmi::pmulth(c, {}, {}, {}, {}); }}", dest_reg(i), reg(rs), reg(rt), i.op == Pmulth ? 0 : i.op == Pmaddh ? 1 : 2));
            break;
        case Phmadh: case Phmsbh:
            line(std::format("{{ Reg128 scratch; mmi::phmadh(c, {}, {}, {}, {}); }}", dest_reg(i), reg(rs), reg(rt), i.op == Phmsbh ? "true" : "false"));
            break;
        case Pdivw: line(std::format("mmi::pdivw(c, {}, {});", reg(rs), reg(rt))); break;
        case Pdivuw: line(std::format("mmi::pdivuw(c, {}, {});", reg(rs), reg(rt))); break;
        case Pdivbw: line(std::format("mmi::pdivbw(c, {}, {});", reg(rs), reg(rt))); break;
        case Pmfhi: if (rd) line(std::format("{} = c.hi;", reg(rd))); break;
        case Pmflo: if (rd) line(std::format("{} = c.lo;", reg(rd))); break;
        case Pmthi: line(std::format("c.hi = {};", reg(rs))); break;
        case Pmtlo: line(std::format("c.lo = {};", reg(rs))); break;
        case Pinth: mmi3("pinth", i); break;
        case Pinteh: mmi3("pinteh", i); break;
        case Pcpyld: mmi3("pcpyld", i); break;
        case Pcpyud: mmi3("pcpyud", i); break;
        case Pand: mmi3("pand", i); break;
        case Pxor: mmi3("pxor", i); break;
        case Por: mmi3("por", i); break;
        case Pnor: mmi3("pnor", i); break;
        case Pexeh: mmi2("pexeh", i); break;
        case Prevh: mmi2("prevh", i); break;
        case Pexew: mmi2("pexew", i); break;
        case Prot3w: mmi2("prot3w", i); break;
        case Pexch: mmi2("pexch", i); break;
        case Pcpyh: mmi2("pcpyh", i); break;
        case Pexcw: mmi2("pexcw", i); break;

        case Mfc0:
            if (rd == 25) flush();
            // (Status is a field of the Cpu as the kernel keeps it, ps2/kernel mfc0: read in place, no call; a game's
            // DI/EI loops read it around every critical section)
            if (rd == 12 && (i.word & 7u) == 0) set_w(rt, "c.cop0[12]");
            else set_w(rt, rd == 25 ? std::format("mfperf(c, {}u)", i.word & 63u) : std::format("mfc0(c, {}u, {}u)", rd, i.word & 7u));
            break;
        case Mtc0:
            if (rd == 25) flush();
            line(rd == 25 ? std::format("mtperf(c, {}u, {});", i.word & 63u, w(rt)) : std::format("mtc0(c, {}u, {});", rd, w(rt)));
            break;
        case Ei: line("set_interrupts(c, true);"); break;
        case Di: line("set_interrupts(c, false);"); break;
        case Tlbr: case Tlbwi: case Tlbwr: case Tlbp:
            line(std::format("stop(c, {}, \"{}\");", pc(i.pc), name(i.op)));
            break;

        case Mfc1: set_w(rt, f(i.fs())); break;
        case Mtc1: line(std::format("{} = {};", f(i.fs()), w(rt))); break;
        case Cfc1: set_w(rt, std::format("cfc1(c, {}u)", i.fs())); break;
        case Ctc1: line(std::format("ctc1(c, {}u, {});", i.fs(), w(rt))); break;
        case AddS: line(std::format("{} = fp::ee::add(c.fcr31, {}, {});", f(i.fd()), f(i.fs()), f(i.ft()))); break;
        case SubS: line(std::format("{} = fp::ee::sub(c.fcr31, {}, {});", f(i.fd()), f(i.fs()), f(i.ft()))); break;
        case MulS: line(std::format("{} = fp::ee::mul(c.fcr31, {}, {});", f(i.fd()), f(i.fs()), f(i.ft()))); break;
        case DivS: line(std::format("{} = fp::ee::div(c.fcr31, {}, {});", f(i.fd()), f(i.fs()), f(i.ft()))); break;
        case SqrtS: line(std::format("{} = fp::ee::sqrt(c.fcr31, {});", f(i.fd()), f(i.ft()))); break;
        case AbsS: line(std::format("{} = {} & fp::kAbs;", f(i.fd()), f(i.fs()))); break;
        case MovS: line(std::format("{} = {};", f(i.fd()), f(i.fs()))); break;
        case NegS: line(std::format("{} = {} ^ fp::kSign;", f(i.fd()), f(i.fs()))); break;
        case RsqrtS: line(std::format("{} = fp::ee::rsqrt(c.fcr31, {}, {});", f(i.fd()), f(i.fs()), f(i.ft()))); break;
        case AddaS: line(std::format("c.facc = fp::ee::add(c.fcr31, {}, {});", f(i.fs()), f(i.ft()))); break;
        case SubaS: line(std::format("c.facc = fp::ee::sub(c.fcr31, {}, {});", f(i.fs()), f(i.ft()))); break;
        case MulaS: line(std::format("c.facc = fp::ee::mul(c.fcr31, {}, {});", f(i.fs()), f(i.ft()))); break;
        case MaddS: line(std::format("{} = fp::ee::madd(c.fcr31, c.facc, {}, {});", f(i.fd()), f(i.fs()), f(i.ft()))); break;
        case MsubS: line(std::format("{} = fp::ee::msub(c.fcr31, c.facc, {}, {});", f(i.fd()), f(i.fs()), f(i.ft()))); break;
        case MaddaS: line(std::format("c.facc = fp::ee::madd(c.fcr31, c.facc, {}, {});", f(i.fs()), f(i.ft()))); break;
        case MsubaS: line(std::format("c.facc = fp::ee::msub(c.fcr31, c.facc, {}, {});", f(i.fs()), f(i.ft()))); break;
        case CvtWS: line(std::format("{} = fp::cvt_w_s({});", f(i.fd()), f(i.fs()))); break;
        case CvtSW: line(std::format("{} = fp::cvt_s_w({});", f(i.fd()), f(i.fs()))); break;
        case MaxS: line(std::format("{} = fp::max({}, {});", f(i.fd()), f(i.fs()), f(i.ft()))); break;
        case MinS: line(std::format("{} = fp::min({}, {});", f(i.fd()), f(i.fs()), f(i.ft()))); break;
        case CF: line("fpu_compare(c, false);"); break;
        case CEq: line(std::format("fpu_compare(c, fp::key({}) == fp::key({}));", f(i.fs()), f(i.ft()))); break;
        case CLt: line(std::format("fpu_compare(c, fp::key({}) < fp::key({}));", f(i.fs()), f(i.ft()))); break;
        case CLe: line(std::format("fpu_compare(c, fp::key({}) <= fp::key({}));", f(i.fs()), f(i.ft()))); break;

        case Qmfc2:
            if (i.word & 1u) line("vu0_wait(c);");
            if (rt) line(std::format("{} = {};", reg(rt), vf(i.fs())));
            break;
        case Qmtc2:
            if (i.word & 1u) line("vu0_wait(c);");
            if (i.fs()) line(std::format("{} = {};", vf(i.fs()), reg(rt)));
            break;
        case Cfc2:
            if (i.fs() < 16) set_w(rt, vi(i.fs()));
            else set_w(rt, std::format("cfc2(c, {}u)", i.fs()));
            break;
        case Ctc2: line(std::format("ctc2(c, {}u, {});", i.fs(), w(rt))); break;
        case Vaddbc: vecbc("addbc", i, bcv(i)); break;
        case Vsubbc: vecbc("subbc", i, bcv(i)); break;
        case Vmaddbc: vecbc("maddbc", i, bcv(i)); break;
        case Vmsubbc: vecbc("msubbc", i, bcv(i)); break;
        case Vmaxbc: vecbc("maxbc", i, bcv(i)); break;
        case Vminibc: vecbc("minibc", i, bcv(i)); break;
        case Vmulbc: vecbc("mulbc", i, bcv(i)); break;
        case Vmulq: vecbc("mulbc", i, "c.vu0.q"); break;
        case Vmaxi: vecbc("maxbc", i, "c.vu0.i"); break;
        case Vmuli: vecbc("mulbc", i, "c.vu0.i"); break;
        case Vminii: vecbc("minibc", i, "c.vu0.i"); break;
        case Vaddq: vecbc("addbc", i, "c.vu0.q"); break;
        case Vmaddq: vecbc("maddbc", i, "c.vu0.q"); break;
        case Vaddi: vecbc("addbc", i, "c.vu0.i"); break;
        case Vmaddi: vecbc("maddbc", i, "c.vu0.i"); break;
        case Vsubq: vecbc("subbc", i, "c.vu0.q"); break;
        case Vmsubq: vecbc("msubbc", i, "c.vu0.q"); break;
        case Vsubi: vecbc("subbc", i, "c.vu0.i"); break;
        case Vmsubi: vecbc("msubbc", i, "c.vu0.i"); break;
        case Vadd: vec("add", i); break;
        case Vmadd: vec("madd", i); break;
        case Vmul: vec("mul", i); break;
        case Vmax: vec("max", i); break;
        case Vsub: vec("sub", i); break;
        case Vmsub: vec("msub", i); break;
        case Vmini: vec("mini", i); break;
        case Vopmsub: {
            const std::string k = vu0_old_ ? "" : known_args("opmsub", i, true, i.fs(), 14u, static_cast<int>(i.ft()), 14u, 14u);
            line(std::format("vu::{}(c.vu0, {}u, {}u, {}u);", k.empty() ? vu_name("opmsub") : "opmsub4" + k, i.fd(), i.fs(), i.ft()));
            break;
        }
        case Viadd: line(std::format("vu::set_vi(c.vu0, {}u, {} + {});", i.id(), vi(i.is()), vi(i.it()))); break;
        case Visub: line(std::format("vu::set_vi(c.vu0, {}u, {} - {});", i.id(), vi(i.is()), vi(i.it()))); break;
        case Viaddi: line(std::format("vu::set_vi(c.vu0, {}u, {} + {});", i.it(), vi(i.is()), i.imm5())); break;
        case Viand: line(std::format("vu::set_vi(c.vu0, {}u, {} & {});", i.id(), vi(i.is()), vi(i.it()))); break;
        case Vior: line(std::format("vu::set_vi(c.vu0, {}u, {} | {});", i.id(), vi(i.is()), vi(i.it()))); break;
        case Vcallms: line(std::format("vcallms(c, {}u);", i.imm15() * 8u)); break;
        case Vcallmsr: line("vcallms(c, c.vu0.cmsar0 * 8u);"); break;
        case Vaddabc: vaccbc("addabc", i, bcv(i)); break;
        case Vsubabc: vaccbc("subabc", i, bcv(i)); break;
        case Vmaddabc: vaccbc("maddabc", i, bcv(i)); break;
        case Vmsubabc: vaccbc("msubabc", i, bcv(i)); break;
        case Vmulabc: vaccbc("mulabc", i, bcv(i)); break;
        case Vmulaq: vaccbc("mulabc", i, "c.vu0.q"); break;
        case Vmulai: vaccbc("mulabc", i, "c.vu0.i"); break;
        case Vaddaq: vaccbc("addabc", i, "c.vu0.q"); break;
        case Vmaddaq: vaccbc("maddabc", i, "c.vu0.q"); break;
        case Vaddai: vaccbc("addabc", i, "c.vu0.i"); break;
        case Vmaddai: vaccbc("maddabc", i, "c.vu0.i"); break;
        case Vsubaq: vaccbc("subabc", i, "c.vu0.q"); break;
        case Vmsubaq: vaccbc("msubabc", i, "c.vu0.q"); break;
        case Vsubai: vaccbc("subabc", i, "c.vu0.i"); break;
        case Vmsubai: vaccbc("msubabc", i, "c.vu0.i"); break;
        case Vadda: vacc("adda", i); break;
        case Vmadda: vacc("madda", i); break;
        case Vmula: vacc("mula", i); break;
        case Vsuba: vacc("suba", i); break;
        case Vmsuba: vacc("msuba", i); break;
        case Vopmula: {
            std::string k = vu0_old_ ? "" : known_args("opmula", i, true, i.fs(), 14u, static_cast<int>(i.ft()), 14u, 0u);
            if (!k.empty()) k = k.substr(0, k.rfind(',')) + ">";  // opmula4 has no accumulator argument: <F, KS, KT>
            line(std::format("vu::{}(c.vu0, {}u, {}u);", k.empty() ? vu_name("opmula") : "opmula4" + k, i.fs(), i.ft()));
            break;
        }
        case Vitof0: case Vitof4: case Vitof12: case Vitof15: {
            const int frac = i.op == Vitof0 ? 0 : i.op == Vitof4 ? 4 : i.op == Vitof12 ? 12 : 15;
            line(std::format("vu::itof(c.vu0, {}u, {}u, {}u, {});", i.dest(), i.ft(), i.fs(), frac));
            break;
        }
        case Vftoi0: case Vftoi4: case Vftoi12: case Vftoi15: {
            const int frac = i.op == Vftoi0 ? 0 : i.op == Vftoi4 ? 4 : i.op == Vftoi12 ? 12 : 15;
            line(std::format("vu::{}(c.vu0, {}u, {}u, {}u, {});", vu0_old_ ? "ftoi" : "ftoi4", i.dest(), i.ft(), i.fs(), frac));
            break;
        }
        case Vabs: line(std::format("vu::{}(c.vu0, {}u, {}u, {}u);", vu_name("abs", false), i.dest(), i.ft(), i.fs())); break;
        case Vmove: line(std::format("vu::{}(c.vu0, {}u, {}u, {}u);", vu_name("move", false), i.dest(), i.ft(), i.fs())); break;
        case Vmr32: line(std::format("vu::{}(c.vu0, {}u, {}u, {}u);", vu_name("mr32", false), i.dest(), i.ft(), i.fs())); break;
        case Vclip: line(std::format("vu::clip(c.vu0, {}u, {}u);", i.fs(), i.ft())); break;
        case Vnop: case Vwaitq: break;
        case Vlqi: line(std::format("lqc2_vu(c, {}u, {}u, {}); vu::set_vi(c.vu0, {}u, {} + 1u);", i.dest(), i.ft(), vi(i.is()), i.is(), vi(i.is()))); break;
        case Vsqi: line(std::format("sqc2_vu(c, {}u, {}u, {}); vu::set_vi(c.vu0, {}u, {} + 1u);", i.dest(), i.fs(), vi(i.it()), i.it(), vi(i.it()))); break;
        case Vlqd: line(std::format("vu::set_vi(c.vu0, {}u, {} - 1u); lqc2_vu(c, {}u, {}u, {});", i.is(), vi(i.is()), i.dest(), i.ft(), vi(i.is()))); break;
        case Vsqd: line(std::format("vu::set_vi(c.vu0, {}u, {} - 1u); sqc2_vu(c, {}u, {}u, {});", i.it(), vi(i.it()), i.dest(), i.fs(), vi(i.it()))); break;
        case Vdiv: line(std::format("vu::div(c.vu0, {}.w[{}], {}.w[{}]);", vf(i.fs()), fsf, vf(i.ft()), ftf)); break;
        case Vsqrt: line(std::format("vu::sqrt(c.vu0, {}.w[{}]);", vf(i.ft()), ftf)); break;
        case Vrsqrt: line(std::format("vu::rsqrt(c.vu0, {}.w[{}], {}.w[{}]);", vf(i.fs()), fsf, vf(i.ft()), ftf)); break;
        case Vmtir: line(std::format("vu::set_vi(c.vu0, {}u, {}.w[{}]);", i.it(), vf(i.fs()), fsf)); break;
        case Vmfir: line(std::format("vu::mfir(c.vu0, {}u, {}u, {}u);", i.dest(), i.ft(), i.is())); break;
        case Vilwr:
            line(std::format("vu::set_vi(c.vu0, {2}u, vu_ld16(vu0_data() + vu0_addr({0}) + 4u * {1}u));",
                             vi(i.is()), std::countl_zero(i.dest() << 28), i.it()));
            break;
        case Viswr:
            line(std::format("for (int k = 0; k < 4; ++k) if (vu::lane({0}u, k)) vu_st32(vu0_data() + vu0_addr({2}) + 4u * k, {1});",
                             i.dest(), vi(i.it()), vi(i.is())));
            break;
        case Vrnext:
            line(std::format("c.vu0.r = vu::rand_next(c.vu0.r); vu::apply(c.vu0, {}u, {}u, [&](int) {{ return c.vu0.r | fp::kOne; }});", i.dest(), i.ft()));
            break;
        case Vrget: line(std::format("vu::apply(c.vu0, {}u, {}u, [&](int) {{ return c.vu0.r | fp::kOne; }});", i.dest(), i.ft())); break;
        case Vrinit: line(std::format("c.vu0.r = {}.w[{}] & 0x7FFFFFu;", vf(i.fs()), fsf)); break;
        case Vrxor: line(std::format("c.vu0.r = (c.vu0.r ^ {}.w[{}]) & 0x7FFFFFu;", vf(i.fs()), fsf)); break;

        default:
            line(std::format("stop(c, {}, \"{}\"); return;", pc(i.pc), name(i.op)));
            break;
        }
    }

    const Image &image_;
    Program &p_;
    const Links *links_;
    std::string prefix_;
    bool relocatable_;
    const CodegenOptions &options_;
    Layout layout_;
    std::vector<std::map<std::uint32_t, std::uint16_t>> ids_;
    std::vector<bool> has_code_;
    std::uint32_t base_{};
    std::set<std::uint32_t> labels_;
    bool flags_dead_{};  // the instruction simple() is writing sets vector-unit flags that nothing can see (vu0_flags_unseen)
    const bool vu0_old_ = [] { const char *e = std::getenv("PS2_VU0_HELPERS"); return e && std::string_view(e) == "old"; }();
    const bool known_off_ = [] { const char *e = std::getenv("PS2_VU0_KNOWN"); return e && std::string_view(e) == "0"; }();
    const bool countdown_off_ = [] { const char *e = std::getenv("PS2_EE_COUNTDOWN"); return e && std::string_view(e) == "0"; }();
    std::size_t unserved_{};  // branch targets without a label that left through the dispatcher (see unserved())
    std::string *capture_{};
    bool collecting_{};
    std::set<std::uint32_t> reached_, called_, resumes_;
    std::uint32_t pending_{};
    const std::set<std::uint32_t> *cover_ = nullptr;  // (CodegenOptions::cover of this image; null: no cover given)
    const std::set<std::uint32_t> no_cover_;
    std::uint64_t stretches_ = 0, cold_stretches_ = 0;
    bool after_cold_ = false;  // (the stretch written last is one no run began)
    const std::set<std::uint32_t> *ran_ = nullptr, *far_ = nullptr;  // (CodegenOptions::ran and far of this image)
    bool near_ = false;  // (the stretch being written ran and stayed in main memory: mem())
    std::uint64_t near_stretches_ = 0;
    // (quad(): the address of the last store of a quadword held as it lies, by register; where the scope of the ones
    // declared ends)
    std::uint32_t quad_last_[32]{}, quad_scope_end_{}, quad_declared_{};
    const bool quads_on_ = [] { const char *e = std::getenv("PS2_EE_QUADS"); return !(e && std::string_view(e) == "0"); }();
    const bool narrow_on_ = [] { const char *e = std::getenv("PS2_EE_NARROW"); return !(e && std::string_view(e) == "0"); }();
    const bool vu_runs_on_ = [] { const char *e = std::getenv("PS2_EE_VU0_RUNS"); return !(e && std::string_view(e) == "0"); }();
    std::ostringstream out_;
    // the register cache (see cached())
    const std::set<std::uint32_t> *flag_setters_{};
    const bool cache_on_ = [] { const char *e = std::getenv("PS2_EE_REGCACHE"); return !(e && std::string_view(e) == "0"); }();
    bool direct_{};
    const bool mix_on_ = std::getenv("PS2_EE_MIX") != nullptr;
    std::array<std::uint32_t, 8> mix_{};
    bool trial_{}, trial_bad_{};
    bool in_cond_{};
    mutable std::array<bool, 32> sx_{};
    // (write_unit: what each label is found to know, by its key, and what the second writing starts it with)
    mutable std::map<std::uint32_t, std::uint32_t> found_sx_;
    std::map<std::uint32_t, std::uint32_t> seed_sx_;
    const bool seed_on_ = [] { const char *e = std::getenv("PS2_EE_SEED"); return !(e && std::string_view(e) == "0"); }();
    const bool local_always_ = [] { const char *e = std::getenv("PS2_EE_HELD"); return e && std::string_view(e) == "0"; }();
    bool local_{};                       // this unit holds nothing across a label (PS2_EE_HELD=0, CodegenOptions::held_units)
    mutable std::vector<Event> events_;  // what the unit's code does to the registers, in the order it is written (note())
    mutable std::uint32_t backs_{}, agains_{}, edges_{};
    std::set<std::uint32_t> stubs_;      // the labels that have an entry (entered())
    std::set<std::uint32_t> call_targets_;  // the functions the code calls by their address
    // (plan_threads: the unit's calls that are gotos, the functions they go to, and a JR RA's places to come back to)
    std::set<std::uint32_t> threaded_, thread_targets_;
    std::map<std::uint32_t, std::vector<std::uint32_t>> thread_returns_;
    // (off unless PS2_EE_THREADS=1. Exact on the PC. On the Wii it brings Tekken 5's fight 0.13 ms of 32.8, and one
    // unit, a_001F015C unit_003B, runs wrong as devkitPPC's GCC 16.1 makes it at -Os, under Dolphin's translator and
    // its interpreter alike; at -O1, -O2 or -Os with -fschedule-insns it runs right, and so it does with fewer of
    // its 135 calls threaded, whichever they are. PS2_EE_THREAD_UNITS and PS2_EE_THREAD_SITES narrow it down.)
    const bool threads_on_ = [] { const char *e = std::getenv("PS2_EE_THREADS"); return e && std::string_view(e) == "1"; }();
    std::uint32_t lo_{}, hi_{};          // the code being written: the unit, or a function copied into it (copy())
    bool copy_{};
    std::uint32_t copy_id_{}, copy_ret_{}, copy_ret_key_{}, copies_{}, copy_deep_{};
    std::string copy_ret_name_;
    std::uint32_t copied_words_{};       // the instructions copied into this unit so far
    // (PS2_EE_COPY_CALLS=1: functions that call are copied too; PS2_EE_COPY_ROOM=<instructions>: a unit's most)
    const bool copy_calls_ = [] { const char *e = std::getenv("PS2_EE_COPY_CALLS"); return e && std::string_view(e) == "1"; }();
    const std::uint32_t copy_room_ = [] { const char *e = std::getenv("PS2_EE_COPY_ROOM"); return e ? static_cast<std::uint32_t>(std::strtoul(e, nullptr, 10)) : 12000u; }();
    std::uint64_t hot_calls_{};          // all the calls of CodegenOptions::hot_entries
    const bool copies_on_ = [] { const char *e = std::getenv("PS2_EE_COPIES"); return !(e && std::string_view(e) == "0"); }();
    mutable std::set<std::uint32_t> whole_;  // the registers that line uses as c.r[n]
    std::map<std::uint32_t, bool> cond_saved_;
};

}

// The COP2 instructions of a translation whose flags its own CFC2s of the status (16) and MAC (17) registers read: for
// each such CFC2 the flag-setting instruction before it on the straight line (nothing can enter between the two, and no
// branch lies there). False when one CFC2 has no such instruction: then the flags it sees come from somewhere this
// does not look, and every instruction has to be judged the careful way.
bool flag_setters_read(const Translation &t, std::set<std::uint32_t> &setters) {
    const Program &p = *t.program;
    std::set<std::uint32_t> targets(p.entries.begin(), p.entries.end());
    for (std::uint32_t a = p.base; a < p.end; a += 4) {
        if (!p.is_code(a)) continue;
        const Insn i = decode(*t.image->word(a), a);
        const Flow fl = flow(i.op);
        if (fl == Flow::Branch || fl == Flow::BranchLikely || fl == Flow::Jump || i.op == Jal) targets.insert(i.branch_target_of());
        if (has_delay_slot(i.op)) targets.insert(a + 8);  // (where a call returns to, and where the fall-through goes)
    }
    for (std::uint32_t a = p.base; a < p.end; a += 4) {
        if (!p.is_code(a)) continue;
        const Insn reader = decode(*t.image->word(a), a);
        if (reader.op != Cfc2 || (reader.fs() != 16 && reader.fs() != 17)) continue;
        bool found = false;
        for (std::uint32_t b = a; !found;) {
            if (targets.count(b) || b < p.base + 4 || !p.is_code(b - 4)) break;  // (code can arrive here from elsewhere)
            b -= 4;
            const Insn i = decode(*t.image->word(b), b);
            if (flow(i.op) != Flow::None || i.op == Syscall || i.op == Vcallms || i.op == Vcallmsr) break;
            if (vu0_flag_effect(i) == Vu0Flags::Sets) {
                setters.insert(b);
                found = true;
            }
        }
        if (!found) return false;
    }
    return true;
}

void generate(const std::vector<Translation> &translations, const CodegenOptions &options) {
    fs::create_directories(ps2::os::path(options.output));
    std::vector<std::set<std::uint32_t>> flag_setters(translations.size());
    bool by_readers = options.vu0_flags_readers;
    if (by_readers) {
        std::size_t readers = 0;
        for (std::size_t k = 0; k < translations.size() && by_readers; ++k) {
            by_readers = flag_setters_read(translations[k], flag_setters[k]);
            readers += flag_setters[k].size();
        }
        if (!options.quiet)
            std::printf(by_readers ? "VU0 flags: %zu instructions keep theirs (the ones a CFC2 reads)\n"
                                   : "VU0 flags: a CFC2 reads flags from further away than this looks; every instruction is judged by what follows it\n", readers);
    }
    std::ostringstream header, table, modules, soft_cases;
    // A live library (options.live_stamp, runtime/src/ee_live.cpp) is compiled against the live variant of the runtime headers: the
    // runner's functions are reached through a table (ps2/ee_live_abi.hpp), defined once in table.cpp.
    const bool live = options.live_stamp != 0;
    header << "#pragma once\n\n" << (live ? "#define PS2_LIVE_EE 1\n" : "") << "#include \"ps2/generated.hpp\"\n";
    if (!options.natives.empty()) {
        header << "#include \"ps2/ee_native.hpp\"\n\nnamespace ps2::native {\n";
        std::set<std::string> names;
        for (const auto &[a, n] : options.natives) names.insert(n.name);
        for (const std::string &name : names) header << "std::int32_t " << name << "(ps2::Cpu &c);\n";
        header << "}\n";
    }
    header << "\nnamespace gen {\n";
    if (live) table << "#define PS2_LIVE_EE 1\n#define PS2_LIVE_EE_DEFINE 1\n#include \"ps2/ee_live_abi.hpp\"\n";
    table << "#include \"units.hpp\"\n\nnamespace gen {\n\n";
    std::size_t written = 0, main_units = 0, module_count = 0;
    std::vector<std::string> unit_names, cold_units;
    for (const Translation &t : translations) {
        const std::vector<UnitRow> rows = Generator(t, options, by_readers ? &flag_setters[&t - translations.data()] : nullptr).run();
        written += rows.size();
        for (const UnitRow &r : rows) {
            unit_names.push_back(r.function);
            if (r.cold) cold_units.push_back(r.function);
            header << "void " << r.function << "(ps2::Cpu &c, std::uint32_t entry, std::uint32_t depth);\n";
            header << "extern const std::uint32_t " << r.table << "[];\n";
        }
        table << "const ps2::UnitInfo " << (t.relocatable || t.fixed_module ? t.prefix + "units" : "kUnits") << "[] = {\n";
        for (const UnitRow &r : rows)
            table << std::format("    {{{}, {}u, &{}, {}}},\n", hex(t.fixed_module ? r.base - t.fixed_base : r.base), r.size, r.function, r.table);
        table << "};\n\n";
        if (!t.relocatable && !t.fixed_module) {
            main_units = rows.size();
            continue;
        }
        // (ModuleInfo::checks in ps2/generated.hpp: the stretches, then a number for every 32 checked words)
        {
            std::vector<std::pair<std::uint32_t, std::uint32_t>> runs;
            std::vector<std::uint32_t> sums;
            std::uint32_t sum = 0x811C9DC5u, in_block = 0;
            for (const auto &[at, value] : t.checks) {
                if (!runs.empty() && runs.back().first + 4 * runs.back().second == at) ++runs.back().second;
                else runs.push_back({at, 1});
                sum = (sum ^ value) * 0x01000193u;
                if (++in_block == 32) {
                    sums.push_back(sum);
                    sum = 0x811C9DC5u;
                    in_block = 0;
                }
            }
            if (in_block) sums.push_back(sum);
            table << "const std::uint32_t " << t.prefix << "checks[] = {" << runs.size() << "u, ";
            for (const auto &[at, words] : runs) table << std::format("{}, {}u, ", hex(at), words);
            for (const std::uint32_t v : sums) table << hex(v) << ", ";
            table << "};\n\n";
        }
        modules << std::format("    {{\"{}\", {}, {}, {}checks, {}u, {}units, {}u}},\n", t.name, hex(t.fixed_base), hex(t.size), t.prefix, t.checks.size(), t.prefix, rows.size());
        if (live && !t.soft.empty()) {
            table << "const std::uint32_t " << t.prefix << "soft[] = {";
            for (const std::uint32_t word : t.soft) table << hex(word) << ", ";
            table << "};\n\n";
            soft_cases << std::format("    case {}u: *count = {}u; return gen::{}soft;\n", module_count, t.soft.size(), t.prefix);
        }
        ++module_count;
    }
    header << "}\n";
    if (module_count) table << "const ps2::ModuleInfo kModules[] = {\n" << modules.str() << "};\n\n";
    if (live) {
        table << "}\n\n";
        table << "#if defined(_WIN32)\n#define PS2_LIVE_EXPORT extern \"C\" __declspec(dllexport)\n#else\n"
                 "#define PS2_LIVE_EXPORT extern \"C\" __attribute__((visibility(\"default\")))\n#endif\n\n";
        table << std::format("PS2_LIVE_EXPORT std::uint64_t ps2_ee_live_stamp() {{ return 0x{:016X}ull; }}\n\n", options.live_stamp);
        table << "PS2_LIVE_EXPORT const ps2::ModuleInfo *ps2_ee_live_init(const ps2::EeLiveHost *host, std::uint32_t *count) {\n"
                 "    *count = 0;\n"
                 "    if (host->layout != (static_cast<std::uint64_t>(sizeof(ps2::Cpu)) | (static_cast<std::uint64_t>(sizeof(ps2::EeLiveHost)) << 32))) return nullptr;\n"
                 "    ps2::g_ee_host = host;\n"
                 "    ps2::g_live_ram = host->ram;\n"
                 "    ps2::g_live_spr = host->spr;\n"
                 "    ps2::g_watch_on = host->watch_on;\n"
                 "    ps2::g_watch_base = host->watch_base;\n"
                 "    ps2::g_watch_end = host->watch_end;\n";
        table << "    *count = " << module_count << "u;\n    return gen::kModules;\n}\n\n";
        table << "PS2_LIVE_EXPORT const std::uint32_t *ps2_ee_live_soft(std::uint32_t module, std::uint32_t *count) {\n    *count = 0;\n    switch (module) {\n"
              << soft_cases.str() << "    default: break;\n    }\n    return nullptr;\n}\n";
    } else {
        table << "}\n\nvoid register_generated_code() { ps2::register_units(gen::kUnits, " << main_units << "u);";
        if (module_count) table << " ps2::register_modules(gen::kModules, " << module_count << "u);";
        table << " }\n";
    }
    write_if_changed(ps2::os::path(options.output) / "units.hpp", header.str());
    write_if_changed(ps2::os::path(options.output) / "table.cpp", table.str());
    // (with a cover: the units none of whose code began in a run, a name a line; the Wii's build keeps them whole and
    // small in MEM2, wii/cmake/Ps2Title.cmake)
    {
        std::string names;
        for (const std::string &name : cold_units) names += name + "\n";
        const auto path = ps2::os::path(options.output) / "cold_units.txt";
        if (options.cover_known) write_if_changed(path, names);
        else fs::remove(path);
    }
    // Units of an earlier translation that this one no longer has (a module
    // regrouped under a new name, a smaller image) would still be built.
    std::set<std::string> kept;
    for (const std::string &name : unit_names) kept.insert(name + ".cpp");
    static const std::regex unit_file("(m_.*_)?unit_[0-9A-F]{4}\\.cpp");
    for (const auto &entry : fs::directory_iterator(ps2::os::path(options.output))) {
        const std::string file = entry.path().filename().string();
        if (std::regex_match(file, unit_file) && !kept.contains(file)) fs::remove(entry.path());
    }
    if (!options.quiet) std::printf("%zu units written to %s\n", written, options.output.c_str());
}

}
