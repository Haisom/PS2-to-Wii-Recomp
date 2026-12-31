#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Branch islands for the translated code's long conditional branches (PowerPC assembly, between the compiler and the assembler).

A conditional branch reaches 32 KB. Where the compiler knows its label is further (a unit's function is over 100 KB, and
what is unlikely lies at its end), it writes the opposite branch around a jump:

        ble 0,$+8
        b .L84          # the unlikely way

so the likely way takes a branch. On the console that is nothing; an emulator's translator (Dolphin's) ends its block at
every branch that is taken, writes the registers it holds back and starts another block: a quarter of the conditional
branches of Tekken 5's hot units were of this kind, and every load and store of the translated code tests its address
with one (ps2/memory.hpp, PS2_NOT_RAM).

This pass makes the pair one conditional branch to an island near by, a jump to the label that stands where nothing
falls through (after the next jump or return of the code itself), so the likely way is a branch that is not taken:

        bgt 0,.Lisland7
        ...
        b .L200         # the code's own
    .Lisland7:
        b .L84

Usage: ppc_islands.py in.s out.s        (wii/CMakeLists.txt runs it as the assembler of the game's units)
"""
import re
import sys

OPPOSITE = {"eq": "ne", "ne": "eq", "lt": "ge", "ge": "lt", "gt": "le", "le": "gt", "nl": "lt", "ng": "gt", "so": "ns", "ns": "so", "un": "nu", "nu": "un"}
HOP = re.compile(r"^\s+b(eq|ne|lt|ge|gt|le|nl|ng|so|ns|un|nu)([+-]?)\s+(\d),\$\+8\s*$")
JUMP = re.compile(r"^\s+b\s+(\S+)\s*$")
# an instruction after which nothing falls through
NO_FALL = re.compile(r"^\s+(b\s+\S+|blr|bctr)\s*$")
INSTRUCTION = re.compile(r"^\s+[a-z]")
# where a function or its section ends: no island may be left for later
BOUNDARY = re.compile(r"^\s+\.(section|text|size|cfi_endproc|subsection|previous|popsection|pushsection)\b")
# an island is put down at the latest this many instructions after the first branch that needs it (a branch reaches
# 8191; the assembler's own long forms and macros are allowed for)
REACH = 5000


def convert(lines):
    out = []
    pending = {}      # label -> island label, in the order they were asked for
    waiting = 0       # instructions written since the oldest pending island was asked for
    islands = 0
    overs = 0
    made = 0

    def put(forced):
        # forced: the code falls through here, so it jumps over the islands
        nonlocal waiting, overs
        if not pending:
            return
        over = f".Lislands_over{overs}"
        if forced:
            overs += 1
            out.append(f"\tb {over}\n")
        for label, island in pending.items():
            out.append(f"{island}:\n")
            out.append(f"\tb {label}\n")
        if forced:
            out.append(f"{over}:\n")
        pending.clear()
        waiting = 0

    i = 0
    n = len(lines)
    falls = True      # whether the last instruction written falls through to what comes next
    while i < n:
        line = lines[i]
        hop = HOP.match(line)
        if hop and i + 1 < n:
            jump = JUMP.match(lines[i + 1])
            if jump:
                label = jump.group(1)
                island = pending.get(label)
                if island is None:
                    island = f".Lisland{islands}"
                    islands += 1
                    pending[label] = island
                hint = {"+": "-", "-": "+", "": "-"}[hop.group(2)]
                out.append(f"\tb{OPPOSITE[hop.group(1)]}{hint} {hop.group(3)},{island}\n")
                made += 1
                waiting += 1
                falls = True
                i += 2
                continue
        if BOUNDARY.match(line):
            put(falls)
            falls = True  # (unknown: a forced set of islands is harmless)
            out.append(line)
            i += 1
            continue
        out.append(line)
        i += 1
        if INSTRUCTION.match(line) and not line.lstrip().startswith("."):
            falls = not NO_FALL.match(line)
            if pending:
                waiting += 1
                if not falls:
                    put(False)
                elif waiting >= REACH:
                    put(True)
    put(falls)
    return out, made


LABEL = re.compile(r"^([.\w$]+):")
BRANCH = re.compile(r"^\s+b(eq|ne|lt|ge|gt|le|nl|ng|so|ns|un|nu)([+-]?)\s+(\d),([.\w$]+)\s*$")
# what a conditional branch is trusted to reach, in bytes (it reaches 32764; directives that take room are not counted)
NEAR = 31000


def relax(lines):
    """The islands move the code between a branch and its label: a branch of the compiler's that was just in reach may
    not be any more (the assembler has no long form of its own). Those few become the hop over a jump again."""
    while True:
        at = {}
        place = []
        pc = 0
        for line in lines:
            place.append(pc)
            label = LABEL.match(line)
            if label:
                at[label.group(1)] = pc
            elif INSTRUCTION.match(line) and not line.lstrip().startswith("."):
                pc += 4 * (1 + line.count("\n\t"))
        changed = False
        out = []
        for line, here in zip(lines, place):
            branch = BRANCH.match(line)
            if branch and branch.group(4) in at and abs(at[branch.group(4)] - here) > NEAR:
                hint = {"+": "-", "-": "+", "": ""}[branch.group(2)]
                out.append(f"\tb{OPPOSITE[branch.group(1)]}{hint} {branch.group(3)},$+8\n\tb {branch.group(4)}\n")
                changed = True
            else:
                out.append(line)
        lines = out
        if not changed:
            return lines


def main():
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    with open(sys.argv[1], errors="surrogateescape") as f:
        lines = f.readlines()
    out, _ = convert(lines)
    out = relax(out)
    with open(sys.argv[2], "w", errors="surrogateescape") as f:
        f.writelines(out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
