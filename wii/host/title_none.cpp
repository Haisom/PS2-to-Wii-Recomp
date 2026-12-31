// SPDX-License-Identifier: MIT
// The generic runner's title: a game's translation as eerecomp wrote it, with nothing written for it by hand
// (host/title.hpp).
#include "host/title.hpp"

namespace ps2wii::title {

const char *name() { return ""; }
const char *display_name() { return ""; }
void start() {}
void report(std::uint32_t) {}
const char *other_program(const std::string &, const std::vector<std::string> &) { return nullptr; }

}
