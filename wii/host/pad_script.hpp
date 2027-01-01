// SPDX-License-Identifier: MIT
// A pad's state frame by frame in a file: what someone played on a Wii (--record-pads) or a script wrote (tools/replay.py), given
// back to the game at the same frames (--pads). With the same save state and --clock a game then goes the same way every time,
// on a console or a PC.
//
//   pads 1
//   <frame> <buttons, hex> <rx> <ry> <lx> <ly>     from that frame on; the frames are the emulated machine's own, which a save
//   <frame> end                                     state goes on counting. Sticks rest at 128.
#pragma once
#include "ps2/system.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace ps2wii {

struct PadRow {
    std::uint64_t frame = 0;
    std::uint16_t buttons = 0;
    std::uint8_t axes[4] = {0x80, 0x80, 0x80, 0x80};  // (rx, ry, lx, ly: ps2::set_pad_axis)
    bool same(const PadRow &o) const { return buttons == o.buttons && axes[0] == o.axes[0] && axes[1] == o.axes[1] && axes[2] == o.axes[2] && axes[3] == o.axes[3]; }
};

// The file as the runtime's scripted presses. False, and why: nothing is added.
inline bool load_pads(const std::string &path, ps2::Options &options, std::string &why) {
    std::FILE *const f = std::fopen(path.c_str(), "r");
    if (!f) {
        why = "not there";
        return false;
    }
    std::vector<PadRow> rows;
    std::uint64_t end = 0;
    char line[128];
    int version = 0;
    bool good = std::fgets(line, sizeof line, f) && std::sscanf(line, "pads %d", &version) == 1 && version == 1;
    if (!good) why = "no pad script";
    for (unsigned n = 2; good && !end && std::fgets(line, sizeof line, f); ++n) {
        unsigned long long frame = 0;
        unsigned buttons = 0, axes[4] = {};
        char word[8] = {};
        const int got = std::sscanf(line, "%llu %x %u %u %u %u", &frame, &buttons, &axes[0], &axes[1], &axes[2], &axes[3]);
        const bool ends = std::sscanf(line, "%llu %7s", &frame, word) == 2 && std::string(word) == "end";
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        if ((!ends && (got != 6 || buttons > 0xFFFFu || axes[0] > 255u || axes[1] > 255u || axes[2] > 255u || axes[3] > 255u)) || (!rows.empty() && frame <= rows.back().frame)) {
            good = false;
            why = "line " + std::to_string(n) + " is not understood";
        } else if (ends) {
            end = frame;
        } else {
            PadRow row;
            row.frame = frame;
            row.buttons = static_cast<std::uint16_t>(buttons);
            for (int k = 0; k < 4; ++k) row.axes[k] = static_cast<std::uint8_t>(axes[k]);
            rows.push_back(row);
        }
    }
    std::fclose(f);
    if (good && (rows.empty() || !end)) {
        good = false;
        why = "it has no end";
    }
    if (!good) return false;
    // (a press of nothing over all of it: the live pad stays out of it where the script rests)
    options.presses.push_back(ps2::Press{rows.front().frame, static_cast<std::uint32_t>(end - rows.front().frame), 0});
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const PadRow &row = rows[i];
        const auto frames = static_cast<std::uint32_t>((i + 1 < rows.size() ? rows[i + 1].frame : end) - row.frame);
        if (row.buttons) options.presses.push_back(ps2::Press{row.frame, frames, row.buttons});
        for (int k = 0; k < 4; ++k)
            if (row.axes[k] != 0x80) options.axis_presses.push_back(ps2::AxisPress{row.frame, frames, k, row.axes[k]});
    }
    return true;
}

class PadRecorder {
public:
    // The pad as the game is given it at `frame` (each frame once, in turn): kept where it changes.
    void frame(const PadRow &now) {
        if (rows_.empty() || !now.same(rows_.back())) rows_.push_back(now);
        last_ = now.frame;
    }
    std::size_t rows() const { return rows_.size(); }
    bool write(const std::string &path) const {
        std::FILE *const f = std::fopen(path.c_str(), "w");
        if (!f) return false;
        std::fprintf(f, "pads 1\n");
        for (const PadRow &r : rows_)
            std::fprintf(f, "%llu %04x %u %u %u %u\n", static_cast<unsigned long long>(r.frame), static_cast<unsigned>(r.buttons), static_cast<unsigned>(r.axes[0]),
                         static_cast<unsigned>(r.axes[1]), static_cast<unsigned>(r.axes[2]), static_cast<unsigned>(r.axes[3]));
        std::fprintf(f, "%llu end\n", static_cast<unsigned long long>(last_ + 1));
        return std::fclose(f) == 0;
    }

private:
    std::vector<PadRow> rows_;
    std::uint64_t last_ = 0;
};

}
