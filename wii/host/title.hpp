// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <string>
#include <vector>

// What a title brings of its own to the runner (wii/games/<title>): nothing here knows which game runs.
//
// The runtime and the GX backend are the same for every game; a game's translation is the folder eerecomp wrote
// (PS2_GENERATED). On top of that a title may have code written for it by hand: vector unit programs that stand for
// the compiled ones (ps2/vu.hpp, register_programs), readers of its display lists (dmac.hpp, vif.hpp: the hooks),
// functions of its EE code as host code (ps2/ee_native.hpp, called by the translation where eerecomp's --natives
// list names them). A runner is linked with one title's code: wii/games/<title>/, or host/title_none.cpp, the
// generic runner's, which has none (cmake/Ps2Title.cmake).

namespace ps2wii::title {

// The title's folder under wii/games, "" for the generic runner.
const char *name();
// The game's name for people ("Tekken 5"), as the launcher's screen shows it (host/launcher.h); "" for the generic
// runner, which shows its folder's name instead.
const char *display_name();
// Once, after the generated code, vector unit programs and IOP blocks are registered and before the game's program
// is loaded: the title registers what it has.
void start();
// The program asked to run another executable (ps2/system.hpp, exec_request), which the runner cannot run yet: the
// title's name for it ("Tekken 3"), or nullptr when the title does not know it either. The runner says which program
// it was and stops.
const char *other_program(const std::string &path, const std::vector<std::string> &args);
// For the runner's report with --census, every --report-every vblanks: the title logs what its own code did
// in the `vblanks` since the last call.
void report(std::uint32_t vblanks);

}
