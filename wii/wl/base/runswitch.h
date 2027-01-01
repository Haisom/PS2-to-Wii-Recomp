// SPDX-License-Identifier: MIT
// Switches set by name while a program runs (a play script's "switch <name> on|off"): each one a flag its
// owner registers and reads where it acts, the same flag a title-folder file or an environment variable may
// set at the start. A flag is read by the thread that acts on it and set by another: a bool written whole,
// seen at that thread's next read (volatile; nothing ordered with it). Registered once, at the start.
#ifndef WL_BASE_RUNSWITCH_H
#define WL_BASE_RUNSWITCH_H

#include <stdbool.h>
#include <stddef.h>

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WL_RUNSWITCH_MAX 32
#define WL_RUNSWITCH_NAME_MAX 32 // (the name's bytes, its terminator included)

// `flag` registered as `name` (a name registered again takes the new flag). WL_ERR_ARG: no name, a name too
// long or no flag; WL_ERR_LIMIT: WL_RUNSWITCH_MAX registered already.
WlResult wl_runswitch_register(const char *name, volatile bool *flag);
// A switch that is a bit of a word of flags (a draw path's word of switches): on sets `bit` in `*word`, off clears
// it (the other bits kept: the set is a read and a write, so the word has one writer, the harness). WL_ERR_ARG as
// above, or no word or a bit of 0.
WlResult wl_runswitch_register_bit(const char *name, volatile unsigned *word, unsigned bit);
// Every switch whose flag or word is `flag` forgotten (its owner's memory given back). WL_ERR_NOT_FOUND: none was.
WlResult wl_runswitch_forget(const volatile void *flag);
// The switch `name` set on or off. WL_ERR_NOT_FOUND: no switch of that name.
WlResult wl_runswitch_set(const char *name, bool on);
// Whether the switch `name` is on. WL_ERR_NOT_FOUND: no switch of that name.
WlResult wl_runswitch_get(const char *name, bool *on);
// The names registered, separated by spaces, into `out` (`cap` bytes, always terminated when cap > 0); the
// count of switches registered.
size_t wl_runswitch_names(char *out, size_t cap);
// Every registration forgotten (the tests').
void wl_runswitch_reset(void);

#ifdef __cplusplus
}
#endif

#endif
