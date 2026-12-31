#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Finds a PS2 game's vector unit micro programs in its files, without running it, and writes them as the code memory
images the runtime records (PS2_VU_RECORD / PS2_VU0_RECORD): <out>/vu1/<key>_<entry>.bin (16384 bytes) and
<out>/vu0/<key>_<entry>.bin (4096 bytes), for `vurecomp <out>/vu1 <gen> --vu0-dir <out>/vu0 --fast`.

  vu_static.py [options] FILE[@BASE] ...     scan files, write images
  vu_static.py --iso DISC.iso [--iso-files]  scan a disc image for MPG packets and bare micro code, by file

FILE is any binary: an ELF (its segments give the addresses), a memory image (@BASE: the address of its first byte;
a name that starts with eight hex digits and '_' is taken as the base too), or raw data (an archive entry; its
addresses are its offsets). All inputs with addresses share one address space, so code in one file can point at micro
code in another.

What is found, and how sure it is:
  * MPG commands (VIF 0x4A) whose payload is valid micro code, in VIF streams (with DMA tags between them): the load
    address and the code are exact ("mpg"). MSCAL/MSCALF/MSCNT behind them give entries.
  * Bare micro code (runs of valid upper/lower pairs, NOPs, ending in an E bit or a jump): games that build the MPG tags
    at run time keep their programs like this. Its load address comes from the main processor's code:
      - calls to an uploader (a function that builds MPG tags, lui 0x4A00, or one calling such a function) with a
        pointer into the micro code, a size or end pointer and a small constant in the argument registers ("call");
      - an uploader that names the code and the address itself ("body");
      - otherwise the block is placed at the addresses the uploaders use (--place; "guess").
    (label - start) >> 3 computed by the main processor names an entry of the block that starts at `start` ("rel").
The key of an entry depends only on the pairs reachable from it (runtime/include/ps2/vu_ops.hpp reachable() and
program_key() for VU0, program_key_moved() for VU1, reproduced here bit for bit), so a program that stays inside its block gets the same key whatever else
is resident; the report marks the entries whose code reaches outside their block ("escapes").
"""
import argparse
import bisect
import os
import re
import struct
import sys
from collections import defaultdict

VU1_SIZE, VU0_SIZE = 16384, 4096

# ---------------------------------------------------------------------------------------------------------------------
# The runtime's program key (runtime/include/ps2/vu_ops.hpp: is_branch :142, branch_target :158, reachable :163,
# program_key :616).


def is_branch(lo):
    op = lo >> 25
    return op in (0x20, 0x21, 0x24, 0x25) or (0x28 <= op <= 0x2F and op not in (0x2A, 0x2B))


def reachable(code, mask, entry):
    seen = bytearray((mask + 1) // 8)
    work = [entry & mask]
    out = []
    while work:
        pc = work.pop()
        stop_after = -1
        for _ in range(4096):
            if seen[pc >> 3]:
                break
            seen[pc >> 3] = 1
            out.append(pc)
            if stop_after == 0:
                break
            if stop_after > 0:
                stop_after -= 1
            lo, hi = struct.unpack_from('<II', code, pc)
            if hi & 0x40000000:
                stop_after = 0
            if not (hi & 0x80000000) and is_branch(lo):
                op = lo >> 25
                if op not in (0x24, 0x25):
                    imm = ((lo & 0x7FF) ^ 0x400) - 0x400
                    work.append((pc + 8 + imm * 8) & mask)
                if op in (0x21, 0x25):
                    work.append((pc + 16) & mask)
                if op in (0x20, 0x21, 0x24, 0x25):
                    stop_after = 0
            pc = (pc + 8) & mask
    out.sort()
    return out


def program_key(code, pcs, entry):
    h = 0xCBF29CE484222325 ^ entry
    for pc in pcs:
        lo, hi = struct.unpack_from('<II', code, pc)
        for v in (pc, lo, hi):
            for i in range(4):
                h ^= (v >> (i * 8)) & 0xFF
                h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def program_key_moved(code, pcs, entry, mask):
    """A VU1 program's key: every pair counts with its distance from the entry, so a copy of the same code at another
    address has the same key (vu_ops.hpp, program_key_moved)."""
    h = 0xCBF29CE484222325 ^ 0x4D4F564544
    first = bisect.bisect_left(pcs, entry & mask)
    for pc in pcs[first:] + pcs[:first]:
        lo, hi = struct.unpack_from('<II', code, pc)
        for v in ((pc - entry) & mask, lo, hi):
            for i in range(4):
                h ^= (v >> (i * 8)) & 0xFF
                h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def branch_in_delay_slot(code, mask, pc):
    lo, hi = struct.unpack_from('<II', code, pc & mask)
    nlo, nhi = struct.unpack_from('<II', code, (pc + 8) & mask)
    return not (hi & 0x80000000) and is_branch(lo) and not (nhi & 0x80000000) and is_branch(nlo)


# ---------------------------------------------------------------------------------------------------------------------
# Micro code validity: the opcodes the runtime's interpreter knows (runtime/src/vu_micro.cpp).

LOWER_MAJOR = frozenset((0x00, 0x01, 0x04, 0x05, 0x08, 0x09, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x1A,
                         0x1B, 0x1C, 0x20, 0x21, 0x24, 0x25, 0x28, 0x29, 0x2C, 0x2D, 0x2E, 0x2F, 0x40))
LOWER_SPECIAL1 = frozenset((0x30, 0x31, 0x32, 0x34, 0x35))
LOWER_SPECIAL2 = frozenset((0x30, 0x31, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41,
                            0x42, 0x43, 0x64, 0x68, 0x69, 0x6C, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x78, 0x79, 0x7A,
                            0x7B, 0x7C, 0x7D, 0x7E))
UPPER_NOP, LOWER_NOP = 0x000002FF, 0x8000033C
NOP_PAIR = struct.pack('<II', LOWER_NOP, UPPER_NOP)
E_NOP_BYTES = struct.pack('<I', UPPER_NOP | 0x40000000)


def upper_ok(hi):
    if (hi >> 25) & 3:
        return False
    if not (hi >> 21) & 15 and (hi & 0x01FFFFFF) != UPPER_NOP:
        return False  # no lanes written: an assembler writes NOP for that (data with zeros there is common)
    op = hi & 63
    if op < 0x3C:
        return not 0x30 <= op <= 0x3B
    ix = ((hi >> 6) & 31) * 4 + (hi & 3)
    return ix <= 0x2F and ix != 0x2B


def lower_ok(lo):
    op = lo >> 25
    if op not in LOWER_MAJOR:
        return False
    if op == 0x40:
        f = lo & 63
        if f < 0x3C:
            return f in LOWER_SPECIAL1
        return (((lo >> 6) & 31) * 4 + (lo & 3)) in LOWER_SPECIAL2
    return True


def pair_ok(lo, hi):
    if lo == 0 and hi == 0:
        return False  # a zero pair (ADDx with no lanes, LQ with no lanes) is padding, never assembled code
    return upper_ok(hi) and (bool(hi & 0x80000000) or lower_ok(lo))


def lower_op(lo, hi):
    return -1 if hi & 0x80000000 else lo >> 25


def lower_special(lo, hi):
    if hi & 0x80000000 or lo >> 25 != 0x40 or (lo & 0x3C) != 0x3C:
        return -1
    return ((lo >> 6) & 31) * 4 + (lo & 3)


def terminator(lo, hi):
    """The pair ends a run of code (with its delay slot): an E bit, B, JR."""
    return bool(hi & 0x40000000) or lower_op(lo, hi) in (0x20, 0x24)


# ---------------------------------------------------------------------------------------------------------------------
# Inputs and their addresses


class Input:
    def __init__(self, path, base=None):
        self.path = path
        self.name = os.path.basename(path)
        with open(path, 'rb') as f:
            self.data = f.read()
        self.segments = []  # (offset, address, size, executable)
        self.kind = 'raw'
        if self.data[:4] == b'\x7fELF' and self.data[4] == 1 and self.data[5] == 1:
            self.kind = 'elf'
            phoff, = struct.unpack_from('<I', self.data, 28)
            phentsize, phnum = struct.unpack_from('<HH', self.data, 42)
            for i in range(phnum):
                p_type, p_offset, p_vaddr, _, p_filesz, _, p_flags, _ = struct.unpack_from('<8I', self.data, phoff + i * phentsize)
                if p_type == 1 and p_filesz:
                    self.segments.append((p_offset, p_vaddr, p_filesz, bool(p_flags & 1)))
        if not self.segments:
            if base is None:
                m = re.match(r'([0-9A-Fa-f]{8})_', self.name)
                if m:
                    base = int(m.group(1), 16)
            if base is not None:
                self.kind = 'image'
                self.segments.append((0, base, len(self.data), True))
            else:
                self.segments.append((0, 0, len(self.data), True))
        self.space = 'ee' if self.kind != 'raw' else 'file:' + self.path

    def addr(self, off):
        for o, a, s, _ in self.segments:
            if o <= off < o + s:
                return a + off - o
        return None

    def off(self, addr):
        for o, a, s, _ in self.segments:
            if a <= addr < a + s:
                return o + addr - a
        return None


# ---------------------------------------------------------------------------------------------------------------------
# Bare micro code


class Region:
    """A run of valid micro code pairs in a file (short runs of zero pairs, the padding between linked pieces, inside)."""

    def __init__(self, inp, start, end):
        self.inp, self.start, self.end = inp, start, end  # file offsets, 8-byte pairs
        self.starts = set()  # program start positions: region start, after a jump's or E bit's delay slot, after padding
        self.e_starts = set()  # after an E bit's delay slot
        self.after_pad = set()  # after zero padding
        self.xgkick = False
        d = inp.data
        prev_term = prev2_term = False
        prev_e = prev2_e = False
        pad = False
        nops = code = 0
        self.terms = 0
        for o in range(start, end, 8):
            lo, hi = struct.unpack_from('<II', d, o)
            if lo == 0 and hi == 0:
                pad = True
                prev_term = prev2_term = prev_e = prev2_e = False
                continue
            code += 1
            if o == start or prev2_term or pad:
                self.starts.add(o)
            if pad:
                self.after_pad.add(o)
            if prev2_e:
                self.e_starts.add(o)
            pad = False
            t = terminator(lo, hi)
            self.terms += t
            prev2_term, prev_term = prev_term, t
            prev2_e, prev_e = prev_e, bool(hi & 0x40000000)
            nops += (hi & 0x07FFFFFF) == UPPER_NOP
            nops += not (hi & 0x80000000) and lo == LOWER_NOP
            if lower_special(lo, hi) == 0x6C:
                self.xgkick = True
        self.pairs = (end - start) // 8
        self.nop_ratio = nops / (2.0 * max(1, code))
        if code >= 16 and self.nop_ratio >= 0.15 and self.terms:
            self.confidence = 'high'
        elif code >= 6 and self.nop_ratio >= 0.10 and self.terms:
            self.confidence = 'medium'
        else:
            self.confidence = 'low'

    def __repr__(self):
        return '%s[%X:%X]' % (self.inp.name, self.start, self.end)


MAX_PAD = 16  # pairs of zeros between two pieces of one region (alignment to 128 bytes)


def find_regions(inp, skip=(), thorough=False):
    """Runs of valid pairs (both word phases), each trimmed to end after its last terminator's delay slot, joined
    across short zero padding."""
    d = inp.data
    if not thorough and NOP_PAIR not in d and E_NOP_BYTES not in d:
        return []  # assembled micro code has upper NOPs everywhere; this saves walking every pair of large data files
    n = len(d) // 4
    words = struct.unpack_from('<%dI' % n, d)
    regions = []
    for phase in (0, 1):
        runs = []
        run = None
        for i in range(phase, n - 1, 2):
            ok = pair_ok(words[i], words[i + 1])
            if ok and run is None:
                run = i
            elif not ok and run is not None:
                runs.append((run * 4, i * 4))
                run = None
        if run is not None:
            runs.append((run * 4, (n - 1 - ((n - 1 - phase) & 1)) * 4))
        trimmed = []
        for s, e in runs:
            last = None
            for o in range(e - 8, s - 8, -8):
                lo, hi = struct.unpack_from('<II', d, o)
                if terminator(lo, hi):
                    last = o
                    break
            if last is None or (last + 16 - s) // 8 < 4:
                continue
            trimmed.append((s, min(e, last + 16)))
        joined = []
        for s, e in trimmed:
            if joined and s - joined[-1][1] <= MAX_PAD * 8 and not d[joined[-1][1]:s].strip(b'\0'):
                joined[-1] = (joined[-1][0], e)
            else:
                joined.append((s, e))
        for s, e in joined:
            if any(a <= s < b for a, b in skip):
                continue
            r = Region(inp, s, e)
            if r.confidence != 'low':
                regions.append(r)
    # overlapping runs of the two phases: keep the longer
    regions.sort(key=lambda r: -r.pairs)
    kept = []
    for r in regions:
        if all(r.end <= k.start or r.start >= k.end for k in kept):
            kept.append(r)
    kept.sort(key=lambda r: r.start)
    return kept


# ---------------------------------------------------------------------------------------------------------------------
# VIF streams with MPG

VIF_FIXED = {0x00: 0, 0x01: 0, 0x02: 0, 0x03: 0, 0x04: 0, 0x05: 0, 0x06: 0, 0x07: 0, 0x10: 0, 0x11: 0, 0x13: 0, 0x14: 0,
             0x15: 0, 0x17: 0, 0x20: 1, 0x30: 4, 0x31: 4}


def vif_words(cmd, wl_cl):
    op = (cmd >> 24) & 0x7F
    num = (cmd >> 16) & 0xFF
    imm = cmd & 0xFFFF
    if op in VIF_FIXED:
        return VIF_FIXED[op]
    if op == 0x4A:
        return (num or 256) * 2
    if op in (0x50, 0x51):
        return (imm or 0x10000) * 4
    if (op & 0x60) == 0x60:
        vn, vl = (op >> 2) & 3, op & 3
        n = num or 256
        wl, cl = wl_cl
        if wl > cl and cl:
            n = cl * (n // wl) + min(n % wl, cl)
        bits = (32 >> vl) * (vn + 1)
        return (bits * n + 31) // 32
    return None


def is_dma_tag(lo, hi):
    """A plausible DMA tag (low 64 bits): ID in bits 28-30, QWC, ADDR; the reserved bits are zero."""
    return (lo & 0x03FF0000) == 0 and (hi & 0x0000000F) == 0


class Mpg:
    def __init__(self, inp, off, cmd):
        self.inp, self.off, self.cmd = inp, off, cmd
        self.count = ((cmd >> 16) & 0xFF) or 256
        self.addr = cmd & 0xFFFF  # pairs
        self.data_off = off + 4
        self.size = self.count * 8
        self.context = ''
        self.entries = []  # MSCAL/MSCALF/MSCNT seen behind it in its stream (pair addresses; MSCNT: None)
        self.stream = None
        self.confidence = 'medium'

    def code(self):
        return self.inp.data[self.data_off:self.data_off + self.size]


LUI_MPG_RE = re.compile(rb'[\x00-\xff][\x4a\xca][\x00-\x1f]\x3c', re.S)  # lui rX, 0x4A..: little endian
MPG_RE = re.compile(rb'[\x00-\xff][\x00-\x07][\x00-\xff][\x4a\xca]', re.S)


def validate_mpg_payload(data, off, count):
    """Every pair valid or zero, most of them valid; returns (ok, valid pairs)."""
    end = off + count * 8
    if end > len(data):
        return False, 0
    valid = zero = 0
    for o in range(off, end, 8):
        lo, hi = struct.unpack_from('<II', data, o)
        if lo == 0 and hi == 0:
            zero += 1
        elif pair_ok(lo, hi):
            valid += 1
        else:
            return False, valid
    return valid >= max(2, count // 2), valid


VIF_PLAIN = frozenset((0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x10, 0x11, 0x13))


def vif_context_before(data, off):
    """What precedes a VIF code: other VIF codes without data (NOP, FLUSH*, STCYCL, ITOP...), a DMA tag whose upper
    half carries the VIF codes (the code at word 3 of a quadword, the tag in words 0-1)."""
    notes = []

    def plain(o):
        w, = struct.unpack_from('<I', data, o)
        op = (w >> 24) & 0x7F
        return op in VIF_PLAIN and (op == 0x01 or not (w & 0x00FF0000))
    if off % 16 == 12 and off >= 12:
        lo, hi = struct.unpack_from('<II', data, off - 12)
        if is_dma_tag(lo, hi):
            notes.append('dmatag')
        if plain(off - 4):
            notes.append('vif')
    else:
        o = off - 4
        while o >= 0 and off - o <= 12 and plain(o):
            notes.append('vif')
            o -= 4
    return sorted(set(notes))


def find_mpgs(inp):
    d = inp.data
    out = []
    for m in MPG_RE.finditer(d):
        off = m.start()
        if off & 3:
            continue
        cmd, = struct.unpack_from('<I', d, off)
        count = ((cmd >> 16) & 0xFF) or 256
        addr = cmd & 0xFFFF
        if addr * 8 + count * 8 > VU1_SIZE:
            continue
        ok, valid = validate_mpg_payload(d, off + 4, count)
        if not ok:
            continue
        ctx = vif_context_before(d, off)
        if not ctx and count < 8:
            continue  # a few pairs behind a 0x4A byte with nothing VIF-like before them: chance (a disc's data has many)
        mp = Mpg(inp, off, cmd)
        mp.context = ','.join(ctx) or '-'
        mp.confidence = 'high' if ctx and valid == count else 'medium'
        out.append(mp)
    # streams: follow the VIF codes behind each MPG and group MPGs of one stream
    by_off = {m.off: m for m in out}
    consumed = set()
    streams = []
    for m in out:
        if m.off in consumed:
            continue
        stream = [m]
        consumed.add(m.off)
        entries = []
        o = m.data_off + m.size
        wl_cl = (1, 1)
        steps = 0
        while o + 4 <= len(d) and steps < 4096:
            steps += 1
            w, = struct.unpack_from('<I', d, o)
            op = (w >> 24) & 0x7F
            if o in by_off:
                nm = by_off[o]
                stream.append(nm)
                consumed.add(o)
                o = nm.data_off + nm.size
                continue
            if op in (0x14, 0x15):
                entries.append(w & 0xFFFF)
            elif op == 0x17:
                entries.append(None)
            elif op == 0x01:
                wl_cl = ((w >> 8) & 0xFF, w & 0xFF)
            n = vif_words(w, wl_cl)
            if n is None or (op == 0x4A):
                # a DMA tag between VIF codes (the low half of a qword; its high half carries VIF codes)
                if o % 16 == 0 and o + 8 <= len(d):
                    lo, hi = struct.unpack_from('<II', d, o)
                    if is_dma_tag(lo, hi) and lo & 0xFFFF:
                        o += 8
                        continue
                break
            if op in (0x00,) and w != 0 and (w & 0x00FFFFFF):
                break
            o += 4 + n * 4
        for x in stream:
            x.entries = entries
            x.stream = stream
        streams.append(stream)
    return out, streams


# ---------------------------------------------------------------------------------------------------------------------
# The main processor's code: constants (lui/addiu/ori), uploader functions and their calls

ARG_REGS = (4, 5, 6, 7, 8, 9, 10, 11)
CALLER_SAVED = (1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 24, 25, 31)


class EeScan:
    def __init__(self):
        self.mpg_sites = []  # (input, offset, function start address)
        self.calls = []  # (site address, target, {reg: (value, tag)}, function start)
        self.consts = defaultdict(list)  # function start -> [(value, tag, site address)]
        self.rel = []  # (A, B, site): (A - B) >> 3
        self.diffs = []  # (A, B, site): A - B (a size)
        self.mscal = []  # (pair address, site)
        self.ptr_sites = defaultdict(list)  # value -> sites (lui pairs)
        self.funcs = set()
        self.cmp_imms = defaultdict(set)  # function -> immediates of slti/sltiu (loop limits, the 256-pair MPG chunk)
        self.mpg_or = defaultdict(set)  # function -> constants OR'd into an MPG command word (its load address)


def dest_reg(w):
    op = w >> 26
    if op == 0:
        f = w & 63
        if f in (0x08,):  # jr
            return None
        if f in (0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F):  # mult/div... write HI/LO (or rd on the R5900)
            return (w >> 11) & 31 or None
        return (w >> 11) & 31
    if op in (0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x18, 0x19, 0x1A, 0x1B, 0x1E, 0x20, 0x21, 0x22, 0x23, 0x24,
              0x25, 0x26, 0x27, 0x37):
        return (w >> 16) & 31
    if op == 0x1C:
        return (w >> 11) & 31
    if op in (0x10, 0x11, 0x12) and ((w >> 21) & 31) in (0, 1, 2):
        return (w >> 16) & 31
    if op == 0x03:
        return 31
    return None


COMMON_OPS = frozenset((0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0F, 0x14, 0x15, 0x19, 0x1C, 0x1E,
                        0x1F, 0x20, 0x21, 0x23, 0x24, 0x25, 0x28, 0x29, 0x2B, 0x31, 0x37, 0x39, 0x3F, 0x11, 0x12))


def looks_like_code(words, i, radius=12):
    """Most words around i are common R5900 instructions (not data that happens to hold a lui), and a return follows."""
    lo, hi = max(0, i - radius), min(len(words), i + radius + 1)
    good = sum(1 for w in words[lo:hi] if w >> 26 in COMMON_OPS and (w >> 26 or (w & 63) not in (0x05, 0x0E, 0x15, 0x28, 0x29, 0x33, 0x35, 0x37, 0x39, 0x3D)))
    if good * 4 < (hi - lo) * 3:
        return False
    return any(w == 0x03E00008 for w in words[i:i + 1024])


def raw_has_uploader(d):
    """Raw data holds main processor code that builds MPG commands (a lui 0x4A.. among instructions)."""
    for m in LUI_MPG_RE.finditer(d):
        o = m.start()
        if o % 4:
            continue
        lo = max(0, o - 48)
        hi = min(len(d) & ~3, o + 4096)
        lo -= lo % 4
        words = struct.unpack_from('<%dI' % ((hi - lo) // 4), d, lo)
        if looks_like_code(words, (o - lo) // 4):
            return True
    return False


def sweep_ee(inp, ranges, scan, skip):
    """A linear sweep of the code in [ranges] (file offsets), tracking constants in registers."""
    d = inp.data
    # the ranges without the micro code in them
    pieces = []
    for r0, r1 in ranges:
        r0 = (r0 + 3) & ~3
        for a, b in sorted(skip):
            if b <= r0 or a >= r1:
                continue
            if a > r0:
                pieces.append((r0, a & ~3))
            r0 = max(r0, (b + 3) & ~3)
        if r1 - r0 >= 4:
            pieces.append((r0, r1))
    funcs = scan.funcs
    for r0, r1 in pieces:
        n = (r1 - r0) // 4
        if n <= 0:
            continue
        words = struct.unpack_from('<%dI' % n, d, r0)
        regs = {}
        origin = {}  # register -> immediates that were OR'd or added into its (unknown) value
        a0 = inp.addr(r0)
        func = a0
        pending_call = None  # (site, target) the delay slot of which runs next
        pending_return = False
        for i, w in enumerate(words):
            off = r0 + i * 4
            a = a0 + i * 4
            if a in funcs:
                func = a
                regs = {}
                origin = {}
            op = w >> 26
            rs, rt, rd = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
            imm = w & 0xFFFF
            simm = imm - 0x10000 if imm & 0x8000 else imm
            newval = None
            neworigin = None
            dst = dest_reg(w)
            if op in (0x0A, 0x0B):
                scan.cmp_imms[func].add(imm)
            if op == 0x0F:  # lui
                newval = ((imm << 16) & 0xFFFFFFFF, 'hi')
                if (imm >> 8) & 0x7F == 0x4A and looks_like_code(words, i):
                    scan.mpg_sites.append((inp, off, func))
            elif op in (0x09, 0x19, 0x08, 0x18):  # addiu/daddiu/addi/daddi
                if rs == 0:
                    newval = (simm & 0xFFFFFFFF, 'imm')
                elif rs in regs:
                    v, t = regs[rs]
                    newval = ((v + simm) & 0xFFFFFFFF, 'ptr' if t == 'hi' else t)
            elif op == 0x0D:  # ori
                if rs == 0:
                    newval = (imm, 'imm')
                elif rs in regs:
                    v, t = regs[rs]
                    newval = (v | imm, 'ptr' if t == 'hi' else t)
            elif op == 0:
                f = w & 63
                if f in (0x21, 0x2D, 0x25, 0x20, 0x2C):  # addu/daddu/or/add/dadd
                    if rs == 0 and rt == 0:
                        newval = (0, 'imm')
                    elif rt == 0 and rs in regs:
                        newval = regs[rs]
                    elif rs == 0 and rt in regs:
                        newval = regs[rt]
                    elif f == 0x25 and rs in regs and rt in regs:
                        newval = (regs[rs][0] | regs[rt][0], 'or')
                    if newval is None and rs and rt:
                        def org(r):
                            if r in regs:
                                v, t = regs[r]
                                return frozenset((v,)) if t == 'imm' else frozenset()
                            return origin.get(r, frozenset())

                        def is_mpg(r):
                            return r in regs and regs[r][1] == 'hi' and (regs[r][0] >> 24) & 0x7F == 0x4A
                        if is_mpg(rs):
                            scan.mpg_or[func] |= org(rt)
                        elif is_mpg(rt):
                            scan.mpg_or[func] |= org(rs)
                        neworigin = org(rs) | org(rt)
                elif f in (0x23, 0x2F, 0x22, 0x2E) and rs in regs and rt in regs:  # subu/dsubu/sub/dsub
                    A, B = regs[rs][0], regs[rt][0]
                    newval = ((A - B) & 0xFFFFFFFF, ('diff', A, B, a))
                    scan.diffs.append((A, B, a))
                elif f in (0x00, 0x02, 0x03, 0x38, 0x3A, 0x3B) and rt in regs and rd:
                    v, t = regs[rt]
                    sa = (w >> 6) & 31
                    if f in (0x00, 0x38):
                        newval = ((v << sa) & 0xFFFFFFFF, 'shift')
                    else:
                        newval = (v >> sa, 'shift')
                        if isinstance(t, tuple) and t[0] == 'diff' and sa == 3:
                            scan.rel.append((t[1], t[2], a))
                elif f == 0x08 and rs == 31:
                    pending_return = True
                elif f == 0x09:
                    pending_call = (a, None)
            if op == 0x03:
                pending_call = (a, ((a + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2))
            # apply the write
            if dst:
                if neworigin:
                    origin[dst] = neworigin
                else:
                    origin.pop(dst, None)
                if newval is not None:
                    regs[dst] = newval
                    v, t = newval
                    if t in ('ptr', 'or') or (t == 'imm' and v >= 0x10000):
                        scan.consts[func].append((v, 'ptr', a))
                    elif t == 'imm':
                        scan.consts[func].append((v, 'imm', a))
                    top = (v >> 24) & 0x7F
                    if top in (0x14, 0x15, 0x17) and (v >> 16) & 0xFF == 0 and t in ('ptr', 'or') and 0 < v & 0xFFFF < 0x800:
                        scan.mscal.append((v & 0xFFFF, a))
                else:
                    regs.pop(dst, None)
            # the delay slot of a call or return is this instruction when the flag was set before it
            if pending_call and pending_call[0] != a:
                site, target = pending_call
                if target is not None:
                    scan.calls.append((site, target, {r: regs[r] for r in ARG_REGS if r in regs}, func))
                for r in CALLER_SAVED:
                    regs.pop(r, None)
                pending_call = None
            if pending_return and not (op == 0 and (w & 63) == 0x08):
                regs = {}
                origin = {}
                pending_return = False


# ---------------------------------------------------------------------------------------------------------------------
# Blocks, placements and images


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('inputs', nargs='*', help='FILE[@BASE]')
    ap.add_argument('-o', '--out', help='output folder (vu1/ and vu0/ are made in it)')
    ap.add_argument('--place', choices=('known', 'primary', 'all'), default='primary',
                    help='blocks with no known load address: not at all (known), at the addresses the uploaders themselves '
                         'name (primary, default), or at every address an uploader is seen with (all)')
    ap.add_argument('--load', action='append', default=[], help='extra load address (bytes, VU1) for blocks with no known one')
    ap.add_argument('--wide', action='store_true', help='also take every pair after a jump or E bit (+ delay slot) and every BAL '
                                                         'target as an entry (for kernels that dispatch with JALR through tables)')
    ap.add_argument('--bal', action='store_true', help='also take every BAL target as an entry (a subroutine of a kernel that '
                                                        'the host may start as a program of its own), without the rest of --wide')
    ap.add_argument('--no-derived', action='store_true', help='leave BAL/JALR return sites to vurecomp')
    ap.add_argument('--min-confidence', choices=('medium', 'high'), default='medium')
    ap.add_argument('--thorough', action='store_true', help='look for bare micro code in files without upper NOPs too (slow)')
    ap.add_argument('--quiet-empty', action='store_true', help='leave files with nothing found out of the report')
    ap.add_argument('--compare', help='a folder of recorded images (vu1/ and vu0/ or <key>_<entry>.bin) to compare the keys with')
    ap.add_argument('--iso', help='scan a disc image (ISO 9660) by file for MPG packets and bare micro code')
    ap.add_argument('-v', '--verbose', action='store_true')
    args = ap.parse_args()
    if args.iso:
        return scan_iso(args.iso)
    if not args.inputs:
        ap.error('no inputs')
    specs = []
    for spec in args.inputs:
        base = None
        m = re.match(r'(.*)@(0x[0-9A-Fa-f]+|[0-9]+)$', spec)
        if m and not os.path.exists(spec):
            spec, base = m.group(1), int(m.group(2), 0)
        if os.path.isdir(spec):
            for root, dirs, files in os.walk(spec):
                dirs.sort()
                for f in sorted(files):
                    specs.append((os.path.join(root, f), None))
        else:
            specs.append((spec, base))
    inputs = []

    report = []
    say = report.append

    # 1. MPG packets and bare micro code
    all_mpgs = []
    regions = []
    for path, base in specs:
        inp = Input(path, base)
        inputs.append(inp)
        mpgs, streams = find_mpgs(inp)
        all_mpgs.extend(mpgs)
        mp_ranges = [(m.data_off, m.data_off + m.size) for m in mpgs]
        # raw data is read as main processor code only when it holds a lui of an MPG command
        inp.sweep = inp.kind != 'raw' or raw_has_uploader(inp.data)
        multi = len(specs) > 1
        regs = [r for r in find_regions(inp, skip=mp_ranges, thorough=args.thorough)
                if args.min_confidence == 'medium' or r.confidence == 'high']
        regions.extend(regs)
        if not inp.sweep and not mpgs and not regs:
            inp.data = b''  # nothing in it for us: let it go
        if args.quiet_empty and not mpgs and not regs:
            continue
        say('== %s (%s, %d bytes%s)' % (inp.path if multi else inp.name, inp.kind, len(inp.data),
                                       ', base %08X' % inp.segments[0][1] if inp.kind == 'image' else ''))
        say('  MPG commands: %d in %d streams' % (len(mpgs), len(streams)))
        for m in mpgs:
            say('    MPG @%06X -> %04X, %d pairs (%04X-%04X) [%s, %s]%s' % (
                m.off, m.addr * 8, m.count, m.addr * 8, m.addr * 8 + m.size, m.confidence, m.context,
                ' entries ' + ','.join('%04X' % (e * 8) if e is not None else 'MSCNT' for e in m.entries) if m.entries else ''))
        say('  bare micro code: %d regions, %d pairs' % (len(regs), sum(r.pairs for r in regs)))
        if args.verbose:
            for r in regs:
                a = inp.addr(r.start)
                say('    @%06X%s %5d pairs, %d starts, nop %.2f, %s%s' % (
                    r.start, ' (%08X)' % a if a is not None and inp.kind != 'raw' else '', r.pairs, len(r.starts),
                    r.nop_ratio, r.confidence, ', XGKICK' if r.xgkick else ''))

    # 2. the main processor's code
    scan = EeScan()
    reg_by_space = defaultdict(list)  # space -> sorted [(addr0, addr1, region)]
    for r in regions:
        a0 = r.inp.addr(r.start)
        reg_by_space[r.inp.space].append((a0, a0 + (r.end - r.start), r))
    for v in reg_by_space.values():
        v.sort(key=lambda t: t[0])

    def region_at(space, addr):
        lst = reg_by_space.get(space, [])
        k = bisect.bisect_right([t[0] for t in lst], addr) - 1
        if k >= 0 and lst[k][0] <= addr < lst[k][1]:
            return lst[k][2], lst[k][2].start + addr - lst[k][0]
        return None, None

    def region_end_at(space, addr):
        """A region the address is in, or just past its end (an end label)."""
        r, o = region_at(space, addr)
        if r:
            return r, o
        for a0, a1, rr in reg_by_space.get(space, []):
            if addr == a1:
                return rr, rr.end
        return None, None

    for inp in inputs:
        if not inp.sweep:
            continue
        code_ranges = [(o, o + s) for o, a, s, x in inp.segments if x]
        # first pass: the call targets (function starts)
        d = inp.data
        for r0, r1 in code_ranges:
            n = (r1 - r0) // 4
            for i, w in enumerate(struct.unpack_from('<%dI' % n, d, r0)):
                if w >> 26 == 0x03:
                    a = inp.addr(r0 + i * 4)
                    scan.funcs.add(((a + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2))
    for inp in inputs:
        if not inp.sweep:
            continue
        code_ranges = [(o, o + s) for o, a, s, x in inp.segments if x]
        skip = [(r.start, r.end) for r in regions if r.inp is inp] + [(m.off, m.data_off + m.size) for m in all_mpgs if m.inp is inp]
        sweep_ee(inp, code_ranges, scan, skip)

    # uploaders: functions that build MPG tags (M0), and the functions that call them (M1, M2)
    m0 = {f for _, _, f in scan.mpg_sites if f is not None}
    callers_of = defaultdict(set)
    for site, target, _, f in scan.calls:
        callers_of[target].add(f)
    m1 = set().union(*(callers_of[f] for f in m0)) - m0 if m0 else set()
    m2 = set().union(*(callers_of[f] for f in m1)) - m0 - m1 if m1 else set()
    uploaders = m0 | m1
    say('')
    say('== main processor code: %d MPG tag sites in %d functions, %d callers, %d callers of those' % (
        len(scan.mpg_sites), len(m0), len(m1), len(m2)))
    if args.verbose:
        for inp, off, f in scan.mpg_sites:
            say('    lui 0x4A.. at %08X in function %s' % (inp.addr(off), '%08X' % f if f is not None else '?'))

    ee_space = 'ee'
    entry_labels = defaultdict(set)  # (region, offset) -> reasons: an entry inside a block
    starts = defaultdict(set)  # (region, offset) -> reasons it starts a block
    known_addr = defaultdict(set)  # (region, start) -> {(pair address, size or None, evidence, note)}
    candidates = defaultdict(set)  # pair address -> reasons (for blocks with no known address)

    # (label - start) >> 3: an entry of the block at start; A - B: B starts a block, A ends it (and may start the next)
    for A, B, site in scan.rel:
        rb, ob = region_at(ee_space, B)
        ra, oa = region_end_at(ee_space, A)
        if rb is None or ra is not rb or oa <= ob:
            continue
        starts[(rb, ob)].add('rel-base %08X' % site)
        if oa < rb.end:
            entry_labels[(rb, oa)].add('rel %08X' % site)
    for A, B, site in scan.diffs:
        rb, ob = region_at(ee_space, B)
        ra, oa = region_end_at(ee_space, A)
        if rb is None or ra is not rb or oa <= ob:
            continue
        starts[(rb, ob)].add('size-base %08X' % site)
        if oa < rb.end and oa in rb.starts:
            starts[(rb, oa)].add('size-end %08X' % site)
    # calls to uploaders: a pointer, a size (or end), an address
    for site, target, argv, f in scan.calls:
        if target not in uploaders:
            continue
        ptrs, imms, sizes = [], [], []
        for reg, (v, t) in argv.items():
            if isinstance(t, tuple) and t[0] == 'diff':
                sizes.append((t[1], t[2], v))
                continue
            r, o = region_at(ee_space, v)
            if r is not None:
                ptrs.append((v, r, o))
            elif t == 'imm' and v < 0x800:
                imms.append(v)
        if not ptrs:
            for k in imms:
                candidates[k].add('arg %08X' % site)
        for v, r, o in ptrs:
            size = None
            for A, B, n in sizes:
                if B == v:
                    size = A - B
            if size is None:
                for v2, r2, o2 in ptrs:
                    if r2 is r and o2 > o and (size is None or o2 - o < size):
                        size = o2 - o
            starts[(r, o)].add('call %08X' % site)
            for k in imms:
                if size is None or k * 8 + size <= VU1_SIZE:
                    known_addr[(r, o)].add((k, size, 'call', 'call at %08X to %08X' % (site, target)))
    # uploader bodies: the constants they OR into the MPG command (load addresses), the micro code they name
    for f in m0:
        for k in scan.mpg_or.get(f, ()):
            if k < 0x800:
                candidates[k].add('primary %08X' % f)
    for f in m0 | m1:
        cs = scan.consts.get(f, [])
        ptr_vals = sorted({v for v, t, a in cs if t == 'ptr' and region_at(ee_space, v)[0] is not None})
        ors = sorted(k for k in scan.mpg_or.get(f, ()) if k < 0x800)
        for v in ptr_vals:
            r, o = region_at(ee_space, v)
            nxt = [region_end_at(ee_space, p)[1] for p in ptr_vals if p > v and region_end_at(ee_space, p)[0] is r]
            size = (min(nxt) - o) if nxt else None
            starts[(r, o)].add('body %08X' % f)
            if len(ors) == 1:
                known_addr[(r, o)].add((ors[0], size, 'body', 'uploader %08X' % f))
        if f not in m0:
            continue
        cmp = scan.cmp_imms.get(f, set())
        for v, t, a in cs:
            if t == 'imm' and 0x10 <= v < 0x800 and not (v == 0x100 and 0x101 in cmp):
                candidates[v].add('body %08X' % f)
    # data words that point into micro code (tables of programs)
    for inp in inputs:
        if inp.space != ee_space:
            continue
        d = inp.data
        skip = sorted((r.start, r.end) for r in regions if r.inp is inp)
        n = len(d) // 4
        words = struct.unpack_from('<%dI' % n, d)
        lo_a = min((t[0] for t in reg_by_space.get(ee_space, [])), default=0)
        hi_a = max((t[1] for t in reg_by_space.get(ee_space, [])), default=0)
        for i, v in enumerate(words):
            if lo_a <= v <= hi_a and v & 7 == 0:
                r, o = region_at(ee_space, v)
                if r is not None and o in r.starts:
                    where = inp.addr(i * 4)
                    if where is None or any(a <= i * 4 < b for a, b in skip):
                        continue
                    starts[(r, o)].add('data %08X' % where)
    for k in args.load:
        candidates[int(k, 0) // 8].add('primary --load')
    for m in all_mpgs:
        candidates[m.addr].add('primary mpg')
    mscal_entries = {k * 8 for k, _ in scan.mscal if k < VU1_SIZE // 8}

    say('  load addresses seen (bytes): ' + (', '.join('%04X (%s)' % (k * 8, ', '.join(sorted(v))[:90]) for k, v in sorted(candidates.items())) or 'none'))
    if mscal_entries:
        say('  MSCAL constants: ' + ', '.join('%04X' % e for e in sorted(mscal_entries)))

    # 3. blocks
    block_list = []
    # MPG streams: one image a stream (the code of all its MPGs together), entries: MSCALs and the starts of its programs
    seen_streams = set()
    for m in all_mpgs:
        if id(m.stream) in seen_streams:
            continue
        seen_streams.add(id(m.stream))
        block_list.append(('mpg', m.stream))

    def bal_targets(code, base_mask, entries):
        t = set()
        for e in entries:
            for pc in reachable(code, base_mask, e):
                lo_w, hi_w = struct.unpack_from('<II', code, pc)
                if not (hi_w & 0x80000000) and lo_w >> 25 == 0x21:
                    t.add((pc + 8 + (((lo_w & 0x7FF) ^ 0x400) - 0x400) * 8) & base_mask)
        return t

    def src_reach(r, entries):
        """The offsets in the region reachable from entries, as reachable() walks them (relative branches; a target
        outside the region is not followed)."""
        d = r.inp.data
        seen = set()
        work = list(entries)
        while work:
            pc = work.pop()
            stop_after = -1
            for _ in range(4096):
                if pc in seen or not (r.start <= pc < r.end):
                    break
                seen.add(pc)
                if stop_after == 0:
                    break
                if stop_after > 0:
                    stop_after -= 1
                lo_w, hi_w = struct.unpack_from('<II', d, pc)
                if hi_w & 0x40000000:
                    stop_after = 0
                if not (hi_w & 0x80000000) and is_branch(lo_w):
                    op = lo_w >> 25
                    if op not in (0x24, 0x25):
                        work.append(pc + 8 + ((((lo_w & 0x7FF) ^ 0x400) - 0x400) * 8))
                    if op in (0x21, 0x25):
                        work.append(pc + 16)
                    if op in (0x20, 0x21, 0x24, 0x25):
                        stop_after = 0
                pc += 8
        return seen

    def block_extent(r, o, end_hint=None):
        """A block from o: its code and what that reaches, with the programs after E bits inside (and theirs)."""
        lo, hi = o, (end_hint or o + 8)
        done = set()
        while True:
            ents = [o] + [x for x in r.e_starts if lo <= x < hi and x not in done]
            done.update(ents)
            seen = src_reach(r, ents)
            nlo, nhi = min(seen | {lo}), max(seen | {hi - 8}) + 8
            if (nlo, nhi) == (lo, hi):
                return lo, hi
            lo, hi = nlo, nhi

    placements = []  # (unit, byte address, region, start offset, end offset, evidence, note)
    tiers = {'known': (), 'primary': ('primary',), 'all': ('primary', 'arg', 'body', 'call')}[args.place]
    guess_addrs = sorted(k for k, v in candidates.items() if any(x.split()[0] in tiers for x in v))
    for r in regions:
        labelled = sorted({o for (rr, o) in starts if rr is r})
        covered = []
        for o in labelled:
            for k, size, how, note in sorted(known_addr.get((r, o), ()), key=lambda t: (t[0], t[1] or 0)):
                if size:
                    e = min(r.end, o + size)
                else:
                    e = block_extent(r, o)[1]
                covered.append((o, e))
                placements.append((1, k * 8, r, o, e, how, note))
                xg = any(lower_special(*struct.unpack_from('<II', r.inp.data, x)) == 0x6C for x in range(o, e, 8))
                if k * 8 + (e - o) <= VU0_SIZE and not xg:
                    placements.append((0, k * 8, r, o, e, how, note))
        if not guess_addrs:
            continue
        # the rest of the region: blocks from the labelled starts, then from the program starts nothing reaches
        blocks = []
        for o in labelled:
            if known_addr.get((r, o)) or any(a <= o < b for a, b in covered):
                continue
            lo, hi = block_extent(r, o)
            blocks.append((max(lo, o), hi, ', '.join(sorted(starts[(r, o)]))[:60]))
        taken_ranges = covered + [(a, b) for a, b, _ in blocks]
        cand = sorted(r.starts)
        k = 0
        part = []
        while k < len(cand):
            o = cand[k]
            if any(a <= o < b for a, b in taken_ranges):
                k += 1
                continue
            lo, hi = block_extent(r, o)
            # code before the start belongs to this block too (a subroutine above its caller): merge
            while part and lo < part[-1][1]:
                plo, phi, _ = part.pop()
                lo, hi = block_extent(r, min(lo, plo), max(hi, phi))
            stop = [b for a, b in taken_ranges if a < hi and b > o]
            part.append((lo, hi, 'program'))
            k = bisect.bisect_left(cand, max([hi] + stop))
        blocks += [(a, b, w) for a, b, w in part if not any(x <= a < y for x, y in covered)]
        for o, e, why in blocks:
            for k2 in guess_addrs:
                if k2 * 8 + 8 <= VU1_SIZE:
                    placements.append((1, k2 * 8, r, o, e, 'guess', why))

    # 4. images
    out_count = {0: 0, 1: 0}
    written = {}  # (unit, key, entry) -> (how, source)
    records = []
    if args.out:
        for u in (0, 1):
            os.makedirs(os.path.join(args.out, 'vu%d' % u), exist_ok=True)

    # resident images: the blocks at known addresses (non-overlapping), the base the others are placed on
    resident = {1: bytearray(VU1_SIZE), 0: bytearray(VU0_SIZE)}
    taken = {1: [], 0: []}
    for unit, addr, r, o, e, how, note in placements:
        if how in ('call', 'body'):
            size = VU1_SIZE if unit else VU0_SIZE
            n = min(e - o, size - addr)
            if all(addr + n <= a or addr >= b for a, b in taken[unit]):
                resident[unit][addr:addr + n] = r.inp.data[o:o + n]
                taken[unit].append((addr, addr + n))

    def emit(unit, image, entry, how, source, block_range):
        size = VU1_SIZE if unit else VU0_SIZE
        mask = size - 1
        if entry >= size or entry & 7:
            return
        if branch_in_delay_slot(image, mask, entry):
            return
        pcs = reachable(image, mask, entry)
        key = program_key_moved(image, pcs, entry, mask) if unit else program_key(image, pcs, entry)
        k = (unit, key, entry)
        escapes = any(not (block_range[0] <= pc < block_range[1]) for pc in pcs)
        if k in written:
            return
        written[k] = (how, source, escapes)
        records.append((unit, key, entry, how, source, len(pcs), escapes))
        if args.out:
            path = os.path.join(args.out, 'vu%d' % unit, '%016X_%04X.bin' % (key, entry))
            if not os.path.exists(path):
                with open(path, 'wb') as f:
                    f.write(bytes(image))
        out_count[unit] += 1

    def derived_entries(image, mask, entries, lo, hi):
        """BAL/JALR return sites (where a JR comes back to: the runtime records them as programs of their own; vurecomp
        adds them too, with the IADDIU vi, vi0, K constants, which are mostly counts and are left to it)."""
        more = set()
        for e in entries:
            for pc in reachable(image, mask, e):
                lo_w, hi_w = struct.unpack_from('<II', image, pc)
                if not (hi_w & 0x80000000) and lo_w >> 25 in (0x21, 0x25) and lo <= ((pc + 16) & mask) < hi:
                    more.add((pc + 16) & mask)
        return more - set(entries)

    for unit, addr, r, o, e, how, note in placements:
        size = VU1_SIZE if unit else VU0_SIZE
        n = min(e - o, size - addr)
        if n <= 0:
            continue
        image = bytearray(resident[unit])
        image[addr:addr + n] = r.inp.data[o:o + n]
        src_addr = r.inp.addr(o)
        source = '%s@%X%s' % (r.inp.name, o, ' (%08X)' % src_addr if r.inp.kind != 'raw' else '')
        ents = defaultdict(set)
        ents[0].add('start')
        for (rr, oo), why in entry_labels.items():
            if rr is r and o < oo < o + n:
                ents[oo - o].update(why)
        for (rr, oo), why in starts.items():
            if rr is r and o < oo < o + n:
                ents[oo - o].add('label')
        subs = bal_targets(image, size - 1, [addr])
        for oo in r.e_starts:
            if o < oo < o + n and ((addr + oo - o) & (size - 1)) not in subs:
                ents[oo - o].add('after-E')
        if args.wide:
            for oo in r.starts:
                if o < oo < o + n:
                    ents[oo - o].add('after-jump')
        if args.wide or args.bal:
            for t in subs:
                if addr <= t < addr + n:
                    ents[t - addr].add('bal-target')
        for k in mscal_entries:
            if addr <= k < addr + n:
                ents[k - addr].add('mscal')
        entries = sorted(addr + k for k in ents if k < n)
        if not args.no_derived:
            entries += sorted(derived_entries(image, size - 1, entries, addr, addr + n))
        for ent in entries:
            emit(unit, image, ent, how, source + ' ' + note, (addr, addr + n))

    for stream_kind, stream in block_list:
        # an MPG stream: its uploads in order into one image per unit that fits
        hi_end = max(m.addr * 8 + m.size for m in stream)
        units = (1, 0) if hi_end <= VU0_SIZE else (1,)
        for unit in units:
            size = VU1_SIZE if unit else VU0_SIZE
            image = bytearray(size)
            spans = []
            for m in stream:
                for i in range(m.count):
                    w = (m.addr * 8 + i * 8) & (size - 1)
                    image[w:w + 8] = m.inp.data[m.data_off + i * 8:m.data_off + i * 8 + 8]
                spans.append((m.addr * 8, m.addr * 8 + m.size))
            entries = set()
            for m in stream:
                entries.add(m.addr * 8)
                for e in m.entries:
                    if e is not None:
                        entries.add((e * 8) & (size - 1))
            if not args.no_derived:
                entries |= derived_entries(image, size - 1, sorted(entries), 0, size)
            lo_s = min(a for a, _ in spans)
            hi_s = max(b for _, b in spans)
            for ent in sorted(entries):
                emit(unit, image, ent, 'mpg', '%s@%X' % (stream[0].inp.name, stream[0].off), (lo_s, hi_s))

    unplaced = [r for r in regions if not any(p[2] is r for p in placements)]
    if unplaced and not guess_addrs:
        say('  %d regions of bare micro code (%d pairs) have no load address: give the code that uploads them as an input, '
            'or --load ADDR, or --place all' % (len(unplaced), sum(r.pairs for r in unplaced)))
    say('')
    say('== images: %d VU1, %d VU0%s' % (out_count[1], out_count[0], ' in ' + args.out if args.out else ' (no --out: none written)'))
    hows = defaultdict(int)
    for unit, key, entry, how, source, npcs, esc in records:
        hows[(unit, how)] += 1
    say('  by evidence: ' + ', '.join('VU%d %s %d' % (u, h, n) for (u, h), n in sorted(hows.items())))
    if args.verbose:
        for unit, key, entry, how, source, npcs, esc in sorted(records):
            say('    vu%d %016X_%04X  %-5s %4d pairs%s  %s' % (unit, key, entry, how, npcs, ' escapes' if esc else '', source))

    if args.compare:
        compare(args.compare, records, say)
    print('\n'.join(report))
    if args.out:
        with open(os.path.join(args.out, 'vu_static.txt'), 'w') as f:
            f.write('\n'.join(report) + '\n')
            f.write('\n# unit key entry evidence pairs escapes source\n')
            for unit, key, entry, how, source, npcs, esc in sorted(records):
                f.write('vu%d %016X_%04X %s %d %s %s\n' % (unit, key, entry, how, npcs, 'escapes' if esc else '-', source))


def compare(folder, records, say):
    have = {(u, k, e): (how, src) for u, k, e, how, src, _, _ in records}
    say('')
    say('== compared with %s' % folder)
    for unit in (1, 0):
        d = os.path.join(folder, 'vu%d' % unit)
        if not os.path.isdir(d):
            continue
        names = sorted(f for f in os.listdir(d) if f.endswith('.bin'))
        found = 0
        for f in names:
            k, e = f[:-4].split('_')
            hit = have.get((unit, int(k, 16), int(e, 16)))
            found += hit is not None
            say('  vu%d %s  %s' % (unit, f[:-4], ('found (%s) %s' % hit) if hit else 'MISSING'))
        say('  vu%d: %d of %d recorded keys found' % (unit, found, len(names)))


# ---------------------------------------------------------------------------------------------------------------------
# Disc images


def iso_files(f):
    """(path, sector, size) of every file of an ISO 9660 image."""
    def read(sector, n):
        f.seek(sector * 2048)
        return f.read(n)
    pvd = read(16, 2048)
    if pvd[1:6] != b'CD001':
        raise SystemExit('not an ISO 9660 image')
    root = pvd[156:190]
    out = []

    def walk(sector, size, prefix, depth):
        data = read(sector, size)
        o = 0
        while o < len(data):
            n = data[o]
            if n == 0:
                o = (o // 2048 + 1) * 2048
                continue
            ext, = struct.unpack_from('<I', data, o + 2)
            ln, = struct.unpack_from('<I', data, o + 10)
            flags = data[o + 25]
            nl = data[o + 32]
            name = data[o + 33:o + 33 + nl]
            if name not in (b'\0', b'\1'):
                nm = name.decode('ascii', 'replace').split(';')[0]
                if flags & 2:
                    if depth < 8:
                        walk(ext, ln, prefix + nm + '/', depth + 1)
                else:
                    out.append((prefix + nm, ext, ln))
            o += n
    ext, = struct.unpack_from('<I', root, 2)
    ln, = struct.unpack_from('<I', root, 10)
    walk(ext, ln, '', 0)
    return out


def scan_iso(path):
    with open(path, 'rb') as f:
        files = iso_files(f)
        f.seek(0, 2)
        total = f.tell()
        files.sort(key=lambda t: t[1])
        print('== %s: %d bytes, %d files' % (path, total, len(files)))
        for name, sector, size in files:
            print('  %-20s sector %8d  %11d bytes' % (name, sector, size))
        starts = [s * 2048 for _, s, _ in files]

        def file_of(off):
            k = bisect.bisect_right(starts, off) - 1
            if k >= 0 and off < starts[k] + files[k][2]:
                return files[k][0], off - starts[k]
            return '(outside files)', off
        hits = defaultdict(list)
        weak = defaultdict(int)  # a few pairs that decode as micro code behind a 0x4A byte, no VIF code before: chance
        nops = defaultdict(int)
        e_ends = defaultdict(int)
        chunk = 64 << 20
        overlap = 2048 + 8
        off = 0
        f.seek(0)
        prev_tail = b''
        while off < total:
            f.seek(off)
            buf = f.read(chunk + overlap)
            if not buf:
                break
            for m in MPG_RE.finditer(buf, 0, min(len(buf), chunk)):
                o = m.start()
                if (off + o) & 3:
                    continue
                cmd, = struct.unpack_from('<I', buf, o)
                count = ((cmd >> 16) & 0xFF) or 256
                addr = cmd & 0xFFFF
                if addr * 8 + count * 8 > VU1_SIZE or o + 4 + count * 8 > len(buf):
                    continue
                ok, valid = validate_mpg_payload(buf, o + 4, count)
                if ok:
                    name, fo = file_of(off + o)
                    ctx = vif_context_before(buf, o)
                    if ctx or count >= 8:
                        hits[name].append((fo, addr * 8, count, ','.join(ctx) or '-'))
                    else:
                        weak[name] += 1
            i = buf.find(NOP_PAIR, 0, min(len(buf), chunk))
            while i >= 0:
                name, _ = file_of(off + i)
                nops[name] += 1
                i = buf.find(NOP_PAIR, i + 8, min(len(buf), chunk))
            off += chunk
            sys.stderr.write('\r  %5.1f %%' % (100.0 * min(off, total) / total))
        sys.stderr.write('\n')
        print('== MPG packets with valid micro code, and NOP|NOP pairs (8000033C 000002FF: assembled micro code), by file')
        for name, sector, size in files + [('(outside files)', 0, 0)]:
            h = hits.get(name, [])
            print('  %-20s %5d MPG (%d more of 2-7 pairs with nothing VIF-like before them: chance), %7d NOP pairs' % (
                name, len(h), weak.get(name, 0), nops.get(name, 0)))
            for fo, a, c, ctx in h[:200]:
                print('    @%08X MPG -> %04X %3d pairs [%s]' % (fo, a, c, ctx))
            if len(h) > 200:
                print('    ... %d more' % (len(h) - 200))


if __name__ == '__main__':
    sys.exit(main())
