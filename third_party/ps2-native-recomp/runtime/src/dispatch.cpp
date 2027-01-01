// PS2_NO_EE_INTERPRETER: main processor code that was not translated stops the run and names its address. A strict build
// has no interpreter at all, and the Wii runner of wii/ links none either.
#if defined(PS2WII_STRICT_AOT) && !defined(PS2_NO_EE_INTERPRETER)
#define PS2_NO_EE_INTERPRETER 1
#endif
#include "interp.hpp"

#include "ps2/ee_live.hpp"
#include "ps2/generated.hpp"
#include "ps2/os.hpp"
#include "ps2/system.hpp"
#include "dispatch_cache.hpp"

#include <cstdlib>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <deque>
#if !defined(__wii__)
#include <fstream>
#include <set>
#endif
#include <unordered_map>
#include <string>
#include <vector>

#if defined(PS2WII_WII) && defined(PS2WII_BOOT_DIAGNOSTICS)
extern "C" void ps2wii_trace_sync(const char *stage);
#endif

namespace ps2 {

namespace {

std::vector<UnitInfo> g_units;
std::vector<const UnitInfo *> g_index;
std::uint32_t g_origin = 0;
std::uint32_t g_unit_size = 1;
std::uint32_t g_unit_shift = 0;  // log2 of g_unit_size, 32 when it is no power of two
std::uint32_t g_span = 0;        // the bytes from g_origin the units' index covers
#if !defined(__wii__)
std::set<std::uint32_t> g_misses;
std::set<std::string> g_module_misses;
#endif

constexpr std::uint32_t kModuleMagic = 0x32524E53u;
// The "xff2" objects of Shadow of the Colossus: same search, the size sits at 0x14
constexpr std::uint32_t kXffMagic = 0x32666678u;

// The soft checks of one module, by entry offset (ee_live.hpp, SoftChecks).
struct SoftIndex {
    std::unordered_map<std::uint32_t, const std::uint32_t *> groups;   // entry offset -> {entry offset, n, n * {offset, word}}
};

struct Instance {
    std::uint32_t base;
    const ModuleInfo *module;
    int rank;
    const SoftIndex *soft = nullptr;
};

// Every module there is: the ones the build was translated with and the ones translated while the game ran (ee_live.cpp, added by
// add_modules). A deque, so that an Instance can point at a module while more are added.
std::deque<ModuleInfo> g_modules;
// How good each module's code is, in step with g_modules: of two modules of the same content that both have an entry, the higher rank
// runs (ee_live.cpp translates a window quickly first, with little optimisation, and again with more in the background).
std::deque<int> g_ranks;
// The soft checks of each module, in step with g_modules (empty for a module that has none).
std::deque<SoftIndex> g_soft;
// What each module is, in step with g_modules: a module of the build or of a live library (kModule), or a view of one that ee_live.cpp made
// when the memory holds the same code under another image name (kViewCovers, kViewPartial; ee_live.hpp, add_view_module).
enum ModuleKind : std::uint8_t { kModule, kViewCovers, kViewPartial };
std::deque<std::uint8_t> g_kinds;
int g_max_rank = 0;
std::uint32_t g_epoch = 0;   // modules_epoch(): counts the modules added while the game runs
std::uint32_t g_module_span = 0;
std::vector<Instance> g_instances;

// A module's checks (generated.hpp, ModuleInfo::checks): the stretches of checked words, and a number for every
// kCheckBlock of those words in a row (a step per word that no change of one word leaves the same).
inline std::uint32_t check_step(std::uint32_t sum, std::uint32_t word) { return (sum ^ word) * 0x01000193u; }

// The blocks of the module's checked words that are not what the translation was made of, as the module lies at `base`
// (`first`: the offset the first of them starts at). `all` false: the first one is enough.
std::uint32_t changed_blocks(const ModuleInfo &m, std::uint32_t base, bool all, std::uint32_t *first = nullptr) {
    if (!m.check_count) return 0;
    const std::uint32_t runs = m.checks[0];
    const std::uint32_t *const run = m.checks + 1, *const sums = run + 2 * runs;
    std::uint32_t sum = kCheckSeed, in_block = 0, block = 0, bad = 0, block_at = 0;
    for (std::uint32_t r = 0; r < runs; ++r) {
        const std::uint32_t at = run[2 * r], words = run[2 * r + 1];
        for (std::uint32_t k = 0; k < words; ++k) {
            if (!in_block) block_at = at + 4 * k;
            sum = check_step(sum, ld32(base + at + 4 * k));
            if (++in_block < kCheckBlock) continue;
            if (sum != sums[block] && !bad++) {
                if (first) *first = block_at;
                if (!all) return 1;
            }
            ++block;
            sum = kCheckSeed;
            in_block = 0;
        }
    }
    if (in_block && sum != sums[block] && !bad++ && first) *first = block_at;
    return bad;
}

bool loaded_at(const ModuleInfo &m, std::uint32_t base) {
    if (m.fixed_base) {
        if (base != m.fixed_base) return false;
    } else if (ld32(base + (ld32(base) == kXffMagic ? 0x14u : 0x2Cu)) != m.size) {
        return false;
    }
    return !changed_blocks(m, base, false);
}

// Where the turning check of a module is (spot() below).
struct Turn {
    std::uint32_t run = 0, in_run = 0, block = 0, in_block = 0, sum = kCheckSeed;
};
std::unordered_map<const std::uint32_t *, Turn> g_turns;
void drop_turns();

// What dispatch() found for a pc in a module with a fixed base: the next call there skips the search (the instances, the
// module's units, the soft checks' map) and only proves what the search proves on every call, the turning check word and
// the entry's own soft words. Dropped whenever the instances or the modules change.
struct Hit {
    std::uint32_t pc = ~0u;
    std::uint32_t base = 0;
    const ModuleInfo *module = nullptr;
    const UnitInfo *unit = nullptr;
    const std::uint32_t *group = nullptr;
    std::uint16_t entry = 0;
};
constexpr std::uint32_t kHits = 2048;
Hit g_hits[kHits];
void drop_hits() {
    for (Hit &h : g_hits) h.pc = ~0u;
    drop_turns();  // (a module that is gone may leave its checks' place to another)
}

// The word a call looks at turns with each call, so every translated code word
// is proven again within check_count calls: one word per call keeps calls
// cheap while even a one word change of the image is caught in time. (A word goes
// into its block's number; the number is compared when the block is through.)
const std::uint32_t *g_turn_of = nullptr;
Turn *g_turn = nullptr;
void drop_turns() {
    g_turns.clear();
    g_turn_of = nullptr;
    g_turn = nullptr;
}

bool spot(const ModuleInfo &m, std::uint32_t base) {
    if (g_turn_of != m.checks) {  // (most calls are into the module of the call before)
        g_turn = &g_turns[m.checks];
        g_turn_of = m.checks;
    }
    Turn &t = *g_turn;
    const std::uint32_t runs = m.checks[0];
    const std::uint32_t *const run = m.checks + 1 + 2 * t.run;
    t.sum = check_step(t.sum, ld32(base + run[0] + 4 * t.in_run));
    bool through = false;
    if (++t.in_run == run[1]) {
        t.in_run = 0;
        if (++t.run == runs) {
            t.run = 0;
            through = true;
        }
    }
    if (++t.in_block < kCheckBlock && !through) return true;
    const bool ok = t.sum == m.checks[1 + 2 * runs + t.block];
    t.block = through ? 0 : t.block + 1;
    t.in_block = 0;
    t.sum = kCheckSeed;
    return ok;
}

const Instance *in_place(const Instance &i) {
    static const bool full = std::getenv("PS2_WINDOW_FULL") != nullptr;
    if (full || !i.module->fixed_base) return loaded_at(*i.module, i.base) ? &i : nullptr;
    if (!i.module->check_count) return &i;
    return spot(*i.module, i.base) ? &i : nullptr;
}

// Adds an instance, keeping g_instances in order of rank (higher first, the earlier one first among equals): the first one in place that
// has an entry is the one that runs.
Instance *add_instance(std::uint32_t base, const ModuleInfo *m, int rank, const SoftIndex *soft = nullptr) {
    drop_hits();
    auto at = g_instances.begin();
    while (at != g_instances.end() && at->rank >= rank) ++at;
    return &*g_instances.insert(at, Instance{base, m, rank, soft && !soft->groups.empty() ? soft : nullptr});
}

const UnitInfo *module_unit(const ModuleInfo &m, std::uint32_t offset) {
    for (std::uint32_t k = 0; k < m.count; ++k)
        if (offset - m.units[k].base < m.units[k].size) return &m.units[k];
    return nullptr;
}

// The translated code of a module at pc: its unit and the entry number there, zero when the module does not have that entry.
std::uint16_t module_entry(const Instance &i, std::uint32_t pc, const UnitInfo *&unit) {
    unit = module_unit(*i.module, pc - i.base);
    const std::uint32_t entry = unit ? unit_entry(unit->entries, unit->size >> 7, (pc - i.base - unit->base) >> 2) : 0;
    if (entry && i.soft) {
        // An entry that only a guess found: it is served while its own first words are what was translated.
        if (const auto at = i.soft->groups.find(pc - i.base); at != i.soft->groups.end()) {
            const std::uint32_t *group = at->second;
            for (std::uint32_t k = 0; k < group[1]; ++k)
                if (ld32(i.base + group[2 + 2 * k]) != group[3 + 2 * k]) return 0;
        }
    }
    return entry;
}

// The module that serves a window or relocatable module at pc. With `needs_entry` the first module in place that has code for pc
// itself: a window can hold several modules of the same content, the ones the build was translated with and the ones added while the
// game ran, each knowing different entry points (ee_live.cpp translates only what the game reached).
const Instance *instance_for(std::uint32_t pc, bool needs_entry = false) {
    const UnitInfo *unit = nullptr;
    bool serving = false;  // a module in place covers pc, but has no code for it
    for (std::size_t k = 0; k < g_instances.size(); ++k) {
        const Instance &i = g_instances[k];
        if (pc - i.base >= i.module->size) continue;
        if (!in_place(i)) {
            drop_hits();
            g_instances.erase(g_instances.begin() + static_cast<std::ptrdiff_t>(k));
            --k;
            continue;
        }
        if (!needs_entry || module_entry(i, pc, unit)) return &i;
        serving = true;
    }
    if (g_modules.empty() || pc >= kRamSize) return nullptr;
    // A code window rewritten by the game holds fixed base modules, each an
    // image of one content. The ones whose check words are in place serve it,
    // the best ones first.
    for (int rank = g_max_rank; rank >= 0; --rank) {
        for (std::size_t k = 0; k < g_modules.size(); ++k) {
            const ModuleInfo &m = g_modules[k];
            if (g_ranks[k] != rank) continue;
            if (m.fixed_base && pc - m.fixed_base < m.size && loaded_at(m, m.fixed_base)) {
                if (std::any_of(g_instances.begin(), g_instances.end(), [&](const Instance &i) { return i.module == &m; })) continue;
                const Instance *added = add_instance(m.fixed_base, &m, rank, &g_soft[k]);
                if (!needs_entry || module_entry(*added, pc, unit)) return added;
                serving = true;
            }
        }
    }
    if (serving) return nullptr;
    for (std::uint32_t at = pc & ~15u; pc - at < g_module_span; at -= 16) {
        if (const std::uint32_t magic = ld32(at); magic == kModuleMagic || magic == kXffMagic) {
            for (const ModuleInfo &m : g_modules)
                if (pc - at < m.size && loaded_at(m, at)) {
                    // The same answer as the loops above give a module that is an instance already: it stays registered either way, and
                    // with needs_entry it serves pc only when it has that entry (a pc inside a function it translated is not an entry).
                    const Instance *added = add_instance(at, &m, 0);
                    return !needs_entry || module_entry(*added, pc, unit) ? added : nullptr;
                }
            // A stray "xff2" word (a string, data) is not a header: look further back
            if (magic == kModuleMagic) return nullptr;
        }
        if (at < 16) break;
    }
    return nullptr;
}

// (a pc outside the units, a module's, is known by one compare: a division is forty of the Wii's cycles, and the size
// is a power of two in every build so far)
const UnitInfo *unit_for(std::uint32_t pc) {
    const std::uint32_t off = pc - g_origin;
    if (off >= g_span) return nullptr;
    return g_index[g_unit_shift < 32u ? off >> g_unit_shift : off / g_unit_size];
}

// (not on the console: its runner has no file to write them to. wii/tools/explore.py reads them from ps2check.)
#if !defined(__wii__)
void record_miss(std::uint32_t pc) {
    if (const Instance *m = instance_for(pc)) {
        char token[96];
        std::snprintf(token, sizeof token, "%s:%x", m->module->name, pc - m->base);
        if (!g_module_misses.insert(token).second || g_options.misses_path.empty()) return;
        std::ofstream(os::path(g_options.misses_path), std::ios::app | std::ios::binary) << token << "\n";
        return;
    }
    if (!g_misses.insert(pc).second || g_options.misses_path.empty()) return;
    std::ofstream out(os::path(g_options.misses_path), std::ios::app | std::ios::binary);
    out << std::hex << pc << "\n";
}
#endif

}

void register_units(const UnitInfo *units, std::uint32_t count) {
    g_units.assign(units, units + count);
    if (g_units.empty()) return;
    std::sort(g_units.begin(), g_units.end(), [](const UnitInfo &a, const UnitInfo &b) { return a.base < b.base; });
    g_origin = g_units.front().base;
    g_unit_size = g_units.front().size;
    g_index.assign((g_units.back().base - g_origin) / g_unit_size + 1, nullptr);
    for (const UnitInfo &u : g_units) g_index[(u.base - g_origin) / g_unit_size] = &u;
    g_unit_shift = 32;
    for (std::uint32_t k = 0; k < 32; ++k)
        if (g_unit_size == (1u << k)) g_unit_shift = k;
    const std::uint64_t span = static_cast<std::uint64_t>(g_index.size()) * g_unit_size;
    g_span = span > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<std::uint32_t>(span);
}

// The units serve the boot program's code without looking at memory. A program the game starts with LoadExecPS2 or ExecPS2 usually sits
// at the same addresses, and the boot program's code would run in its place: kernel.cpp switches them off then, and on again when the
// boot program itself runs again. Off, no pc has a unit, and modules, live translation or the interpreter serve it.
void set_program_units(bool on) {
    static std::vector<const UnitInfo *> parked;
    if (!on && !g_index.empty()) parked.swap(g_index), g_index.clear();
    else if (on && g_index.empty() && !parked.empty()) g_index.swap(parked);
}

bool program_units_on() { return !g_index.empty() || g_units.empty(); }

void register_modules(const ModuleInfo *modules, std::uint32_t count) {
    g_modules.assign(modules, modules + count);
    g_ranks.assign(count, 0);
    g_soft.assign(count, SoftIndex{});
    g_kinds.assign(count, kModule);
    g_max_rank = 0;
    ++g_epoch;
    g_instances.clear();
    g_module_span = 0;
    for (std::uint32_t k = 0; k < count; ++k) g_module_span = std::max(g_module_span, modules[k].size);
}

void add_modules(const ModuleInfo *modules, std::uint32_t count) { add_modules_ranked(modules, count, 0); }

void invalidate_window_instances() { g_instances.clear(); }

void add_modules_ranked(const ModuleInfo *modules, std::uint32_t count, int rank, const SoftChecks *soft) {
    for (std::uint32_t k = 0; k < count; ++k) {
        g_modules.push_back(modules[k]);
        g_ranks.push_back(rank);
        g_kinds.push_back(kModule);
        SoftIndex &index = g_soft.emplace_back();
        if (soft && soft[k].words)
            for (std::uint32_t at = 0; at + 2 <= soft[k].count && at + 2 + 2 * soft[k].words[at + 1] <= soft[k].count; at += 2 + 2 * soft[k].words[at + 1])
                index.groups.emplace(soft[k].words[at], soft[k].words + at);
        g_module_span = std::max(g_module_span, modules[k].size);
    }
    ++g_epoch;
    // A module of a better rank than the ones in use must be looked at first: the instances made so far are made again when they are
    // needed (they are only a cache of which modules are in place; a function that is running goes on in the code it started in).
    if (rank > g_max_rank) g_max_rank = rank;
    if (rank > 0) g_instances.clear();
    drop_hits();
}

void add_view_module(const ModuleInfo &view, int rank, bool covers) {
    g_modules.push_back(view);
    g_ranks.push_back(rank);
    g_kinds.push_back(covers ? kViewCovers : kViewPartial);
    g_soft.emplace_back();
    g_module_span = std::max(g_module_span, view.size);
    ++g_epoch;
    if (rank > g_max_rank) g_max_rank = rank;
    if (rank > 0) g_instances.clear();
}

std::vector<CoveringModule> modules_covering(std::uint32_t pc) {
    std::vector<CoveringModule> out;
    for (std::size_t k = 0; k < g_modules.size(); ++k)
        if (g_kinds[k] == kModule && g_modules[k].fixed_base && pc - g_modules[k].fixed_base < g_modules[k].size) out.push_back({&g_modules[k], g_ranks[k]});
    return out;
}

bool window_reused(std::uint32_t base, std::uint32_t size) {
    for (std::size_t k = 0; k < g_modules.size(); ++k) {
        const ModuleInfo &m = g_modules[k];
        if (g_kinds[k] == kViewCovers && base >= m.fixed_base && base - m.fixed_base <= m.size && size <= m.size - (base - m.fixed_base) && loaded_at(m, m.fixed_base)) return true;
    }
    return false;
}

bool module_in_place(const ModuleInfo &m) { return m.fixed_base && loaded_at(m, m.fixed_base); }

bool window_module_in_place(std::uint32_t pc) { return instance_for(pc) != nullptr; }

int serving_rank(std::uint32_t pc) {
    if (const Instance *i = instance_for(pc, true)) return i->rank;
    return -1;
}

bool window_covered(std::uint32_t base, std::uint32_t size) {
    // A module that holds the range, whatever base it begins at (windows are steps of 16 KiB in one area, and a window inside a
    // translated one holds the same code).
    // A view that serves only part of its module (ee_live.cpp, add_view_module) does not count: the window still wants a translation of its own.
    for (std::size_t k = 0; k < g_modules.size(); ++k) {
        const ModuleInfo &m = g_modules[k];
        if (g_kinds[k] != kViewPartial && m.fixed_base && base >= m.fixed_base && base - m.fixed_base <= m.size && size <= m.size - (base - m.fixed_base) && loaded_at(m, m.fixed_base)) return true;
    }
    return false;
}

std::string module_report(std::uint32_t pc) {
    std::size_t covering = 0, changed = 0;
    std::string example;
    for (std::size_t i = 0; i < g_modules.size(); ++i) {
        const ModuleInfo &m = g_modules[i];
        if (g_kinds[i] != kModule || !m.fixed_base || pc - m.fixed_base >= m.size) continue;   // views are said by ee_live.cpp itself
        ++covering;
        std::uint32_t first = 0;
        const std::uint32_t bad = changed_blocks(m, m.fixed_base, true, &first);
        if (!bad) continue;
        if (!changed++) {
            char text[160];
            std::snprintf(text, sizeof text, "; first of them: %s, %u of the %u-word blocks of its %u checked words differ, the first from 0x%08X", m.name, bad,
                          kCheckBlock, m.check_count, m.fixed_base + first);
            example = text;
        }
    }
    char text[96];
    std::snprintf(text, sizeof text, "%zu modules cover it, %zu of them are not in place", covering, changed);
    return text + example;
}

#if defined(PS2WII_WII) && defined(PS2WII_BOOT_DIAGNOSTICS)
// Sampling must not discover or evict modules, or change the dispatch cache.
const char *diagnostic_module(std::uint32_t pc, std::uint32_t &base) {
    base = 0;
    const UnitInfo *unit = unit_for(pc);
    if (unit && unit->entries[(pc - unit->base) >> 2]) return "resident";
    for (const auto &i : g_instances) {
        if (pc - i.base >= i.module->size || !loaded_at(*i.module, i.base)) continue;
        if (!module_entry(i, pc, unit)) continue;
        base = i.base;
        return i.module->name;
    }
    return "unknown";
}
#endif

bool has_code(std::uint32_t pc) {
    const UnitInfo *u = unit_for(pc);
    if (u && unit_entry(u->entries, u->size >> 7, (pc - u->base) >> 2) != 0) return true;
    return instance_for(pc, true) != nullptr;
}

// ---------------------------------------------------------------------------------------------------------------- the interpreter (interp.cpp)

namespace {

// PS2_INTERP_RANGE=lo,hi (hex) or "all". A plain struct the dispatcher tests directly, filled by read_dispatch_switches() at the start
// of main(): a constructor would read the environment when the program loads, before main() puts switches.txt in.
struct InterpRange {
    bool on = false;
    std::uint32_t lo = 0, hi = 0;
};
InterpRange g_forced;

}

#if defined(PS2_NO_EE_INTERPRETER)
void read_dispatch_switches() {}
bool interp_forced_any() { return false; }
bool interp_forced(std::uint32_t) { return false; }
#else
void read_dispatch_switches() {
#ifndef __EMSCRIPTEN__
    InterpRange r;
    if (const char *s = std::getenv("PS2_INTERP_RANGE"); s && *s) {
        if (std::string(s) == "all") r = {true, 0, 0xFFFFFFFFu};
        else if (std::sscanf(s, "%x,%x", &r.lo, &r.hi) == 2) r.on = true;
    }
    if (r.on && !(g_forced.on && g_forced.lo == r.lo && g_forced.hi == r.hi))
        std::fprintf(stderr, "[interp] code entered in 0x%08X..0x%08X runs in the interpreter\n", r.lo, r.hi);
    g_forced = r;
#endif
}

bool interp_forced_any() { return g_forced.on; }
bool interp_forced(std::uint32_t pc) { return g_forced.on && pc - g_forced.lo < g_forced.hi - g_forced.lo; }
#endif

std::uint32_t modules_epoch() { return g_epoch; }

bool code_translated(std::uint32_t pc) { return !interp_forced(pc) && has_code(pc); }

bool same_image(std::uint32_t from, std::uint32_t target) {
    const std::uint32_t end = g_origin + static_cast<std::uint32_t>(g_index.size()) * g_unit_size;
    const bool a = from - g_origin < end - g_origin, b = target - g_origin < end - g_origin;
    if (a || b) return a && b;
    return (from > target ? from - target : target - from) < 0x400000u;
}

void call_quiet(Cpu &c, std::uint32_t target, std::uint32_t depth) {
    if (depth >= kMaxDepth) {
        c.pc = target;
        return;
    }
    if (!interp_forced(target) && !(target & kUnwind)) {
        const UnitInfo *u = unit_for(target);
        if (const std::uint16_t id = u ? u->entries[(target - u->base) >> 2] : 0) [[clang::musttail]] return u->function(c, id, depth);
        if (const Instance *m = instance_for(target, true)) {
            const UnitInfo *mu = nullptr;
            const std::uint16_t entry = module_entry(*m, target, mu);
            c.base = m->base;
            [[clang::musttail]] return mu->function(c, entry, depth);
        }
        // nothing translated: the dispatcher's own miss path
        c.pc = target;
        [[clang::musttail]] return dispatch(c, 0u, depth);
    }
#if defined(PS2_NO_EE_INTERPRETER)
    c.pc = target;
    [[clang::musttail]] return dispatch(c, 0u, depth);
#else
    [[clang::musttail]] return interpret_from(c, target, depth);
#endif
}

void dispatch(Cpu &c, std::uint32_t, std::uint32_t depth) {
    const std::uint32_t pc = c.pc;
    if (pc & kUnwind) return;
    if (pc == kHandlerReturn || pc == kIdle) return;
#if !defined(PS2_NO_EE_INTERPRETER)
    if (g_forced.on && interp_forced(pc)) [[clang::musttail]] return interpret(c, 0u, depth);
#endif
    const UnitInfo *u = unit_for(pc);
    const std::uint32_t id = u ? unit_entry(u->entries, u->size >> 7, (pc - u->base) >> 2) : 0;
    if (!id) {
        static const bool full = std::getenv("PS2_WINDOW_FULL") != nullptr;
        Hit &h = g_hits[(pc >> 2) & (kHits - 1)];
        if (h.pc == pc) {
            const ModuleInfo &m = *h.module;
            bool ok = true;
            if (m.check_count) ok = spot(m, h.base);
            if (ok && h.group)
                for (std::uint32_t k = 0; k < h.group[1]; ++k)
                    if (ld32(h.base + h.group[2 + 2 * k]) != h.group[3 + 2 * k]) ok = false;
            if (ok) {
                c.base = h.base;
                h.unit->function(c, h.entry, depth);
                return;
            }
            drop_hits();
        }
#if defined(PS2WII_STATIC_ONLY)
        for (;;) {
#else
        for (bool translated = false;; translated = true) {
#endif
            if (const Instance *m = instance_for(pc, true)) {
                const std::uint32_t base = m->base;
                const UnitInfo *mu = nullptr;
                const std::uint16_t entry = module_entry(*m, pc, mu);
                if (m->module->fixed_base && !full) {
                    Hit &keep = g_hits[(pc >> 2) & (kHits - 1)];
                    keep.pc = pc;
                    keep.base = base;
                    keep.module = m->module;
                    keep.unit = mu;
                    keep.entry = entry;
                    keep.group = nullptr;
                    if (m->soft)
                        if (const auto at = m->soft->groups.find(pc - base); at != m->soft->groups.end()) keep.group = at->second;
                }
                c.base = base;
                // A tail call, as for the program's own units below: translated code comes here for every jump its unit does not serve, and
                // a plain call would keep this frame (224 bytes) until the game's function returns. A loop that jumps between a code window and
                // other code then grows the stack by that much a round and overflowed even the emulation thread's 64 MB (issue #114,
                // Medal of Honor: Vanguard's loader window; tests/dispatch_stack.cpp). module_entry() takes mu by reference, so the compiler
                // did not make this a tail call by itself.
                [[clang::musttail]] return mu->function(c, entry, depth);
            }
#if defined(PS2WII_STATIC_ONLY)
            break;
#else
            // Code the build does not have: translate it now, while the game waits, and look again (ee_live.cpp, docs/ee-live.md).
            if (translated || !ee::live::translate_missing(pc)) break;
#endif
        }
#if defined(PS2WII_STATIC_ONLY) && !defined(PS2_NO_EE_INTERPRETER)
        // Wii builds have no run-time host compiler. Preserve unknown overlays and generated code by executing them in the EE interpreter.
        [[clang::musttail]] return interpret_from(c, pc, depth);
#else
#if !defined(__wii__)
        record_miss(pc);
#endif
        char reason[64];
        const auto ra = static_cast<std::uint32_t>(c.r[31].w[0]);
        std::snprintf(reason, sizeof reason, "missing code at 0x%08X (ra 0x%08X)", pc, ra);
        std::fprintf(stderr, "[ee] no translated code at 0x%08X (ra 0x%08X)\n", pc, ra);
        for (int i = 1; i < 32; i += 4)
            std::fprintf(stderr, "[ee]   r%-2d %08X %08X %08X %08X\n", i, c.r[i].w[0], c.r[i + 1].w[0], c.r[i + 2].w[0], i + 3 < 32 ? c.r[i + 3].w[0] : 0u);
        halt(reason);
        c.pc = pc | kUnwind;
        return;
#endif
    }
    // A tail call in every build (an optimised one made it one by itself, a debug build would not)
#if defined(PS2WII_WII) && defined(PS2WII_BOOT_DIAGNOSTICS)
    static bool first_static_dispatch = true;
    if (first_static_dispatch) {
        first_static_dispatch = false;
        char stage[64];
        std::snprintf(stage, sizeof stage, "ee_static_dispatch_pc_%08X_id_%04X", pc, id);
        ps2wii_trace_sync(stage);
    }
#endif
    [[clang::musttail]] return u->function(c, id, depth);
}

void call(Cpu &c, std::uint32_t target, std::uint32_t depth) {
    c.pc = target;
    if (depth >= kMaxDepth) return;
    [[clang::musttail]] return dispatch(c, 0, depth);
}

void bad_entry(Cpu &c, std::uint32_t unit_base) {
    std::fprintf(stderr, "[ee] bad entry into unit 0x%08X for pc 0x%08X\n", unit_base, c.pc);
    halt("bad entry");
    c.pc |= kUnwind;
}

void stop(Cpu &c, std::uint32_t pc, const char *what) {
    std::fprintf(stderr, "[ee] stopped at 0x%08X: %s\n", pc, what);
    halt(what);
    c.pc = pc | kUnwind;
}

void count_call(std::uint32_t target) {
    static std::unordered_map<std::uint32_t, std::uint64_t> counts;
    static const struct AtExit {
        ~AtExit() {
            std::vector<std::pair<std::uint64_t, std::uint32_t>> rows;
            std::uint64_t all = 0;
            for (const auto &[pc, n] : counts) {
                rows.push_back({n, pc});
                all += n;
            }
            std::sort(rows.rbegin(), rows.rend());
            std::fprintf(stderr, "[calls] %llu calls of %zu functions\n", static_cast<unsigned long long>(all), rows.size());
            for (std::size_t i = 0; i < rows.size() && i < 60; ++i) std::fprintf(stderr, "[calls] %08X %llu\n", rows[i].second, static_cast<unsigned long long>(rows[i].first));
            // PS2_CALL_COUNTS=<file>: all of them, the most called first, as eerecomp --hot-entries reads them
            if (const char *path = std::getenv("PS2_CALL_COUNTS")) {
                if (std::FILE *f = std::fopen(path, "w")) {
                    for (const auto &[n, pc] : rows) std::fprintf(f, "%08X %llu\n", pc, static_cast<unsigned long long>(n));
                    std::fclose(f);
                }
            }
        }
    } at_exit;
    ++counts[target];
}

void probe(Cpu &c, std::uint32_t pc) {
    std::fprintf(stderr, "[probe] 0x%08X a0 %08X a1 %08X a2 %08X a3 %08X ra %08X v0 %08X\n", pc, c.r[4].w[0], c.r[5].w[0], c.r[6].w[0],
                 c.r[7].w[0], c.r[31].w[0], c.r[2].w[0]);
}

void breakpoint(Cpu &c, std::uint32_t pc) {
    std::fprintf(stderr, "[ee] break at 0x%08X (ra 0x%08X)\n", pc, c.r[31].w[0]);
}

void trap(Cpu &c, std::uint32_t pc) {
    std::fprintf(stderr, "[ee] trap at 0x%08X (ra 0x%08X)\n", pc, c.r[31].w[0]);
}

}
