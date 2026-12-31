// SPDX-License-Identifier: MIT
// The Wii runner's text inputs, with no console in them (host-tested): the options file split
// into arguments, and SYSTEM.CNF's BOOT2 line.
#ifndef WL_PS2_RUNNER_TEXT_H
#define WL_PS2_RUNNER_TEXT_H

#include <stddef.h>
#include <stdint.h>

#include "wl/base/base.h"

#ifdef __cplusplus
extern "C" {
#endif

// Splits `text` (`size` bytes, not necessarily terminated) into arguments the way a shell splits
// a command line, minus everything clever: blanks and line ends separate, "double quotes" keep
// blanks inside one argument, and a line whose first non-blank is '#' is a comment. The arguments
// are written terminated, one after another, into `buf` (`buf_size` bytes), and `argv[i]` points
// at each, up to `max_args`. *out_count is how many. WL_ERR_ARG for NULL pointers, WL_ERR_LIMIT
// when the arguments do not fit (`buf` or `max_args`), WL_ERR_FORMAT for an unclosed quote or a
// NUL byte inside the text.
WlResult wl_ps2_split_args(const char *text, size_t size, char *buf, size_t buf_size, char **argv,
                           uint32_t max_args, uint32_t *out_count);

// SYSTEM.CNF (`size` bytes): the program its BOOT2 line names, as the disc reader looks it up
// (`cdrom0:\SLUS_210.59;1` gives `SLUS_210.59`), into `out` (`out_size` bytes, terminated), and
// the line's whole value (`cdrom0:\SLUS_210.59;1`, the guest's argv[0]) into `boot` (`boot_size`).
// WL_ERR_NOT_FOUND without a BOOT2 line, WL_ERR_FORMAT for a value with no program name or with
// a character outside printable ASCII, WL_ERR_LIMIT when a result does not fit.
WlResult wl_ps2_cnf_boot2(const char *cnf, size_t size, char *out, size_t out_size, char *boot, size_t boot_size);

#ifdef __cplusplus
}
#endif

#endif
