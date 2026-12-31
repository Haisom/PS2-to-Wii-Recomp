#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Disassembles vector unit micro code: a 16 KiB image of VU1's code memory (PS2_VU_STATS writes them, the
runner's vu1 recordings are the same layout), optionally with how often each instruction ran.

  vudis.py <image.bin> [--from ADDR] [--to ADDR] [--stats stats.txt --program NAME] [--hot N]

--stats/--program: stats.txt of PS2_VU_STATS and the program's name there (<address>_<crc>): each line gets its
execution count, and without --from/--to only the instructions that ran are listed (with a gap marker between runs).
"""
import argparse
import struct
import sys

XYZW = "xyzw"


def dest(d):
    return "".join(XYZW[i] for i in range(4) if d & (8 >> i))


def upper(w):
    op = w & 0x3F
    d, ft, fs, fd = (w >> 21) & 15, (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
    ds = dest(d)
    bc = XYZW[w & 3]
    flags = "".join(n for b, n in ((31, "I"), (30, "E"), (29, "M"), (28, "D"), (27, "T")) if (w >> b) & 1)
    flags = (" [" + flags + "]") if flags else ""
    names3 = {0x28: "ADD", 0x29: "MADD", 0x2A: "MUL", 0x2B: "MAX", 0x2C: "SUB", 0x2D: "MSUB", 0x2F: "MINI"}
    q_i = {0x1C: "MULq", 0x1D: "MAXi", 0x1E: "MULi", 0x1F: "MINIi", 0x20: "ADDq", 0x21: "MADDq", 0x22: "ADDi", 0x23: "MADDi",
           0x24: "SUBq", 0x25: "MSUBq", 0x26: "SUBi", 0x27: "MSUBi"}
    if op < 0x1C:
        name = ("ADD", "SUB", "MADD", "MSUB", "MAX", "MINI", "MUL")[op >> 2]
        return f"{name}{bc}.{ds} vf{fd}, vf{fs}, vf{ft}{bc}{flags}"
    if op in q_i:
        return f"{q_i[op]}.{ds} vf{fd}, vf{fs}{flags}"
    if op in names3:
        return f"{names3[op]}.{ds} vf{fd}, vf{fs}, vf{ft}{flags}"
    if op == 0x2E:
        return f"OPMSUB vf{fd}, vf{fs}, vf{ft}{flags}"
    if op >= 0x3C:
        ix = ((w >> 4) & 0x7C) | (w & 3)
        if ix < 0x10:
            name = ("ADDA", "SUBA", "MADDA", "MSUBA")[ix >> 2]
            return f"{name}{bc}.{ds} acc, vf{fs}, vf{ft}{bc}{flags}"
        if 0x10 <= ix <= 0x17:
            name = ("ITOF0", "ITOF4", "ITOF12", "ITOF15", "FTOI0", "FTOI4", "FTOI12", "FTOI15")[ix - 0x10]
            return f"{name}.{ds} vf{ft}, vf{fs}{flags}"
        if 0x18 <= ix <= 0x1B:
            return f"MULA{bc}.{ds} acc, vf{fs}, vf{ft}{bc}{flags}"
        one = {0x1C: "MULAq", 0x1E: "MULAi", 0x20: "ADDAq", 0x21: "MADDAq", 0x22: "ADDAi", 0x23: "MADDAi", 0x24: "SUBAq",
               0x25: "MSUBAq", 0x26: "SUBAi", 0x27: "MSUBAi"}
        if ix in one:
            return f"{one[ix]}.{ds} acc, vf{fs}{flags}"
        two = {0x28: "ADDA", 0x29: "MADDA", 0x2A: "MULA", 0x2C: "SUBA", 0x2D: "MSUBA"}
        if ix in two:
            return f"{two[ix]}.{ds} acc, vf{fs}, vf{ft}{flags}"
        if ix == 0x1D:
            return f"ABS.{ds} vf{ft}, vf{fs}{flags}"
        if ix == 0x1F:
            return f"CLIPw.xyz vf{fs}, vf{ft}w{flags}"
        if ix == 0x2E:
            return f"OPMULA acc, vf{fs}, vf{ft}{flags}"
        if ix == 0x2F:
            return f"NOP{flags}"
    return f"upper?{w:08X}{flags}"


def s11(v):
    v &= 0x7FF
    return v - 0x800 if v & 0x400 else v


def lower(w, pc):
    op = w >> 25
    d, ft, fs, fd = (w >> 21) & 15, (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
    it, is_, id_ = ft & 15, fs & 15, fd & 15
    ds = dest(d)
    imm11 = s11(w)
    target = (pc + 8 + imm11 * 8) & 0x3FFF
    imm15 = ((w >> 10) & 0x7800) | (w & 0x7FF)
    if w == 0x8000033C:
        return "NOP"
    if op == 0x00:
        return f"LQ.{ds} vf{ft}, {imm11}(vi{is_})"
    if op == 0x01:
        return f"SQ.{ds} vf{fs}, {imm11}(vi{it})"
    if op == 0x04:
        return f"ILW.{ds} vi{it}, {imm11}(vi{is_})"
    if op == 0x05:
        return f"ISW.{ds} vi{it}, {imm11}(vi{is_})"
    if op == 0x08:
        return f"IADDIU vi{it}, vi{is_}, {imm15}"
    if op == 0x09:
        return f"ISUBIU vi{it}, vi{is_}, {imm15}"
    flag_ops = {0x10: "FCEQ", 0x11: "FCSET", 0x12: "FCAND", 0x13: "FCOR"}
    if op in flag_ops:
        return f"{flag_ops[op]} vi1, 0x{w & 0xFFFFFF:06X}"
    fs_ops = {0x14: "FSEQ", 0x15: "FSSET", 0x16: "FSAND", 0x17: "FSOR"}
    if op in fs_ops:
        return f"{fs_ops[op]} vi{it}, 0x{((w >> 10) & 0x800) | (w & 0x7FF):03X}"
    fm_ops = {0x18: "FMEQ", 0x1A: "FMAND", 0x1B: "FMOR"}
    if op in fm_ops:
        return f"{fm_ops[op]} vi{it}, vi{is_}"
    if op == 0x1C:
        return f"FCGET vi{it}"
    if op == 0x20:
        return f"B 0x{target:04X}"
    if op == 0x21:
        return f"BAL vi{it}, 0x{target:04X}"
    if op == 0x24:
        return f"JR vi{is_}"
    if op == 0x25:
        return f"JALR vi{it}, vi{is_}"
    branches = {0x28: "IBEQ", 0x29: "IBNE"}
    if op in branches:
        return f"{branches[op]} vi{it}, vi{is_}, 0x{target:04X}"
    branches1 = {0x2C: "IBLTZ", 0x2D: "IBGTZ", 0x2E: "IBLEZ", 0x2F: "IBGEZ"}
    if op in branches1:
        return f"{branches1[op]} vi{is_}, 0x{target:04X}"
    if op == 0x40:
        fn = w & 0x3F
        if fn == 0x30:
            return f"IADD vi{id_}, vi{is_}, vi{it}"
        if fn == 0x31:
            return f"ISUB vi{id_}, vi{is_}, vi{it}"
        if fn == 0x32:
            imm5 = fd - 32 if fd & 16 else fd
            return f"IADDI vi{it}, vi{is_}, {imm5}"
        if fn == 0x34:
            return f"IAND vi{id_}, vi{is_}, vi{it}"
        if fn == 0x35:
            return f"IOR vi{id_}, vi{is_}, vi{it}"
        if fn >= 0x3C:
            ix = ((w >> 4) & 0x7C) | (w & 3)
            fsf, ftf = XYZW[(w >> 21) & 3], XYZW[(w >> 23) & 3]
            table = {
                0x30: f"MOVE.{ds} vf{ft}, vf{fs}", 0x31: f"MR32.{ds} vf{ft}, vf{fs}", 0x34: f"LQI.{ds} vf{ft}, (vi{is_}++)",
                0x35: f"SQI.{ds} vf{fs}, (vi{it}++)", 0x36: f"LQD.{ds} vf{ft}, (--vi{is_})", 0x37: f"SQD.{ds} vf{fs}, (--vi{it})",
                0x38: f"DIV Q, vf{fs}{fsf}, vf{ft}{ftf}", 0x39: f"SQRT Q, vf{ft}{ftf}", 0x3A: f"RSQRT Q, vf{fs}{fsf}, vf{ft}{ftf}",
                0x3B: "WAITQ", 0x3C: f"MTIR vi{it}, vf{fs}{fsf}", 0x3D: f"MFIR.{ds} vf{ft}, vi{is_}",
                0x3E: f"ILWR.{ds} vi{it}, (vi{is_})", 0x3F: f"ISWR.{ds} vi{it}, (vi{is_})", 0x40: f"RNEXT.{ds} vf{ft}, R",
                0x41: f"RGET.{ds} vf{ft}, R", 0x42: f"RINIT R, vf{fs}{fsf}", 0x43: f"RXOR R, vf{fs}{fsf}", 0x64: f"MFP.{ds} vf{ft}, P",
                0x68: f"XTOP vi{it}", 0x69: f"XITOP vi{it}", 0x6C: f"XGKICK vi{is_}", 0x70: f"ESADD P, vf{fs}",
                0x71: f"ERSADD P, vf{fs}", 0x72: f"ELENG P, vf{fs}", 0x73: f"ERLENG P, vf{fs}", 0x74: f"EATANxy P, vf{fs}",
                0x75: f"EATANxz P, vf{fs}", 0x76: f"ESUM P, vf{fs}", 0x78: f"ESQRT P, vf{fs}{fsf}", 0x79: f"ERSQRT P, vf{fs}{fsf}",
                0x7A: f"ERCPR P, vf{fs}{fsf}", 0x7B: "WAITP", 0x7C: f"ESIN P, vf{fs}{fsf}", 0x7D: f"EATAN P, vf{fs}{fsf}",
                0x7E: f"EEXP P, vf{fs}{fsf}",
            }
            if ix in table:
                return table[ix]
    return f"lower?{w:08X}"


def read_stats(path, program):
    hits = {}
    on = False
    for line in open(path):
        if line.startswith("program "):
            on = line.split()[1] == program
        elif on and line.startswith("  pc "):
            _, pc, n = line.split()
            hits[int(pc, 16)] = int(n)
    return hits


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--from", dest="first", type=lambda s: int(s, 16), default=None)
    ap.add_argument("--to", dest="last", type=lambda s: int(s, 16), default=None)
    ap.add_argument("--stats")
    ap.add_argument("--program")
    args = ap.parse_args()
    code = open(args.image, "rb").read()
    hits = read_stats(args.stats, args.program) if args.stats and args.program else {}
    only_run = bool(hits) and args.first is None and args.last is None
    first = args.first if args.first is not None else 0
    last = args.last if args.last is not None else len(code) - 8
    gap = False
    for pc in range(first, min(last, len(code) - 8) + 1, 8):
        lo, hi = struct.unpack_from("<II", code, pc)
        n = hits.get(pc, 0)
        if only_run and not n:
            gap = True
            continue
        if gap:
            print("        ...")
            gap = False
        count = f"{n:9d} " if hits else ""
        if hi & 0x80000000:
            f = struct.unpack("<f", struct.pack("<I", lo))[0]
            low = f"LOI {f:g} (0x{lo:08X})"
        else:
            low = lower(lo, pc)
        print(f"{count}{pc:04X}: {upper(hi):44s} | {low}")


if __name__ == "__main__":
    sys.exit(main())
