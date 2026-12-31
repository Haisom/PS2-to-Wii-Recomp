#pragma once

#include <cstdint>

namespace ps2::state {
class Stream;
}
namespace ps2::gs {
struct TripTicket;
}

namespace ps2::vif {

void state(ps2::state::Stream &s);

void reset();
void reset_vu_side();
// The ITOP VU0 sees (XITOP): the one VIF0 latched at its last MSCAL. VU0 has its own, apart from VU1's TOP and ITOP.
std::uint32_t itop(int unit);
void stats();
// VIF1 as VU1's thread sees it, for the report of a packet that does not end (vu_micro.cpp).
void describe_vu1();
void transfer(int unit, const std::uint8_t *data, std::uint32_t qwc);
void transfer_words(int unit, const std::uint32_t *words, std::uint32_t count);
// (comes back with what stalled(unit) would say next: the DMA asks after every tag)
bool transfer_tagged(int unit, const std::uint32_t *tag, const std::uint8_t *data, std::uint32_t qwc);
// The depth round trip (gs.cpp): a VIF1 DMA (REF tag) whose qwc quadwords at `data` in main memory are exactly a
// depth download's bytes, still missing there. When VIF1 waits in a DIRECT for exactly these quadwords, they go to the GIF as the
// ticket, without being copied (a copy would touch them and wait for the drawing thread), and it returns true; otherwise false, and
// the DMA copies them as always.
bool transfer_trip(int unit, const std::uint8_t *data, std::uint32_t qwc, const gs::TripTicket &ticket);
bool stalled(int unit);
std::uint32_t read(int unit, std::uint32_t reg);
void write(int unit, std::uint32_t reg, std::uint32_t value);
void flush(int unit);

// A game's own way through a run of VIF1's commands: where a command word `command` comes up (a STCYCL that starts a
// model's part, say), the hook is shown the stream from there on and may take a stretch of it whole: it does what
// those commands and the program their last one, an MSCAL, starts would do (or what comes to the same for everything
// that is looked at afterwards), and says how many words that was and what the unit's CYCLE and MASK are after them.
// The unit then goes on behind them, its double buffer turned as the MSCAL turns it. A hook that does not take the
// stretch (false) has changed nothing; it is not asked in a frame that is not drawn.
struct Ahead {
    const std::uint32_t *words;  // from the command on, as they lie in memory (little-endian)
    std::size_t count;
    std::uint32_t tops, mode;    // where an UNPACK with the flag goes (the program's TOP), STMOD
    const std::uint32_t *row, *col;
};
struct Taken {
    std::size_t words = 0;
    std::uint32_t cycle = 0, mask = 0, code = 0;
};
using Hook = bool (*)(const Ahead &ahead, Taken &taken);
void set_hook(std::uint32_t command, Hook hook);

// For a game's code that keeps programs of VU1 back until one is run (it knows what they would draw): `before` is
// called before VIF1 starts a program of VU1 and before it puts one into VU1's memory; `loading` then says what is
// put there (the address in instructions, as the MPG has it, where its data lies, and how many instructions).
void set_program_watch(void (*before)(), void (*loading)(std::uint32_t address, const std::uint32_t *data, std::uint32_t count));
// (a program it kept back, put into VU1's memory as an MPG puts it; neither function above is called for it)
void load_program1(std::uint32_t address, const std::uint32_t *data, std::uint32_t count);

// VIF1 for a game's reader of a whole list (dmac.hpp, ListHook), which does itself what the list's UNPACKs and the
// MSCAL behind them would do.
// list_begin: false when the unit is not as such a reader takes it (words waiting, stalled, another thread's unit, a
// frame that is not drawn, STMOD set, a cycle that is not 1/1). True: the program that was waiting has run, as it
// would before the list's first command, and `tops` is where an UNPACK with the flag goes.
bool list_begin(std::uint32_t &tops);
// (which of list_begin's conditions fail now, a bit each in the order of its test, the cycle in the upper half: for a log)
std::uint32_t list_begin_why();
// A cycle whose two counts are the same is made 1/1, which unpacks the same way: what a model's vertices leave
// behind them, for a reader that takes a part without its vertices going through the unit.
void list_cycle_plain();
// What an MSCAL (`code`) does before its program runs: the double buffer turns, VU1's TOP and ITOP are the list's.
void list_turn(std::uint32_t code);

}
