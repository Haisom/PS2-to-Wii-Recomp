#include "ps2/spans.hpp"
#include "vif.hpp"

#include "dmac.hpp"
#include "gs/gif.hpp"
#include "gs/gs.hpp"
#include "gs/queue.hpp"
#include "hw.hpp"
#include "vu_micro.hpp"

#include "ps2/memory.hpp"
#include "ps2/state.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#if defined(__SSE4_1__)
#include <immintrin.h>
#endif

namespace ps2::vif {

namespace {

struct Unit {
    std::uint32_t stat = 0, err = 0, mark = 0, cycle = 0, mode = 0, num = 0, mask = 0, code = 0;
    std::uint32_t itops = 0, base = 0, ofst = 0, tops = 0, itop = 0, top = 0, vu_addr = 0;
    std::uint32_t row[4] = {}, col[4] = {};
    bool dbf = false, stalled = false, vu_pending = false;
    std::vector<std::uint32_t> pending;
};

constexpr std::uint32_t kStatMrk = 0x40u, kStatVis = 0x400u, kStatInt = 0x800u;
// What the DMA can push into a stalled unit: 4 quadwords on VIF0, 8 on VIF1.
constexpr std::uint32_t kFifoWords[2] = {16u, 32u};

Unit g_units[2];
Unit g_vu_side;
// How many programs VIF1 started on VU1, and how many of those it held back until the UNPACKs behind the MSCAL were done (run_vu).
// Only the thread that really runs VU1 counts; the emulation thread's shadow copy does not.
// (the machine's word: a 64-bit atomic on a 32-bit host is a locked library call, twice for every program started)
std::atomic<std::size_t> g_vu_starts{0}, g_vu_held{0};  // one writer (the thread that runs VU1), read at the end of a run and in a report
void count_up(std::atomic<std::size_t> &n) { n.store(n.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); }
// PS2_VIF_DEFER=0 starts every program at its MSCAL, as before the deferral (public pull request 64) was added: a way to tell whether
// a game's trouble comes from it.
bool defer_enabled() {
    static const bool on = [] {
        const char *e = std::getenv("PS2_VIF_DEFER");
        return !(e && e[0] == '0');
    }();
    return on;
}
std::uint64_t g_commands[2][128];
std::uint8_t g_dry_run[16384];

// (PS2_NO_VU_THREAD: a build that never starts the vector unit's own thread, the Wii: the role is thread-local there,
// a library call for every look at it, and it is looked at for every command and every block of DMA data.)
inline bool on_vu_thread() { return gs::queue::on_vu(); }
inline bool vu_thread_runs() { return gs::queue::vu_runs(); }
bool shadow(int unit) { return unit == 1 && vu_thread_runs() && !on_vu_thread(); }
Unit &state(int unit) { return unit == 1 && on_vu_thread() ? g_vu_side : g_units[unit]; }

// The last 8 commands a unit decoded, for the log when a unit loses its place in the stream (a float or a vertex read as a command).
// Three slots: VIF0, VIF1 and VIF1's copy on the VU thread. Not part of the save state. Per command the cost is three stores.
struct Seen {
    std::uint32_t cmd = 0, words = 0;
    std::uint64_t at = 0;  // the command's place in the stream, counted in words from the last reset
};
struct History {
    Seen last[8];
    std::uint32_t head = 0;
    std::uint64_t received = 0, unknown = 0;
};
History g_hist[3];
constexpr const char *kLabel[3] = {"vif0", "vif1", "vif1/vu"};

int hist_index(int unit) { return unit == 1 && on_vu_thread() ? 2 : unit; }

const char *command_name(std::uint32_t cmd) {
    const std::uint32_t op = (cmd >> 24) & 0x7Fu;
    switch (op) {
    case 0x00: return "NOP";
    case 0x01: return "STCYCL";
    case 0x02: return "OFFSET";
    case 0x03: return "BASE";
    case 0x04: return "ITOP";
    case 0x05: return "STMOD";
    case 0x06: return "MSKPATH3";
    case 0x07: return "MARK";
    case 0x10: return "FLUSHE";
    case 0x11: return "FLUSH";
    case 0x13: return "FLUSHA";
    case 0x14: return "MSCAL";
    case 0x15: return "MSCALF";
    case 0x17: return "MSCNT";
    case 0x20: return "STMASK";
    case 0x30: return "STROW";
    case 0x31: return "STCOL";
    case 0x4A: return "MPG";
    case 0x50: return "DIRECT";
    case 0x51: return "DIRECTHL";
    default: return (op & 0x60u) == 0x60u ? "UNPACK" : "unknown";
    }
}

// The first unknown command of a unit prints the commands before it and the DMA channel's registers, a few more print short,
// then only a count: a unit that lost its place reads every following word as a command, thousands of lines.
void note_unknown(int unit, std::uint32_t cmd) {
    const int idx = hist_index(unit);
    History &h = g_hist[idx];
    const char *who = kLabel[idx];
    const std::uint64_t n = ++h.unknown;
    const Seen &now = h.last[(h.head - 1) & 7u];
    if (n == 1) {
        float as_float;
        std::memcpy(&as_float, &cmd, 4);
        std::fprintf(stderr, "[%s] lost the stream at word %llu: 0x%08X is not a command (as a float: %g). The commands before it, oldest first:\n",
                     who, static_cast<unsigned long long>(now.at), cmd, static_cast<double>(as_float));
        const std::uint32_t before = std::min<std::uint32_t>(h.head - 1, 7u);
        for (std::uint32_t i = before; i >= 1; --i) {
            const Seen &s = h.last[(h.head - 1 - i) & 7u];
            std::fprintf(stderr, "[%s]   word %llu: 0x%08X %s, %u data words\n", who, static_cast<unsigned long long>(s.at), s.cmd, command_name(s.cmd), s.words);
        }
        if (!before) std::fprintf(stderr, "[%s]   (none: it is the first command since the reset)\n", who);
        if (idx < 2) {
            const std::uint32_t base = idx ? 0x10009000u : 0x10008000u;
            const std::uint32_t chcr = dmac::read(base);
            std::fprintf(stderr, "[%s]   DMA channel %d now: CHCR 0x%08X (last tag id %u) MADR 0x%08X QWC %u TADR 0x%08X; the data may also have come through the direct FIFO port\n",
                         who, idx, chcr, (chcr >> 28) & 7u, dmac::read(base + 0x10), dmac::read(base + 0x20), dmac::read(base + 0x30));
        }
    } else if (n <= 5) {
        std::fprintf(stderr, "[%s] unknown command 0x%08X at word %llu\n", who, cmd, static_cast<unsigned long long>(now.at));
        if (n == 5) std::fprintf(stderr, "[%s] more unknown commands are counted, not printed\n", who);
    } else if (n == 100 || n == 10000 || n == 1000000 || n == 100000000) {
        std::fprintf(stderr, "[%s] %llu unknown commands so far\n", who, static_cast<unsigned long long>(n));
    }
}

std::uint8_t *vu_data(int unit) { return unit ? g_vu1_mem : g_vu0_mem; }
std::uint32_t vu_qwords(int unit) { return unit ? 1024u : 256u; }

std::uint32_t element_bits(std::uint32_t vl) {
    switch (vl) {
    case 0: return 32;
    case 1: return 16;
    case 2: return 8;
    default: return 16;
    }
}

// A write length of 0 acts like 256: the whole UNPACK is one write cycle, a fill write after the first CL.
std::uint32_t write_length(const Unit &u) {
    const std::uint32_t wl = (u.cycle >> 8) & 0xFFu;
    return wl ? wl : 256u;
}

// CYCLE = 0 (the state after power-on, before any STCYCL, or an explicit STCYCL 0) acts like CL = WL: a normal write, every output
// takes its own data and nothing is skipped. FIFA Street 2 sends an UNPACK there with its data behind it (Ridge Racer V's log shows
// CL 0 but not WL), and the stream stays in step on the console. A cycle length of 0 with a write length above 0 is not that: Tekken 5 sends STCYCL 0x0500, a
// STMASK and then several UNPACK headers back to back with no data, so that stays a filling write that takes none. What the console does
// at CL 0 is not measured (dma/vif/stcycl shows only where the quadwords land, and no test unpacks with CL 0); see docs/vif-cycle.md.
std::uint32_t cycle_length(const Unit &u, std::uint32_t wl) {
    const std::uint32_t cl = u.cycle & 0xFFu;
    return cl == 0 && (u.cycle & 0xFF00u) == 0 ? wl : cl;
}

std::uint32_t unpack_words(std::uint32_t cmd, const Unit &u, std::uint32_t num) {
    const std::uint32_t vn = (cmd >> 26) & 3u, vl = (cmd >> 24) & 3u;
    const std::uint32_t wl = write_length(u), cl = cycle_length(u, wl);
    std::uint32_t data = num;
    if (wl > cl) data = cl == 0 ? 0u : (num / wl) * cl + std::min(num % wl, cl);  // (CL 0: a fill that takes no data, and no division for it)
    const std::uint32_t bits = (vn == 3 && vl == 3) ? 16u : (vn + 1) * element_bits(vl);
    return (data * bits + 31) / 32;
}

// What run() works out once per call instead of once per command: which copy of the unit it is (the vector thread keeps its own,
// g_vu_side) and whether it is the emulation thread only following VIF1 (shadow). Each of the two asks a function in another file.
struct Ctx {
    Unit &u;
    bool vu_thread;
    bool dry;
};

#if defined(PS2_SPANS)
// What a program of VU1 is counted by (spans.hpp, KeySpan): its address; for one started at 0 that names the code it
// goes on to in its memory (Tekken 5's kernel: quadword 49), the low bits are a sum of that code.
std::uint32_t vu1_key(std::uint32_t address) {
    if (address != 0) return address << 16;
    const std::uint32_t at = (g_vu1_mem[49 * 16] | g_vu1_mem[49 * 16 + 1] << 8) * 8u;
    std::uint32_t sum = 0x811C9DC5u;
    for (std::uint32_t k = 0; k < 0x180u; ++k) sum = (sum ^ g_vu1_code[(at + k) & 16383u]) * 0x01000193u;
    return (sum & 0xFFFFu) | 0x10000u;
}
#else
inline std::uint32_t vu1_key(std::uint32_t) { return 0; }
#endif

void (*g_before_program)() = nullptr;
void (*g_program_loading)(std::uint32_t, const std::uint32_t *, std::uint32_t) = nullptr;

// The last quadwords of a DIRECT's data when they are not in the word stream (transfer_trip): a depth download's bytes still in main
// memory on the emulation thread, their ticket on the vector thread (gs.cpp).
struct Tail {
    const std::uint8_t *bytes = nullptr;
    const gs::TripTicket *ticket = nullptr;
    std::uint32_t qwc = 0;
};

void flush_vu(int unit) {
    if (unit != 1) return;
    Unit &u = state(1);
    if (!u.vu_pending) return;
    u.vu_pending = false;
    if (shadow(1) || frame_not_drawn()) return;
    if (g_before_program) g_before_program();
    vu::set_tops(u.top, u.itop);
    const spans::KeySpan by(vu1_key(u.vu_addr));
    const spans::Span span(u.vu_addr >= 0x200u || u.vu_addr == 0 ? spans::kVu1 : spans::kVu1Low);
    vu::run(1, u.vu_addr);
}

void run_vu(int unit, std::uint32_t address, const Ctx &c) {
    Unit &u = c.u;
    // PS2_SKIP_VU1=1: no program of VU1 is run (nothing it draws appears): what a frame costs without them, for measuring
    static const bool skip_vu1 = std::getenv("PS2_SKIP_VU1") != nullptr;
    if (unit == 1 && skip_vu1) return;
    if (unit == 1) {
        flush_vu(1);
        u.top = u.tops;
        u.itop = u.itops;
        u.dbf = !u.dbf;
        u.tops = u.base + (u.dbf ? u.ofst : 0);
        // (a frame that is not drawn, Options::draw_every: VIF1 does all it does, the unpacks, the program uploads and
        // the double buffer's turn, but the programs, whose work is the frame's picture, are not run)
        if (frame_not_drawn()) return;
        if (!c.dry) count_up(g_vu_starts);
        if (u.ofst != 0 && defer_enabled()) {
            if (!c.dry) count_up(g_vu_held);
            u.vu_pending = true;
            u.vu_addr = address;
            return;
        }
        if (c.dry) return;
        if (g_before_program) g_before_program();
        vu::set_tops(u.top, u.itop);
    } else {
        u.itop = u.itops;  // VU0 reads it from here (vif::itop); VU1's TOP and ITOP are not VU0's to change
    }
    const spans::Span span(unit == 1 ? spans::kVu1 : spans::kDmaOther);
    vu::run(unit, address);
}

#if defined(__SSE4_1__)
// One element of an UNPACK as the four words it becomes in the vector unit's memory: sign or zero extended, a one-component element
// repeated, a two-component element as x y x y, a three-component one with w = 0. Reads exactly the bytes of the element (the last
// element of a command may end the data), so it never looks past them.
template <std::uint32_t Bits, std::uint32_t Components, bool Usn>
__attribute__((always_inline)) inline __m128i unpack_element(const std::uint8_t *p) {
    if constexpr (Bits == 32) {
        if constexpr (Components == 4) {
            return _mm_loadu_si128(reinterpret_cast<const __m128i *>(p));
        } else if constexpr (Components == 3) {
            std::uint32_t c;
            std::memcpy(&c, p + 8, 4);
            return _mm_insert_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(p)), static_cast<int>(c), 2);
        } else if constexpr (Components == 2) {
            return _mm_shuffle_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(p)), 0x44);
        } else {
            std::uint32_t a;
            std::memcpy(&a, p, 4);
            return _mm_set1_epi32(static_cast<int>(a));
        }
    } else if constexpr (Bits == 16) {
        if constexpr (Components == 1) {
            std::uint16_t h;
            std::memcpy(&h, p, 2);
            return _mm_set1_epi32(Usn ? static_cast<int>(h) : static_cast<int>(static_cast<std::int16_t>(h)));
        } else {
            __m128i x;
            if constexpr (Components == 4) {
                x = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(p));
            } else {
                std::uint32_t a;
                std::memcpy(&a, p, 4);
                x = _mm_cvtsi32_si128(static_cast<int>(a));
                if constexpr (Components == 3) {
                    std::uint16_t c;
                    std::memcpy(&c, p + 4, 2);
                    x = _mm_insert_epi16(x, c, 2);
                }
            }
            const __m128i wide = Usn ? _mm_cvtepu16_epi32(x) : _mm_cvtepi16_epi32(x);
            if constexpr (Components == 2) return _mm_shuffle_epi32(wide, 0x44);
            else return wide;
        }
    } else {
        if constexpr (Components == 1) {
            return _mm_set1_epi32(Usn ? static_cast<int>(p[0]) : static_cast<int>(static_cast<std::int8_t>(p[0])));
        } else {
            std::uint32_t a;
            if constexpr (Components == 4) {
                std::memcpy(&a, p, 4);
            } else if constexpr (Components == 3) {
                std::uint16_t h;
                std::memcpy(&h, p, 2);
                a = h | (static_cast<std::uint32_t>(p[2]) << 16);
            } else {
                std::uint16_t h;
                std::memcpy(&h, p, 2);
                a = h;
            }
            const __m128i x = _mm_cvtsi32_si128(static_cast<int>(a));
            const __m128i wide = Usn ? _mm_cvtepu8_epi32(x) : _mm_cvtepi8_epi32(x);
            if constexpr (Components == 2) return _mm_shuffle_epi32(wide, 0x44);
            else return wide;
        }
    }
}

// STMOD applied to one unpacked element when no lane is masked: mode 1 adds the row registers, mode 2 adds them and keeps the sum
// as the new row, mode 3 keeps the element as the new row (the generic loop below does the same lane by lane).
template <std::uint32_t Mode>
__attribute__((always_inline)) inline __m128i apply_mode(__m128i v, __m128i &row) {
    if constexpr (Mode == 1) {
        return _mm_add_epi32(v, row);
    } else if constexpr (Mode == 2) {
        row = _mm_add_epi32(v, row);
        return row;
    } else {
        if constexpr (Mode == 3) row = v;
        return v;
    }
}

template <std::uint32_t Bits, std::uint32_t Components, bool Usn, std::uint32_t Mode>
void unpack_fast(std::uint8_t *mem, std::uint32_t mask, std::uint32_t addr, std::uint32_t wl, std::uint32_t skip, const std::uint8_t *bytes, std::uint32_t num, std::uint32_t *row_regs) {
    constexpr std::size_t stride = static_cast<std::size_t>(Components) * Bits / 8;
    __m128i row = Mode ? _mm_loadu_si128(reinterpret_cast<const __m128i *>(row_regs)) : _mm_setzero_si128();
    if (skip == 0) {
        for (std::uint32_t n = 0; n < num; ++n)
            _mm_storeu_si128(reinterpret_cast<__m128i *>(mem + static_cast<std::size_t>((addr + n) & mask) * 16), apply_mode<Mode>(unpack_element<Bits, Components, Usn>(bytes + n * stride), row));
    } else {
        std::uint32_t cycle = 0;
        for (std::uint32_t n = 0; n < num; ++n) {
            _mm_storeu_si128(reinterpret_cast<__m128i *>(mem + static_cast<std::size_t>(addr & mask) * 16), apply_mode<Mode>(unpack_element<Bits, Components, Usn>(bytes + n * stride), row));
            ++addr;
            if (++cycle >= wl) {
                addr += skip;
                cycle = 0;
            }
        }
    }
    if constexpr (Mode >= 2) _mm_storeu_si128(reinterpret_cast<__m128i *>(row_regs), row);
}
#else
// (Each field in a variable of its own, not an array walked by a loop: without unrolling, GCC for PowerPC keeps the
// array on the stack and copies it in and out for every element.)
template <std::uint32_t Bits, bool Usn>
[[gnu::always_inline]] inline std::uint32_t unpack_field(const std::uint8_t *at) {
    if constexpr (Bits == 32) {
        return load<std::uint32_t>(at);
    } else if constexpr (Bits == 16) {
        const std::uint16_t h = load<std::uint16_t>(at);
        return Usn ? h : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(h)));
    } else {
        return Usn ? *at : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(*at)));
    }
}

template <std::uint32_t Bits, std::uint32_t Components, bool Usn, std::uint32_t Mode>
void unpack_fast(std::uint8_t *mem, std::uint32_t mask, std::uint32_t addr, std::uint32_t wl, std::uint32_t skip, const std::uint8_t *bytes, std::uint32_t num, std::uint32_t *row) {
    constexpr std::uint32_t size = Bits / 8;
    [[maybe_unused]] std::uint32_t r0 = row[0], r1 = row[1], r2 = row[2], r3 = row[3];
    std::uint32_t cycle = 0;
    // A write length of 1 that stays inside the memory, which is nearly every command: the quadwords lie a fixed step
    // apart, so nothing is counted or wrapped for each.
    const bool straight = wl == 1 && addr <= mask && (num - 1) * (1 + skip) <= mask - addr;
    std::uint8_t *place = mem + (addr & mask) * 16;
    const std::uint32_t step = (1 + skip) * 16;
    // (the straight run takes four elements a turn where it can: a translator of this code, Dolphin's, ends a block
    // at every turn of a loop and writes back and reads again what the loop holds in registers)
    const auto element = [&](const std::uint8_t *at, std::uint32_t &x, std::uint32_t &y, std::uint32_t &z, std::uint32_t &w) __attribute__((always_inline)) {
        x = unpack_field<Bits, Usn>(at);
        if constexpr (Components == 1) {
            y = z = w = x;
        } else if constexpr (Components == 2) {
            y = unpack_field<Bits, Usn>(at + size);
            z = x;
            w = y;
        } else if constexpr (Components == 3) {
            y = unpack_field<Bits, Usn>(at + size);
            z = unpack_field<Bits, Usn>(at + size * 2);
            w = 0;
        } else {
            y = unpack_field<Bits, Usn>(at + size);
            z = unpack_field<Bits, Usn>(at + size * 2);
            w = unpack_field<Bits, Usn>(at + size * 3);
        }
    };
    if constexpr (Mode == 0) {
        if (straight) {
            std::uint32_t left = num;
#pragma GCC unroll 4
            for (; left; --left, bytes += size * Components, place += step) {
                std::uint32_t x, y, z, w;
                element(bytes, x, y, z, w);
                vu_st32(place, x);
                vu_st32(place + 4, y);
                vu_st32(place + 8, z);
                vu_st32(place + 12, w);
            }
            return;
        }
    }
    for (std::uint32_t n = 0; n < num; ++n, bytes += size * Components) {
        std::uint32_t x = unpack_field<Bits, Usn>(bytes), y, z, w;
        if constexpr (Components == 1) {
            y = z = w = x;
        } else if constexpr (Components == 2) {
            y = unpack_field<Bits, Usn>(bytes + size);
            z = x;
            w = y;
        } else if constexpr (Components == 3) {
            y = unpack_field<Bits, Usn>(bytes + size);
            z = unpack_field<Bits, Usn>(bytes + size * 2);
            w = 0;
        } else {
            y = unpack_field<Bits, Usn>(bytes + size);
            z = unpack_field<Bits, Usn>(bytes + size * 2);
            w = unpack_field<Bits, Usn>(bytes + size * 3);
        }
        if constexpr (Mode == 1) {
            x += r0; y += r1; z += r2; w += r3;
        } else if constexpr (Mode == 2) {
            x += r0; y += r1; z += r2; w += r3;
            r0 = x; r1 = y; r2 = z; r3 = w;
        } else if constexpr (Mode == 3) {
            r0 = x; r1 = y; r2 = z; r3 = w;
        }
        if (straight) {
            vu_st32(place, x);
            vu_st32(place + 4, y);
            vu_st32(place + 8, z);
            vu_st32(place + 12, w);
            place += step;
            continue;
        }
        std::uint8_t *const q = mem + (addr & mask) * 16;
        vu_st32(q, x);
        vu_st32(q + 4, y);
        vu_st32(q + 8, z);
        vu_st32(q + 12, w);
        ++addr;
        if (++cycle >= wl) {
            addr += skip;
            cycle = 0;
        }
    }
    if constexpr (Mode >= 2) {
        row[0] = r0; row[1] = r1; row[2] = r2; row[3] = r3;
    }
}

#endif

using FastUnpack = void (*)(std::uint8_t *, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, const std::uint8_t *, std::uint32_t, std::uint32_t *);

template <std::uint32_t Bits, std::uint32_t Mode>
constexpr FastUnpack fast_pair(std::uint32_t components, bool usn) {
    switch (components) {
    case 1: return usn ? unpack_fast<Bits, 1, true, Mode> : unpack_fast<Bits, 1, false, Mode>;
    case 2: return usn ? unpack_fast<Bits, 2, true, Mode> : unpack_fast<Bits, 2, false, Mode>;
    case 3: return usn ? unpack_fast<Bits, 3, true, Mode> : unpack_fast<Bits, 3, false, Mode>;
    default: return usn ? unpack_fast<Bits, 4, true, Mode> : unpack_fast<Bits, 4, false, Mode>;
    }
}

// [STMOD][VL][VN][USN]; VL 3 (V4-5) is not a fast form, its row repeats the 16-bit one only to fill the table.
template <std::uint32_t Mode>
constexpr FastUnpack kFastMode[4][4][2] = {
    {{fast_pair<32, Mode>(1, false), fast_pair<32, Mode>(1, true)}, {fast_pair<32, Mode>(2, false), fast_pair<32, Mode>(2, true)}, {fast_pair<32, Mode>(3, false), fast_pair<32, Mode>(3, true)}, {fast_pair<32, Mode>(4, false), fast_pair<32, Mode>(4, true)}},
    {{fast_pair<16, Mode>(1, false), fast_pair<16, Mode>(1, true)}, {fast_pair<16, Mode>(2, false), fast_pair<16, Mode>(2, true)}, {fast_pair<16, Mode>(3, false), fast_pair<16, Mode>(3, true)}, {fast_pair<16, Mode>(4, false), fast_pair<16, Mode>(4, true)}},
    {{fast_pair<8, Mode>(1, false), fast_pair<8, Mode>(1, true)}, {fast_pair<8, Mode>(2, false), fast_pair<8, Mode>(2, true)}, {fast_pair<8, Mode>(3, false), fast_pair<8, Mode>(3, true)}, {fast_pair<8, Mode>(4, false), fast_pair<8, Mode>(4, true)}},
    {{fast_pair<16, Mode>(1, false), fast_pair<16, Mode>(1, true)}, {fast_pair<16, Mode>(2, false), fast_pair<16, Mode>(2, true)}, {fast_pair<16, Mode>(3, false), fast_pair<16, Mode>(3, true)}, {fast_pair<16, Mode>(4, false), fast_pair<16, Mode>(4, true)}},
};

constexpr const FastUnpack (*kFastUnpack[4])[4][2] = {kFastMode<0>, kFastMode<1>, kFastMode<2>, kFastMode<3>};

// (environment switches, read when first asked)
inline bool keep_unpacks() {
    static const bool on = std::getenv("PS2_DRAW_EVERY_UNPACKS") != nullptr;
    return on;
}
inline bool unpack_stats() {
    static const bool on = std::getenv("PS2_VIF_STATS") != nullptr;
    return on;
}

void unpack(int unit, std::uint32_t cmd, const std::uint32_t *data, const Ctx &c) {
    Unit &u = c.u;
    // (in a frame that is not drawn, Options::draw_every, nothing reads what an UNPACK of VIF1 brings: the programs are not
    // run. PS2_DRAW_EVERY_UNPACKS=1 has them written all the same, for a game that unpacks something once and uses it in
    // later frames.)
    const bool dry = c.dry || (unit == 1 && !keep_unpacks() && frame_not_drawn());
    if (dry && u.mode < 2) {
        u.num = 0;
        return;
    }
    const std::uint32_t vn = (cmd >> 26) & 3u, vl = (cmd >> 24) & 3u;
    const bool masked = (cmd >> 28) & 1u;
    const bool usn = (cmd >> 14) & 1u;
    std::uint32_t num = (cmd >> 16) & 0xFFu;
    if (!num) num = 256;
    std::uint32_t addr = cmd & 0x3FFu;
    if (unit == 1 && ((cmd >> 15) & 1u)) addr += u.tops;
    const std::uint32_t wl = write_length(u), cl = cycle_length(u, wl);
    const std::uint32_t components = vn + 1;
    const std::uint32_t bits = element_bits(vl);
    std::size_t bit_pos = 0;
    auto read_element = [&]() -> std::uint32_t {
        const std::size_t word = bit_pos / 32, shift = bit_pos % 32;
        std::uint32_t raw = le(data[word]) >> shift;
        if (bits < 32) raw &= (1u << bits) - 1u;
        bit_pos += bits;
        if (bits == 16) return usn ? raw : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(raw)));
        if (bits == 8) return usn ? raw : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(raw)));
        return raw;
    };
    std::uint32_t cycle = 0;
    std::uint8_t *mem = dry ? g_dry_run : vu_data(unit);
    const std::uint32_t wrap = vu_qwords(unit);
    // PS2_VIF_STATS=1: the forms of UNPACK a game uses (format, mask, cycle, mode) and how many elements each brings
    if (unpack_stats() && !dry) [[unlikely]] {
        struct Row { std::uint64_t commands = 0, elements = 0; };
        static std::map<std::string, Row> rows;
        static const struct AtExit {
            ~AtExit() {
                for (const auto &[k, v] : rows) std::fprintf(stderr, "[vif-unpack] %s: %llu commands, %llu elements\n", k.c_str(), static_cast<unsigned long long>(v.commands), static_cast<unsigned long long>(v.elements));
            }
        } at_exit;
        char key[96];
        std::snprintf(key, sizeof key, "vu%d op %02X vn %u vl %u usn %d mask %08X cl %u wl %u mode %u", unit, (cmd >> 24) & 0x7Fu, vn, vl, usn ? 1 : 0, masked ? u.mask : 0u, cl, wl, u.mode);
        Row &row = rows[key];
        ++row.commands;
        row.elements += num;
    }
    if (!masked && !(wl > cl) && !(vn == 3 && vl == 3)) {
        kFastUnpack[u.mode][vl][vn][usn ? 1 : 0](mem, wrap - 1, addr, wl, cl - wl, reinterpret_cast<const std::uint8_t *>(data), num, u.row);
        u.num = 0;
        return;
    }
    if (u.mode == 0 && !(vn == 3 && vl == 3) && wl <= 16) {
        // A masked UNPACK, or one that fills (WL > CL), without an offset mode: what each of the four fields of a write gets (the
        // data, a ROW or COL register, nothing) depends only on the write's place in its cycle, so it is worked out once for
        // every place and the elements go through a short loop. (Tekken 5 sets one field of thousands of vertices a frame this
        // way; the general loop below took a seventh of the Wii's frame for it.) The plan depends on the command's form, the
        // mask and the cycle alone, and a game repeats a few forms thousands of times a frame: the last ones are kept.
        struct Plan {
            bool fill, active;
            std::uint8_t kind[4];    // per field: 0 nothing, 1 the ROW register, 2 the element's component `src`, 3 COL, 4 zero
            std::uint8_t src[4];
        };
        struct PlanSet {
            std::uint32_t form = ~0u, mask = 0, wl = 0, cl = 0;
            Plan plans[16];
        };
        static PlanSet all_sets[2][4];  // (the vector thread has its own)
        static std::uint32_t turns[2] = {};
        PlanSet *const sets = all_sets[c.vu_thread ? 1 : 0];
        const std::uint32_t form = cmd & 0x7F000000u;  // (the format and whether it is masked)
        PlanSet *set = nullptr;
        for (std::uint32_t k = 0; k < 4; ++k)
            if (sets[k].form == form && sets[k].mask == (masked ? u.mask : 0u) && sets[k].wl == wl && sets[k].cl == cl) {
                set = &sets[k];
                break;
            }
        if (!set) {
            set = &sets[turns[c.vu_thread ? 1 : 0]++ & 3u];
            set->form = form;
            set->mask = masked ? u.mask : 0u;
            set->wl = wl;
            set->cl = cl;
            for (std::uint32_t k = 0; k < wl; ++k) {
                Plan &p = set->plans[k];
                p = Plan{};
                p.fill = wl > cl && k >= cl;
                const std::uint32_t mrow = std::min<std::uint32_t>(k, 3u);
                for (std::uint32_t j = 0; j < 4; ++j) {
                    std::uint32_t m = masked ? (u.mask >> ((mrow * 4 + j) * 2)) & 3u : 0u;
                    if (p.fill && m == 0) m = 1;
                    if (m == 3) continue;
                    p.active = true;
                    if (m == 0 && !(components == 3 && j == 3)) {
                        p.kind[j] = 2;
                        p.src[j] = static_cast<std::uint8_t>(components == 1 ? 0 : components == 2 ? (j & 1u) : j);
                    } else {
                        p.kind[j] = m == 0 ? 4 : m == 1 ? 1 : 3;  // (a three-component element's fourth field is 0)
                    }
                }
            }
        }
        const Plan *plans = set->plans;
        const auto *bytes = reinterpret_cast<const std::uint8_t *>(data);
        const std::uint32_t size = bits / 8, step = size * components;
        const std::uint32_t skip = cl >= wl ? cl - wl : 0u;
        if (wl == 1 && size == 4) {
            // every write the same (a field of each vertex from the data, the others a register or left alone): what each
            // field gets is settled before the loop
            const Plan &p = plans[0];
            const auto constant = [&](std::uint32_t j) { return p.kind[j] == 1 ? u.row[j] : p.kind[j] == 3 ? u.col[0] : 0u; };
            const std::uint32_t k0 = p.kind[0], k1 = p.kind[1], k2 = p.kind[2], k3 = p.kind[3];
            const std::uint32_t s0 = p.src[0] * 4u, s1 = p.src[1] * 4u, s2 = p.src[2] * 4u, s3 = p.src[3] * 4u;
            const std::uint32_t c0 = constant(0), c1 = constant(1), c2 = constant(2), c3 = constant(3);
            const std::uint32_t advance = p.fill ? 0u : step;
            if (p.active && addr <= wrap - 1 && (num - 1) * (1u + skip) <= wrap - 1 - addr) {
                // inside the memory (nearly always): field by field down the command, each a load and a store a vertex
                const std::uint32_t kinds[4] = {k0, k1, k2, k3}, from[4] = {s0, s1, s2, s3}, fixed[4] = {c0, c1, c2, c3};
                const std::uint32_t apart = (1u + skip) * 16;
                for (std::uint32_t j = 0; j < 4; ++j) {
                    if (!kinds[j]) continue;
                    std::uint8_t *q = mem + addr * 16 + j * 4;
                    if (kinds[j] == 2) {
                        const std::uint8_t *at = bytes + from[j];
#pragma GCC unroll 4
                        for (std::uint32_t n = 0; n < num; ++n, at += advance, q += apart) vu_st32(q, load<std::uint32_t>(at));
                    } else {
                        const std::uint32_t value = fixed[j];
#pragma GCC unroll 4
                        for (std::uint32_t n = 0; n < num; ++n, q += apart) vu_st32(q, value);
                    }
                }
            } else if (p.active)
                for (std::uint32_t n = 0; n < num; ++n, bytes += advance, addr += 1u + skip) {
                    std::uint8_t *const q = mem + (addr & (wrap - 1)) * 16;
                    if (k0 == 2) vu_st32(q, load<std::uint32_t>(bytes + s0));
                    else if (k0) vu_st32(q, c0);
                    if (k1 == 2) vu_st32(q + 4, load<std::uint32_t>(bytes + s1));
                    else if (k1) vu_st32(q + 4, c1);
                    if (k2 == 2) vu_st32(q + 8, load<std::uint32_t>(bytes + s2));
                    else if (k2) vu_st32(q + 8, c2);
                    if (k3 == 2) vu_st32(q + 12, load<std::uint32_t>(bytes + s3));
                    else if (k3) vu_st32(q + 12, c3);
                }
            u.num = 0;
            return;
        }
        if (cl == 0) {
            // a write cycle that only fills (no data at all: Tekken 5 sets one field of every fifth quadword of a model
            // this way, four thousand commands a frame): the places of a cycle that write anything, each down the
            // whole command, with what its fields get settled before
            for (std::uint32_t row = 0; row < wl && row < num; ++row) {
                const Plan &p = plans[row];
                if (!p.active) continue;
                std::uint32_t value[4];
                for (std::uint32_t j = 0; j < 4; ++j) value[j] = p.kind[j] == 1 ? u.row[j] : p.kind[j] == 3 ? u.col[row < 3u ? row : 3u] : 0u;
                if (addr <= wrap - 1 && num - 1 <= wrap - 1 - addr) {
                    // (inside the memory: each field down the command)
                    for (std::uint32_t j = 0; j < 4; ++j) {
                        if (!p.kind[j]) continue;
                        std::uint8_t *q = mem + (addr + row) * 16 + j * 4;
                        const std::uint32_t v = value[j];
#pragma GCC unroll 4
                        for (std::uint32_t n = row; n < num; n += wl, q += wl * 16) vu_st32(q, v);
                    }
                    continue;
                }
                for (std::uint32_t n = row; n < num; n += wl) {
                    std::uint8_t *const q = mem + ((addr + n) & (wrap - 1)) * 16;
                    if (p.kind[0]) vu_st32(q, value[0]);
                    if (p.kind[1]) vu_st32(q + 4, value[1]);
                    if (p.kind[2]) vu_st32(q + 8, value[2]);
                    if (p.kind[3]) vu_st32(q + 12, value[3]);
                }
            }
            u.num = 0;
            return;
        }
        std::uint32_t at_cycle = 0;
        for (std::uint32_t n = 0; n < num; ++n) {
            const Plan &p = plans[at_cycle];
            if (p.active) {
                std::uint8_t *q = mem + (addr & (wrap - 1)) * 16;
                // (no switch: its table of jumps is an indirect branch for every field, which a translator of this
                // code looks up each time; Tekken 5 writes 120000 fields a frame here)
                for (std::uint32_t j = 0; j < 4; ++j) {
                    const std::uint32_t kind = p.kind[j];
                    if (kind == 0) continue;
                    std::uint32_t value = 0;
                    if (kind == 1) value = u.row[j];
                    else if (kind == 3) value = u.col[at_cycle < 3u ? at_cycle : 3u];
                    else if (kind == 2) {
                        const std::uint8_t *at = bytes + p.src[j] * size;
                        if (size == 4) value = load<std::uint32_t>(at);
                        else if (size == 2) value = usn ? load<std::uint16_t>(at) : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(load<std::uint16_t>(at))));
                        else value = usn ? *at : static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(*at)));
                    }
                    vu_st32(q + j * 4, value);
                }
            }
            if (!p.fill) bytes += step;
            ++addr;
            if (++at_cycle >= wl) {
                at_cycle = 0;
                addr += skip;
            }
        }
        u.num = 0;
        return;
    }
    for (std::uint32_t n = 0; n < num; ++n) {
        const bool fill = wl > cl && cycle >= cl;
        std::uint32_t value[4] = {0, 0, 0, 0};
        if (!fill) {
            if (vn == 3 && vl == 3) {
                const std::uint32_t c = read_element() & 0xFFFFu;
                value[0] = (c & 0x1Fu) << 3;
                value[1] = ((c >> 5) & 0x1Fu) << 3;
                value[2] = ((c >> 10) & 0x1Fu) << 3;
                value[3] = ((c >> 15) & 1u) << 7;
            } else {
                for (std::uint32_t j = 0; j < components; ++j) value[j] = read_element();
                if (components == 1) value[1] = value[2] = value[3] = value[0];
                else if (components == 2) { value[2] = value[0]; value[3] = value[1]; }
            }
        }
        std::uint8_t *q = mem + (addr % wrap) * 16;
        const std::uint32_t mrow = std::min<std::uint32_t>(cycle, 3u);
        for (std::uint32_t j = 0; j < 4; ++j) {
            std::uint32_t m = masked ? (u.mask >> ((mrow * 4 + j) * 2)) & 3u : 0u;
            if (fill && m == 0) m = 1;
            std::uint32_t out;
            if (m == 3) continue;
            if (m == 1) out = u.row[j];
            else if (m == 2) out = u.col[mrow];
            else if (u.mode == 1) out = value[j] + u.row[j];
            else if (u.mode == 2) { out = value[j] + u.row[j]; u.row[j] = out; }
            else if (u.mode == 3) { out = value[j]; u.row[j] = out; }
            else out = value[j];
            vu_st32(q + j * 4, out);
        }
        ++addr;
        ++cycle;
        if (cl >= wl) {
            if (cycle >= wl) {
                addr += cl - wl;
                cycle = 0;
            }
        } else if (cycle >= wl) {
            cycle = 0;
        }
    }
    u.num = 0;
}

std::uint32_t data_words(std::uint32_t cmd, const Unit &u) {
    const std::uint32_t op = (cmd >> 24) & 0x7Fu;
    const std::uint32_t num = (cmd >> 16) & 0xFFu;
    switch (op) {
    case 0x20: return 1;
    case 0x30: case 0x31: return 4;
    case 0x4A: return (num ? num : 256u) * 2u;
    case 0x50: case 0x51: return ((cmd & 0xFFFFu) ? (cmd & 0xFFFFu) : 0x10000u) * 4u;
    default:
        if ((op & 0x60u) == 0x60u) return unpack_words(cmd, u, num ? num : 256u);
        return 0;
    }
}

// An MPG's instructions into a unit's code memory (the words as the game's memory has them).
void load_code(std::uint8_t *code, std::uint32_t size, int unit, std::uint32_t address, const std::uint32_t *data, std::uint32_t count) {
    bool changed = false;
    std::uint32_t first = 0, last = 0;
    // (a game sends a model's program again for every model, a hundred times a frame of Tekken 5, mostly the one
    // that is there: the two words of an instruction are compared in place, not by a call a pair)
    typedef std::uint32_t __attribute__((__may_alias__)) Word;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t where = (address * 8u + i * 8u) & (size - 1);
        Word *const at = reinterpret_cast<Word *>(code + where);
        const std::uint32_t low = data[i * 2], high = data[i * 2 + 1];
        if (at[0] == low && at[1] == high) continue;
        at[0] = low;
        at[1] = high;
        if (!changed) first = last = where;
        first = std::min(first, where);
        last = std::max(last, where + 7);
        changed = true;
    }
    if (changed) vu::code_changed(unit, first, last);
}

void execute(int unit, std::uint32_t cmd, const std::uint32_t *data, const Ctx &c, const Tail *tail = nullptr) {
    Unit &u = c.u;
    const std::uint32_t op = (cmd >> 24) & 0x7Fu, imm = cmd & 0xFFFFu, num = (cmd >> 16) & 0xFFu;
    if (unit == 1 && u.vu_pending) {
        const bool skipping = (u.cycle & 0xFFu) > write_length(u);
        const bool keep = op == 0x00 || op == 0x01 ||
                          ((op == 0x05 || op == 0x20 || op == 0x30 || op == 0x31) && skipping) ||
                          ((op & 0x60u) == 0x60u && skipping && ((cmd >> 15) & 1u) && u.ofst != 0);
        if (!keep) flush_vu(1);
    }
    u.code = cmd;
#if !defined(PS2_VIF_LEAN)
    if (!c.vu_thread) ++g_commands[unit][op];
#endif
    // PS2_TRACE_VIF1=<frame>[,<count>]: every VIF1 command of <count> frames (default 1) from <frame> on, to stderr, with the unit's
    // write cycle, add-row mode, mask and row as they stand before it, and the first data words of an UNPACK.
    if (static const char *spec = std::getenv("PS2_TRACE_VIF1"); spec && unit == 1 && !c.dry) [[unlikely]] {
        static const std::uint64_t from = std::strtoull(spec, nullptr, 10);
        static const std::uint64_t count = std::strchr(spec, ',') ? std::strtoull(std::strchr(spec, ',') + 1, nullptr, 10) : 1;
        if (const std::uint64_t f = frame_count(); f >= from && f < from + count) {
            std::fprintf(stderr, "[vif1-cmd] f%llu %08X %s | CL %u WL %u mode %u mask %08X row %08X %08X %08X %08X tops %u", static_cast<unsigned long long>(f), cmd,
                         command_name(cmd), u.cycle & 0xFFu, (u.cycle >> 8) & 0xFFu, u.mode, u.mask, u.row[0], u.row[1], u.row[2], u.row[3], u.tops);
            if ((op & 0x60u) == 0x60u || op == 0x20 || op == 0x30 || op == 0x31) {
                const std::uint32_t words = std::min<std::uint32_t>(data_words(cmd, u), 8u);
                std::fprintf(stderr, " | data");
                for (std::uint32_t i = 0; i < words; ++i) std::fprintf(stderr, " %08X", le(data[i]));
            }
            std::fprintf(stderr, "\n");
        }
    }
    switch (op) {
    case 0x00: break;
    case 0x01:
        u.cycle = imm;
        if (unit == 1 && u.vu_pending && (u.cycle & 0xFFu) <= write_length(u)) flush_vu(1);
        break;
    case 0x02: u.ofst = imm & 0x3FFu; u.dbf = false; u.tops = u.base; break;
    case 0x03: u.base = imm & 0x3FFu; break;
    case 0x04: u.itops = imm & 0x3FFu; break;
    case 0x05: u.mode = imm & 3u; break;
    case 0x06: gif::set_path3_masked((imm >> 15) & 1u); break;
    case 0x07: u.mark = imm; u.stat |= kStatMrk; break;
    case 0x10: case 0x11: case 0x13: break;
    case 0x14: case 0x15: run_vu(unit, imm * 8u, c); break;
    case 0x17: run_vu(unit, c.dry ? 0u : vu::tpc(unit), c); break;
    case 0x20: u.mask = le(data[0]); break;
    case 0x30: for (int j = 0; j < 4; ++j) u.row[j] = le(data[j]); break;
    case 0x31: for (int j = 0; j < 4; ++j) u.col[j] = le(data[j]); break;
    case 0x4A: {
        if (c.dry) break;
        std::uint8_t *code = unit ? g_vu1_code : g_vu0_code;
        const std::uint32_t size = unit ? 16384u : 4096u;
        const std::uint32_t count = num ? num : 256u;
        if (unit == 1 && g_before_program) {
            g_before_program();
            g_program_loading(imm, data, count);
        }
        load_code(code, size, unit, imm, data, count);
        break;
    }
    case 0x50: case 0x51: {
        const std::uint32_t head = (imm ? imm : 0x10000u) - (tail ? tail->qwc : 0u);
        const std::uint8_t *bytes = reinterpret_cast<const std::uint8_t *>(data);
        if (c.dry || frame_not_drawn()) {
            gif::scan_signals(2, bytes, head);
            if (tail) gif::scan_signals(2, tail->bytes, tail->qwc);  // image data: the scan does not read it
        } else {
            if (head) gif::transfer(2, bytes, head);
            if (tail && tail->ticket) gif::transfer_ticket(2, *tail->ticket, tail->qwc);
            else if (tail) gif::transfer(2, tail->bytes, tail->qwc);  // gif::out finds the trip's bytes and sends the ticket
        }
        break;
    }
    default:
        if ((op & 0x60u) == 0x60u) unpack(unit, cmd, data, c);
        else note_unknown(unit, cmd);
        break;
    }
    if ((cmd & 0x80000000u) && !(u.err & 1u)) {
        flush_vu(unit);
        // The interrupt bit raises INT and stalls the unit before the next command, except on MARK, which only raises INT.
        u.stat |= kStatInt;
        if (op != 0x07) {
            u.stat |= kStatVis;
            u.stalled = true;
        }
        if (!c.vu_thread) hw::intc_raise(4u + static_cast<unsigned>(unit));
    }
}

// A command whose data has not all arrived is already decoded: CODE shows it, and NUM holds the length of an UNPACK.
void decode(int unit, std::uint32_t cmd) {
    Unit &u = state(unit);
    u.code = cmd;
    if (((cmd >> 24) & 0x60u) == 0x60u) {
        const std::uint32_t num = (cmd >> 16) & 0xFFu;
        u.num = unit == 1 && !num ? 256u : num;
    }
}

// A write cycle without data (CL 0) whose mask leaves one field of one of its quadwords to be written: which, and from what.
struct Fill {
    std::uint32_t mask = 0, cycle = 0;  // what the rest was worked out for (a cycle of 0 is none of these)
    bool one = false, from_row = false;
    std::uint32_t length = 0, place = 0, field = 0;
    bool of(const Unit &u) {
        if (mask != u.mask || cycle != (u.cycle & 0xFFFFu)) work_out(u);
        return one && u.mode == 0;
    }
    void work_out(const Unit &u) {
        mask = u.mask;
        cycle = u.cycle & 0xFFFFu;
        length = cycle >> 8;
        one = false;
        if (!length || (cycle & 0xFFu)) return;
        std::uint32_t written = 0;
        for (std::uint32_t k = 0; k < length; ++k)
            for (std::uint32_t j = 0; j < 4; ++j) {
                const std::uint32_t m = (mask >> ((std::min(k, 3u) * 4 + j) * 2)) & 3u;
                if (m == 3u) continue;
                ++written;
                from_row = m != 2u;  // (0, the data's place: a write without data takes the ROW register)
                place = k;
                field = j;
            }
        one = written == 1;
    }
};

std::uint32_t g_hook_command = 0;
Hook g_hook = nullptr;

// `base` is the stream position of words[0], for the history.
// `lead`: a command word that came before (the DMA tag's two words carry an UNPACK whose data is the transfer after
// it): its data starts at words[0]. kLeadWaits comes back when that data is not all there yet.
constexpr std::size_t kLeadWaits = ~static_cast<std::size_t>(0);
std::size_t run(int unit, const std::uint32_t *words, std::size_t count, std::uint64_t base, const std::uint32_t *lead = nullptr) {
    const bool vu_thread = on_vu_thread();
    const bool side = unit == 1 && vu_thread;  // the vector thread's own copy of VIF1
    const Ctx c{side ? g_vu_side : g_units[unit], vu_thread, unit == 1 && vu_thread_runs() && !vu_thread};
    Unit &u = c.u;
    History &h = g_hist[side ? 2 : unit];
    // (a frame that is not drawn, unpack(): the same for every command of the run)
    const bool undrawn = unit == 1 && !keep_unpacks() && frame_not_drawn();
    std::size_t pos = 0;
    static Fill fills[2];  // (the vector thread has its own)
    Fill &fill = fills[vu_thread ? 1 : 0];
    // PS2_VIF_LEAN (the Wii): no history of the last commands and no count of each kind (what the notes of a stall and
    // PS2_VIF_STATS print): they are a dozen instructions for every one of a frame's 26,000 commands.
#if defined(PS2_VIF_LEAN)
#define PS2_VIF_NOTE(cmd, words, at) ((void)0)
#define PS2_VIF_COUNT(op) ((void)0)
    (void)h;
    (void)base;
#else
#define PS2_VIF_NOTE(cmd, words, at) (h.last[h.head++ & 7u] = {(cmd), static_cast<std::uint32_t>(words), (at)})
#define PS2_VIF_COUNT(op) \
    do { \
        if (!c.vu_thread) ++g_commands[unit][(op)]; \
    } while (0)
#endif
    while ((pos < count || lead) && !u.stalled) {
        std::uint32_t cmd = le(lead ? *lead : words[pos]);
        // Pending words, MPG bytes and DIRECT payloads stay in guest order. Only the command is decoded here.
        if (lead && (cmd & 0xF0000000u) == 0x60000000u) {
            // (an UNPACK in a DMA tag, its data the transfer: the plain ones as below, a copy; a game sends a model's
            // matrices and lights this way, a few thousand a frame)
            const std::uint32_t vn = (cmd >> 26) & 3u, vl = (cmd >> 24) & 3u;
            const std::uint32_t wl = write_length(u), cl = cycle_length(u, wl);
            if (wl <= cl && (vn & vl) != 3u && !unpack_stats()) {
                std::uint32_t num = (cmd >> 16) & 0xFFu;
                if (!num) num = 256;
                const std::uint32_t need = (num * (vn + 1) * element_bits(vl) + 31) / 32;
                if (need > count) return kLeadWaits;
                lead = nullptr;
                PS2_VIF_NOTE(cmd, need, base);
                const bool to_top = (cmd >> 15) & 1u;
                if (unit == 1 && u.vu_pending && !(cl > wl && to_top && u.ofst != 0)) flush_vu(1);
                u.code = cmd;
                PS2_VIF_COUNT((cmd >> 24) & 0x7Fu);
                const bool dry = c.dry || (unit == 1 && undrawn);
                if (!dry || u.mode >= 2) {
                    std::uint32_t addr = cmd & 0x3FFu;
                    if (unit == 1 && to_top) addr += u.tops;
                    kFastUnpack[u.mode][vl][vn][(cmd >> 14) & 1u](dry ? g_dry_run : vu_data(unit), vu_qwords(unit) - 1, addr, wl, cl - wl,
                                                                reinterpret_cast<const std::uint8_t *>(words), num, u.row);
                }
                u.num = 0;
                pos = need;
                continue;
            }
        }
        if (lead) {
            // (as execute() does it, the careful way: once a transfer at most)
            const std::uint32_t need = data_words(cmd, u);
            if (need > count) return kLeadWaits;
            lead = nullptr;
            PS2_VIF_NOTE(cmd, need, base);
            execute(unit, cmd, words, c);
            pos = need;
            continue;
        }
        if ((cmd >> 24) == 0) {
            // NOPs without the interrupt bit (a third of what Tekken 5 sends: padding to quadwords), all that follow each
            // other: what execute() does of them
            for (;;) {
                PS2_VIF_NOTE(cmd, 0, base + pos);
                PS2_VIF_COUNT(0);
                ++pos;
                if (pos >= count) break;
                const std::uint32_t next = le(words[pos]);
                if ((next >> 24) != 0) break;
                cmd = next;
            }
            u.code = cmd;
            continue;
        }
        const std::size_t start = pos + 1;
        // The commonest of the others before the tables of jumps of data_words() and execute() (a jump through a table
        // is one a translator of this code looks up every time): STCYCL, STMASK and every UNPACK, without the interrupt
        // bit. Each does what execute() does of it.
        if ((cmd >> 24) == 0x01u) {
            if (cmd == g_hook_command && g_hook && unit == 1 && !c.dry && !c.vu_thread && !frame_not_drawn()) {
                // (a game's own way through what follows: vif.hpp)
                const Ahead ahead{words + pos, count - pos, u.tops, u.mode, u.row, u.col};
                Taken taken;
                if (g_hook(ahead, taken)) {
                    u.cycle = taken.cycle;
                    u.mask = taken.mask;
                    u.code = taken.code;
                    u.num = 0;
                    // (the MSCAL's turn of the double buffer: run_vu)
                    u.top = u.tops;
                    u.itop = u.itops;
                    u.dbf = !u.dbf;
                    u.tops = u.base + (u.dbf ? u.ofst : 0);
                    vu::set_tops(u.top, u.itop);
                    pos += taken.words;
                    continue;
                }
            }
            PS2_VIF_NOTE(cmd, 0, base + pos);
            PS2_VIF_COUNT(0x01);
            u.code = cmd;
            u.cycle = cmd & 0xFFFFu;
            if (unit == 1 && u.vu_pending && (u.cycle & 0xFFu) <= write_length(u)) flush_vu(1);
            pos = start;
            continue;
        }
        if ((cmd >> 24) == 0x20u) {
            if (start + 1 > count) {
                decode(unit, cmd);
                break;
            }
            PS2_VIF_NOTE(cmd, 1, base + pos);
            PS2_VIF_COUNT(0x20);
            if (unit == 1 && u.vu_pending && !((u.cycle & 0xFFu) > write_length(u))) flush_vu(1);
            u.code = cmd;
            u.mask = le(words[start]);
            pos = start + 1;
            continue;
        }
        if ((cmd & 0xF0000000u) == 0x60000000u) {
            // An UNPACK without a mask or the interrupt bit, of a write cycle that fills nothing: four of every ten
            // commands a game sends, and all they do is copy. What data_words, execute and unpack do of it, without
            // their two tables of jumps and what they ask again for every command.
            const std::uint32_t vn = (cmd >> 26) & 3u, vl = (cmd >> 24) & 3u;
            const std::uint32_t wl = write_length(u), cl = cycle_length(u, wl);
            if (wl <= cl && (vn & vl) != 3u && !unpack_stats()) {
                std::uint32_t num = (cmd >> 16) & 0xFFu;
                if (!num) num = 256;
                const std::uint32_t need = (num * (vn + 1) * element_bits(vl) + 31) / 32;
                if (start + need > count) {
                    decode(unit, cmd);
                    break;
                }
                PS2_VIF_NOTE(cmd, need, base + pos);
                const bool to_top = (cmd >> 15) & 1u;
                if (unit == 1 && u.vu_pending && !(cl > wl && to_top && u.ofst != 0)) flush_vu(1);
                u.code = cmd;
                PS2_VIF_COUNT((cmd >> 24) & 0x7Fu);
                const bool dry = c.dry || (unit == 1 && undrawn);
                if (!dry || u.mode >= 2) {
                    std::uint32_t addr = cmd & 0x3FFu;
                    if (unit == 1 && to_top) addr += u.tops;
                    kFastUnpack[u.mode][vl][vn][(cmd >> 14) & 1u](dry ? g_dry_run : vu_data(unit), vu_qwords(unit) - 1, addr, wl, cl - wl,
                                                                reinterpret_cast<const std::uint8_t *>(words + start), num, u.row);
                }
                u.num = 0;
                pos = start + need;
                continue;
            }
        }
        if ((cmd & 0xF0000000u) == 0x70000000u && (u.cycle & 0xFFu) == 0u && fill.of(u) && !unpack_stats()) {
            // Masked UNPACKs of a cycle that takes no data and writes one field (Tekken 5 sets the last word of a model's vertices
            // so: four thousand commands a frame, one after the other, of a vertex or two each): all that follow each other.
            if (unit == 1 && u.vu_pending) flush_vu(1);
            const bool dry = c.dry || (unit == 1 && undrawn);
            std::uint8_t *const field = vu_data(unit) + fill.field * 4u;
            const std::uint32_t wrap = vu_qwords(unit) - 1, value = fill.from_row ? u.row[fill.field] : u.col[std::min(fill.place, 3u)];
            const std::uint32_t tops = unit == 1 ? u.tops : 0u, wl = fill.length;
            for (;;) {
                PS2_VIF_NOTE(cmd, 0, base + pos);
                PS2_VIF_COUNT((cmd >> 24) & 0x7Fu);
                if (!dry) {
                    const std::uint32_t num = (((cmd >> 16) - 1u) & 0xFFu) + 1u;  // (0: 256)
                    std::uint32_t q = (cmd & 0x3FFu) + ((cmd >> 15) & 1u ? tops : 0u) + fill.place;
                    for (std::uint32_t n = fill.place; n < num; n += wl, q += wl) vu_st32(field + (q & wrap) * 16u, value);
                }
                ++pos;
                if (pos >= count) break;
                const std::uint32_t next = le(words[pos]);
                if ((next & 0xF0000000u) != 0x70000000u) break;
                cmd = next;
            }
            u.code = cmd;
            u.num = 0;
            continue;
        }
        if ((cmd & 0xE0000000u) == 0x60000000u) {
            // any other UNPACK (masked, or of a cycle that fills)
            const std::uint32_t count_of = (cmd >> 16) & 0xFFu;
            const std::uint32_t need = unpack_words(cmd, u, count_of ? count_of : 256u);
            if (start + need > count) {
                decode(unit, cmd);
                break;
            }
            PS2_VIF_NOTE(cmd, need, base + pos);
            PS2_VIF_COUNT((cmd >> 24) & 0x7Fu);
            if (unit == 1 && u.vu_pending && !((u.cycle & 0xFFu) > write_length(u) && ((cmd >> 15) & 1u) && u.ofst != 0)) flush_vu(1);
            u.code = cmd;
            unpack(unit, cmd, words + start, c);
            pos = start + need;
            continue;
        }
        const std::uint32_t need = data_words(cmd, u);
        if (start + need > count) {
            decode(unit, cmd);
            break;
        }
        PS2_VIF_NOTE(cmd, need, base + pos);
        execute(unit, cmd, words + start, c);
        pos = start + need;
    }
#undef PS2_VIF_NOTE
#undef PS2_VIF_COUNT
    return pos;
}

void process(int unit) {
    Unit &u = state(unit);
    const std::size_t pos = run(unit, u.pending.data(), u.pending.size(), g_hist[hist_index(unit)].received - u.pending.size());
    u.pending.erase(u.pending.begin(), u.pending.begin() + static_cast<std::ptrdiff_t>(pos));
}

// The depth round trip through VIF1 (transfer_trip): the unit waits in a DIRECT whose data has all come but exactly qwc quadwords
// (whole quadwords of it before them).
bool waits_for_direct(const Unit &u, std::uint32_t qwc) {
    if (u.stalled || u.pending.empty()) return false;
    const std::uint32_t cmd = load<std::uint32_t>(u.pending.data()), op = (cmd >> 24) & 0x7Fu;
    const std::size_t before = u.pending.size() - 1;
    return (op == 0x50 || op == 0x51) && before % 4 == 0 && data_words(cmd, u) == before + static_cast<std::size_t>(qwc) * 4;
}

// Runs that DIRECT with its last quadwords given apart, as run() would with all of them in the stream.
void finish_direct(int unit, Unit &u, const Tail &tail, const Ctx &c) {
    History &h = g_hist[hist_index(unit)];
    const auto cmd = load<std::uint32_t>(u.pending.data());
    h.received += static_cast<std::uint64_t>(tail.qwc) * 4;
    h.last[h.head++ & 7u] = {cmd, data_words(cmd, u), h.received - u.pending.size() - static_cast<std::uint64_t>(tail.qwc) * 4};
    execute(unit, cmd, u.pending.data() + 1, c, &tail);
    u.pending.clear();
}

// transfer_trip's message to the vector thread: kVif1 with this bit in the word count, the ticket as its data.
constexpr std::uint32_t kTicketWords = 0x80000000u;

// The vector thread's side of transfer_trip.
void take_ticket(const std::uint32_t *payload, std::uint32_t qwc) {
    gs::TripTicket ticket;
    std::memcpy(&ticket, payload, sizeof ticket);
    Unit &u = state(1);
    if (!waits_for_direct(u, qwc)) {  // never expected (both sides read the same stream): the bytes, as a copy would have brought them
        std::vector<std::uint8_t> bytes = gs::trip_fetch(ticket);
        bytes.resize(static_cast<std::size_t>(qwc) * 16);
        transfer_words(1, reinterpret_cast<const std::uint32_t *>(bytes.data()), qwc * 4);
        return;
    }
    const Tail tail{nullptr, &ticket, qwc};
    finish_direct(1, u, tail, Ctx{u, true, false});
}

}

void reset() {
    for (Unit &u : g_units) u = Unit{};
    for (History &h : g_hist) h = History{};
}

void reset_vu_side() {
    g_vu_side = Unit{};
    g_hist[2] = History{};
}

std::uint32_t itop(int unit) { return g_units[unit].itop; }

void stats() {
    for (int u = 0; u < 2; ++u) {
        std::fprintf(stderr, "[vif%d]", u);
        for (int op = 0; op < 128; ++op)
            if (g_commands[u][op]) std::fprintf(stderr, " %02X:%llu", op, static_cast<unsigned long long>(g_commands[u][op]));
        std::fprintf(stderr, "\n");
    }
    if (const std::size_t held = g_vu_held.load(std::memory_order_relaxed))
        std::fprintf(stderr, "[vif1] %llu programs started on VU1, %llu held back until the UNPACKs behind their MSCAL were done\n", static_cast<unsigned long long>(g_vu_starts.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(held));
    for (int i = 0; i < 3; ++i)
        if (g_hist[i].unknown) std::fprintf(stderr, "[%s] %llu unknown commands in this run\n", kLabel[i], static_cast<unsigned long long>(g_hist[i].unknown));
}

// What VIF1 looks like at the moment VU1 kicks a packet that does not end (vu_micro.cpp, the first one of a run): the double buffer, the
// unpack settings, how many programs it held back, and the last commands it ran. Called on the thread that runs VU1.
void describe_vu1() {
    const Unit &u = state(1);
    const History &h = g_hist[hist_index(1)];
    std::fprintf(stderr, "[vif1] now: BASE %u OFFSET %u TOPS %u (%s), the running program got TOP %u ITOP %u; CYCLE CL %u WL %u, STMOD %u, MASK 0x%08X\n", u.base, u.ofst, u.tops,
                 u.ofst ? "double buffer" : "single buffer", u.top, u.itop, u.cycle & 0xFFu, write_length(u), u.mode, u.mask);
    std::fprintf(stderr, "[vif1] %llu programs started so far, %llu of them held back until the UNPACKs behind their MSCAL were done (PS2_VIF_DEFER=0 starts them at the MSCAL)\n",
                 static_cast<unsigned long long>(g_vu_starts.load(std::memory_order_relaxed)), static_cast<unsigned long long>(g_vu_held.load(std::memory_order_relaxed)));
    const std::uint32_t before = std::min<std::uint32_t>(h.head, 8u);
    std::fprintf(stderr, "[vif1] the last %u commands it ran, oldest first:\n", before);
    for (std::uint32_t i = before; i >= 1; --i) {
        const Seen &s = h.last[(h.head - i) & 7u];
        std::fprintf(stderr, "[vif1]   word %llu: 0x%08X %s, %u data words\n", static_cast<unsigned long long>(s.at), s.cmd, command_name(s.cmd), s.words);
    }
}

// `count` words, not quadwords: the 64 bits of a DMA tag that a chain with the tag transfer enabled sends ahead of its data are two
// words, and a command waiting for data (an UNPACK that spans several tags) takes exactly those two.
void transfer_words(int unit, const std::uint32_t *words, std::uint32_t count) {
    if (count & kTicketWords) [[unlikely]] {  // the vector thread: a depth trip's ticket from transfer_trip
        take_ticket(words, count & ~kTicketWords);
        return;
    }
    // PS2_SKIP_VIF1=1: what is sent to VIF1 is dropped (no unpack, no program, no picture from it), for measuring
    static const bool skip_vif1 = std::getenv("PS2_SKIP_VIF1") != nullptr;
    if (unit == 1 && skip_vif1) return;
    if (shadow(unit)) gs::queue::vu().post(gs::queue::kVif1, count, 0, words, count * 4);
    const spans::Span span(unit == 1 ? spans::kVif1 : spans::kDmaOther);
    Unit &u = state(unit);
    g_hist[hist_index(unit)].received += count;
    if (u.pending.empty() && !u.stalled) {
        const std::size_t pos = run(unit, words, count, g_hist[hist_index(unit)].received - count);
        if (pos < count) u.pending.assign(words + pos, words + count);
        return;
    }
    if (u.pending.size() == 1 && !u.stalled) {
        // One command word waits and this is its data (an UNPACK in a DMA tag, the commonest way a game sends one):
        // run where the data lies, not from a copy behind the command.
        const std::uint32_t lead = u.pending[0];
        const std::size_t pos = run(unit, words, count, g_hist[hist_index(unit)].received - count - 1, &lead);
        if (pos != kLeadWaits) {
            u.pending.clear();
            if (pos < count) u.pending.assign(words + pos, words + count);
            return;
        }
    }
    const std::size_t old = u.pending.size();
    u.pending.resize(old + static_cast<std::size_t>(count));
    std::memcpy(u.pending.data() + old, words, static_cast<std::size_t>(count) * 4);
    process(unit);
}

void transfer(int unit, const std::uint8_t *data, std::uint32_t qwc) {
    transfer_words(unit, reinterpret_cast<const std::uint32_t *>(data), qwc * 4);
}

// A DMA tag's two words and the data behind them, as a chain with the tag transfer enabled sends them: the same as
// transfer_words() of the two and transfer() of the data. A game's lists are thousands of such tags a frame, most of
// them a NOP or an STCYCL and an UNPACK whose data is the tag's: those two commands are run from where they lie, the
// first at once and the second with the data as its own (run()'s `lead`), without the wait in between.
namespace {
void tagged(int unit, const std::uint32_t *tag, const std::uint8_t *data, std::uint32_t qwc) {
    Unit &u = state(unit);
    const std::uint32_t t0 = le(tag[0]), t1 = le(tag[1]);
    const std::uint32_t first = (t0 >> 24) & 0x7Fu;
    static const bool skip_vif1 = std::getenv("PS2_SKIP_VIF1") != nullptr;
    if (unit != 1 || skip_vif1 || shadow(1) || !u.pending.empty() || u.stalled || first > 1u || (t0 & 0x80000000u)) {
        transfer_words(unit, tag, 2);
        if (qwc) transfer(unit, data, qwc);
        return;
    }
    History &h = g_hist[hist_index(1)];
    // (what run() keeps of a command where the build keeps it: PS2_VIF_LEAN)
#if defined(PS2_VIF_LEAN)
    const auto note = [](std::uint32_t, std::uint32_t, std::uint64_t) {};
#else
    const auto note = [&](std::uint32_t cmd, std::uint32_t words, std::uint64_t at) {
        h.last[h.head++ & 7u] = {cmd, words, at};
        ++g_commands[1][(cmd >> 24) & 0x7Fu];
    };
#endif
    if (!qwc) {
        // (a tag that only says where the list goes on, a third of them: two NOPs)
        if ((t0 | t1) >> 24) {
            transfer_words(1, tag, 2);
            return;
        }
        const spans::Span span(spans::kVif1);
        h.received += 2;
        note(t0, 0, h.received - 2);
        note(t1, 0, h.received - 1);
        u.code = t1;
        return;
    }
    const spans::Span span(spans::kVif1);
    const std::uint32_t count = qwc * 4;
    h.received += 2 + count;
    const std::uint64_t base = h.received - count - 2;
    // The tag's first word, a NOP or an STCYCL, here: what run() does of them, without its way in and out twice for
    // every one of a frame's thousands of tags. (An STCYCL the game's hook waits for goes there.)
    if (first == 1u) {
        if (t0 == g_hook_command && g_hook) {
            run(1, tag, 1, base);
        } else {
            note(t0, 0, base);
            u.code = t0;
            u.cycle = t0 & 0xFFFFu;
            if (u.vu_pending && (u.cycle & 0xFFu) <= write_length(u)) flush_vu(1);
        }
    } else {
        note(t0, 0, base);
        u.code = t0;
    }
    const std::uint32_t *const words = reinterpret_cast<const std::uint32_t *>(data);
    std::size_t pos;
    // The second, an UNPACK that only copies (run()'s `lead`), with the tag's data as its own; then the NOPs that pad
    // the data to quadwords.
    const std::uint32_t vn = (t1 >> 26) & 3u, vl = (t1 >> 24) & 3u;
    const std::uint32_t wl = write_length(u), cl = cycle_length(u, wl);
    std::uint32_t num = (t1 >> 16) & 0xFFu;
    if (!num) num = 256;
    const std::uint32_t need = (num * (vn + 1) * element_bits(vl) + 31) / 32;
    if ((t1 & 0xF0000000u) == 0x60000000u && wl <= cl && (vn & vl) != 3u && !unpack_stats() && need <= count) {
        note(t1, need, base + 1);
        const bool to_top = (t1 >> 15) & 1u;
        if (u.vu_pending && !(cl > wl && to_top && u.ofst != 0)) flush_vu(1);
        u.code = t1;
        const bool dry = !keep_unpacks() && frame_not_drawn();
        if (!dry || u.mode >= 2) {
            std::uint32_t addr = t1 & 0x3FFu;
            if (to_top) addr += u.tops;
            kFastUnpack[u.mode][vl][vn][(t1 >> 14) & 1u](dry ? g_dry_run : vu_data(1), vu_qwords(1) - 1, addr, wl, cl - wl, data, num, u.row);
        }
        u.num = 0;
        pos = need;
        while (pos < count && !u.stalled) {
            const std::uint32_t next = le(words[pos]);
            if ((next >> 24) != 0) break;
            note(next, 0, base + 2 + pos);
            u.code = next;
            ++pos;
        }
        if (pos == count) return;
        pos += run(1, words + pos, count - pos, base + 2 + pos);
    } else if ((t1 >> 24) == 0) {
        // (a NOP: the data is commands)
        note(t1, 0, base + 1);
        u.code = t1;
        pos = run(1, words, count, base + 2);
    } else {
        const std::uint32_t lead = tag[1];
        pos = run(1, words, count, base + 1, &lead);
        if (pos == kLeadWaits) {
            // (the command's data is more than this tag's: it waits with what there is, as it would behind transfer_words())
            u.pending.resize(1 + static_cast<std::size_t>(count));
            u.pending[0] = lead;
            std::memcpy(u.pending.data() + 1, words, static_cast<std::size_t>(count) * 4);
            process(1);
            return;
        }
    }
    if (pos < count) u.pending.assign(words + pos, words + count);
}
}

bool transfer_tagged(int unit, const std::uint32_t *tag, const std::uint8_t *data, std::uint32_t qwc) {
    tagged(unit, tag, data, qwc);
    const Unit &u = state(unit);
    return u.stalled && u.pending.size() > kFifoWords[unit];
}

bool transfer_trip(int unit, const std::uint8_t *data, std::uint32_t qwc, const gs::TripTicket &ticket) {
    if (unit != 1 || on_vu_thread() || !waits_for_direct(g_units[1], qwc)) return false;
    if (shadow(1)) gs::queue::vu().post(gs::queue::kVif1, kTicketWords | qwc, 0, &ticket, sizeof ticket);
    const Tail tail{data, nullptr, qwc};
    finish_direct(1, g_units[1], tail, Ctx{g_units[1], false, shadow(1)});
    return true;
}

// The DMA keeps sending into a stalled unit until the unit's FIFO is full.
bool stalled(int unit) {
    const Unit &u = state(unit);
    return u.stalled && u.pending.size() > kFifoWords[unit];
}

std::uint32_t read(int unit, std::uint32_t reg) {
    const Unit &u = state(unit);
    switch (reg) {
    case 0x00: {
        // VPS: 2 while a command waits behind a stall, 1 while a command waits for its data.
        const std::uint32_t vps = u.pending.empty() ? 0u : u.stalled ? 2u : 1u;
        std::uint32_t stat = u.stat | vps | (u.dbf ? 0x80u : 0u);
        // With FDR set the FIFO runs from the GS, and a download keeps it as full as the
        // game drains it: sceGsExecStoreImage polls FQC before each qword it reads. Once the
        // game has read the whole rectangle the FIFO is empty: ATV Offroad Fury 3's map loader
        // reads it by DMA and then waits for FQC and VPS to be 0 before it clears FDR (a FIFO
        // that stayed full hung it on the loading screen). With no rectangle known (-1) it
        // reads as full, as before.
        if (unit == 1 && (u.stat & 0x800000u)) {
            const int left = gs::download_left();
            stat |= static_cast<std::uint32_t>(left < 0 ? 16 : std::min(left, 16)) << 24;
        }
        return stat;
    }
    case 0x20: return u.err;
    case 0x30: return u.mark;
    case 0x40: return u.cycle;
    case 0x50: return u.mode;
    case 0x60: return u.num;
    case 0x70: return u.mask;
    case 0x80: return u.code;
    case 0x90: return u.itops;
    case 0xA0: return u.base;
    case 0xB0: return u.ofst;
    case 0xC0: return u.tops;
    case 0xD0: return u.itop;
    case 0xE0: return u.top;
    default:
        if (reg >= 0x100 && reg < 0x140) return u.row[(reg - 0x100) >> 4];
        if (reg >= 0x140 && reg < 0x180) return u.col[(reg - 0x140) >> 4];
        return 0;
    }
}

void write(int unit, std::uint32_t reg, std::uint32_t value) {
    if (shadow(unit)) gs::queue::vu().post(gs::queue::kVif1Write, reg, value, nullptr, 0);
    Unit &u = state(unit);
    switch (reg) {
    case 0x00:
        if (unit == 1) u.stat = (u.stat & ~0x800000u) | (value & 0x800000u);
        break;
    case 0x10:
        if (value & 1u) {
            // A reset stops the unit and clears its status, error and mark and the command it was decoding. The registers that
            // VIF commands set (the write cycle, the add-row mode, the mask, ROW and COL, ITOPS, BASE and OFFSET) keep their values:
            // Downhill Domination sets ROW once and resets the VIF before every frame, and Zone of the Enders sets the write
            // cycle (STCYCL 4,4) once at start-up, resets the VIF later without sending it again, and then unpacks with it. A cycle
            // that a reset had cleared to 0 made every UNPACK take no data, so the vectors that follow were read as commands (CL 0
            // is a normal write now, see cycle_length, but the cycle a game set is still the one it unpacks with).
            Unit fresh{};
            std::memcpy(fresh.row, u.row, sizeof fresh.row);
            std::memcpy(fresh.col, u.col, sizeof fresh.col);
            fresh.cycle = u.cycle;
            fresh.mode = u.mode;
            fresh.mask = u.mask;
            fresh.itops = u.itops;
            fresh.base = u.base;
            fresh.ofst = u.ofst;
            fresh.tops = u.base;  // the double-buffer flag is clear again, so the next buffer is at BASE
            u = fresh;
        }
        if (value & 8u) {
            u.stat &= ~0x3F00u;
            if (u.stalled) {
                u.stalled = false;
                process(unit);
                if (!stalled(unit) && !on_vu_thread()) dmac::resume(unit);
            }
        }
        break;
    case 0x20: u.err = value; break;
    case 0x30: u.mark = value; u.stat &= ~kStatMrk; break;
    default:
        if (reg >= 0x100 && reg < 0x140) u.row[(reg - 0x100) >> 4] = value;
        else if (reg >= 0x140 && reg < 0x180) u.col[(reg - 0x140) >> 4] = value;
        break;
    }
}

void flush(int unit) { flush_vu(unit); }

bool list_begin(std::uint32_t &tops) {
    static const bool skip_vif1 = std::getenv("PS2_SKIP_VIF1") != nullptr;
    Unit &u = state(1);
    if (skip_vif1 || shadow(1) || on_vu_thread() || !u.pending.empty() || u.stalled || u.num || u.mode != 0 || u.cycle != 0x0101u || frame_not_drawn() ||
        unpack_stats())
        return false;
    flush_vu(1);
    tops = u.tops;
    return true;
}

// (which of list_begin's conditions fail now, a bit each in the order of its test; for a log)
std::uint32_t list_begin_why() {
    Unit &u = state(1);
    return (shadow(1) ? 2u : 0u) | (on_vu_thread() ? 4u : 0u) | (!u.pending.empty() ? 8u : 0u) | (u.stalled ? 16u : 0u) | (u.num ? 32u : 0u) | (u.mode != 0 ? 64u : 0u) |
           (u.cycle != 0x0101u ? 128u : 0u) | (frame_not_drawn() ? 256u : 0u) | (unpack_stats() ? 512u : 0u) | (static_cast<std::uint32_t>(u.cycle) << 16);
}

void list_cycle_plain() {
    Unit &u = state(1);
    if (u.cycle != 0x0101u && (u.cycle & 0xFFu) == ((u.cycle >> 8) & 0xFFu) && !shadow(1) && !on_vu_thread() && u.pending.empty() && !u.num) u.cycle = 0x0101u;
}

void list_turn(std::uint32_t code) {
    Unit &u = state(1);
    u.code = code;
    u.num = 0;
    u.top = u.tops;
    u.itop = u.itops;
    u.dbf = !u.dbf;
    u.tops = u.base + (u.dbf ? u.ofst : 0);
    vu::set_tops(u.top, u.itop);
}
void load_program1(std::uint32_t address, const std::uint32_t *data, std::uint32_t count) { load_code(g_vu1_code, 16384u, 1, address, data, count); }
void set_program_watch(void (*before)(), void (*loading)(std::uint32_t, const std::uint32_t *, std::uint32_t)) {
    g_before_program = before;
    g_program_loading = loading;
}
void set_hook(std::uint32_t command, Hook hook) {
    g_hook_command = command;
    g_hook = hook;
}

}

namespace ps2::vif {

void state(ps2::state::Stream &s) {
    if (!s.loading()) flush_vu(1);
    s.tag("vif");
    for (Unit *u : {&g_units[0], &g_units[1], &g_vu_side}) {
        s.pod(u->stat);
        s.pod(u->err);
        s.pod(u->mark);
        s.pod(u->cycle);
        s.pod(u->mode);
        s.pod(u->num);
        s.pod(u->mask);
        s.pod(u->code);
        s.pod(u->itops);
        s.pod(u->base);
        s.pod(u->ofst);
        s.pod(u->tops);
        s.pod(u->itop);
        s.pod(u->top);
        s.pod(u->row);
        s.pod(u->col);
        s.pod(u->dbf);
        s.pod(u->stalled);
        s.vec(u->pending);
    }
    // The vector thread keeps its own copy of VIF1 (g_vu_side) and the emulation thread tracks the same unit in g_units[1] without
    // running the vector unit. A run without the vector thread never touches g_vu_side, so a state it saved carries an empty one:
    // loaded into a run with the thread, VIF1 would restart with cycle, mask, base and offset at zero, UNPACK would write
    // nonsense into the vector unit's memory, and the program would loop on it forever (Robotech: Battlecry, issue #10). Both
    // copies describe the same unit, so the one that is always right (g_units[1]) is also the vector thread's start.
    if (s.loading()) g_vu_side = g_units[1];
}

}
