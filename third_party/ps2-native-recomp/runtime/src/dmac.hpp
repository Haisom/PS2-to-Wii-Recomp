#pragma once

#include <cstddef>
#include <cstdint>

namespace ps2::state {
class Stream;
}

namespace ps2::dmac {

void state(ps2::state::Stream &s);

void reset();
void stats();
bool owns(std::uint32_t a);
bool cpcond0();
void enable_write(std::uint32_t v);
std::uint32_t read(std::uint32_t a);
void write(std::uint32_t a, std::uint32_t v);
void finish_vif1_read();
void resume(int ch);
bool ipu_pull(std::uint8_t *qword);
bool ipu_push(const std::uint8_t *qword);
std::size_t ipu_push_many(const std::uint8_t *qwords, std::size_t count);

// A game's own way through a list of the chain to VIF1: where a `call` tag without data goes to a list in main
// memory, the hook is shown the list (its place in main memory) and may take its tags, from the first on, doing what
// handing each to VIF1 (vif::transfer_tagged) would do, or what comes to the same for everything looked at afterwards.
// It says how far it went: `next` is the place of the first tag it did not take (the list's own place: none taken),
// `last` the place of the last one it took, `returned` whether that was the list's `ret`, `stalled` whether VIF1 stopped
// the transfer there (what vif::transfer_tagged said of that tag). The chain goes on from there as if it had read
// those tags itself. Every tag taken has to be a `cnt`, a `ref` or the `ret`, without the interrupt bit.
struct ListTaken {
    std::uint32_t next = 0, last = 0;
    bool returned = false, stalled = false;
    // (nothing taken, and the list's own tags are not to run either: the chain waits here as for a stalled unit, and
    // the hook is asked again about the same list when it goes on. For a hook whose lists are not tags at all and
    // that finds VIF1 stalled: the game's interrupt handler lets the unit go on, and the chain with it.)
    bool again = false;
};
using ListHook = void (*)(std::uint32_t list, ListTaken &taken);
void set_list_hook(ListHook hook);

}
