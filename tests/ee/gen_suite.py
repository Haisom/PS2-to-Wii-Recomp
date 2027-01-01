#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Writes the R5900 conformance program: synthetic MIPS, no game data.

The program is one ELF. Its code (0x00100000) runs groups of tests; each test stores
its result into a 16-byte slot of the results area (0x00160000) and the program ends
with the Exit syscall. Inputs come from a constant pool (0x00140000) that this script
builds. Standard MIPS III instructions are assembled by clang
(--target=mipsel-unknown-elf -march=mips3); R5900-only ones (MMI, LQ/SQ, 3-operand
MULT, the PS2 FPU's ACC ops, COP2 macro mode) are written as .word by the encoders
below. A small linker places the object's .text (no lld needed).

Outputs in --out: suite.elf, suite.s, slots.json (slot -> test name).
"""
import argparse
import json
import random
import struct
import subprocess
from pathlib import Path

TEXT = 0x00100000
POOL = 0x00140000
RESULTS = 0x00160000
SCRATCH = 0x00170000
END = 0x00180000
DONE_MAGIC = 0x600DC0DE

M32 = 0xFFFFFFFF
M64 = (1 << 64) - 1
M128 = (1 << 128) - 1

# register use: $22 pool, $23 results, $21 scratch, $20 saved $ra; tests use $8-$15, $2-$7, $24, $25
POOLR, RESR, SCR, SAVERA = 22, 23, 21, 20


# ---------------------------------------------------------------- encoders (R5900 manual formats)
def r_type(op, rs, rt, rd, sa, fn):
    return (op << 26) | (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | fn


def i_type(op, rs, rt, imm):
    return (op << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF)


def mmi(fn, rs=0, rt=0, rd=0, sub=0):
    return r_type(28, rs, rt, rd, sub, fn)


MMI0 = {'paddw': 0, 'psubw': 1, 'pcgtw': 2, 'pmaxw': 3, 'paddh': 4, 'psubh': 5, 'pcgth': 6, 'pmaxh': 7,
        'paddb': 8, 'psubb': 9, 'pcgtb': 10, 'paddsw': 16, 'psubsw': 17, 'pextlw': 18, 'ppacw': 19,
        'paddsh': 20, 'psubsh': 21, 'pextlh': 22, 'ppach': 23, 'paddsb': 24, 'psubsb': 25, 'pextlb': 26,
        'ppacb': 27, 'pext5': 30, 'ppac5': 31}
MMI1 = {'pabsw': 1, 'pceqw': 2, 'pminw': 3, 'padsbh': 4, 'pabsh': 5, 'pceqh': 6, 'pminh': 7, 'pceqb': 10,
        'padduw': 16, 'psubuw': 17, 'pextuw': 18, 'padduh': 20, 'psubuh': 21, 'pextuh': 22, 'paddub': 24,
        'psubub': 25, 'pextub': 26, 'qfsrv': 27}
MMI2 = {'pmaddw': 0, 'psllvw': 2, 'psrlvw': 3, 'pmsubw': 4, 'pmfhi': 8, 'pmflo': 9, 'pinth': 10,
        'pmultw': 12, 'pdivw': 13, 'pcpyld': 14, 'pmaddh': 16, 'phmadh': 17, 'pand': 18, 'pxor': 19,
        'pmsubh': 20, 'phmsbh': 21, 'pexeh': 26, 'prevh': 27, 'pmulth': 28, 'pdivbw': 29, 'pexew': 30,
        'prot3w': 31}
MMI3 = {'pmadduw': 0, 'psravw': 3, 'pmthi': 8, 'pmtlo': 9, 'pinteh': 10, 'pmultuw': 12, 'pdivuw': 13,
        'pcpyud': 14, 'por': 18, 'pnor': 19, 'pexch': 26, 'pcpyh': 27, 'pexcw': 30}


def mmi_op(name, rd, rs, rt):
    for table, fn in ((MMI0, 8), (MMI1, 40), (MMI2, 9), (MMI3, 41)):
        if name in table:
            return mmi(fn, rs, rt, rd, table[name])
    raise KeyError(name)


def cop1s(fn, fd, fs, ft):
    return r_type(17, 16, ft, fs, fd, fn)


def cop2_ctl(rs, rt, reg):
    return r_type(18, rs, rt, reg, 0, 0)


def dest_bits(dest):
    return sum(1 << (3 - 'xyzw'.index(c)) for c in dest)


def vu(fn, dest, fd, fs, ft):
    return (18 << 26) | (1 << 25) | (dest_bits(dest) << 21) | (ft << 16) | (fs << 11) | (fd << 6) | fn


def vux(op, dest, fs, ft):
    """A VU 'special' (funct 0x3C-0x3F) macro op: op is the 11-bit opcode (e.g. 0x3BC VDIV)."""
    return (18 << 26) | (1 << 25) | (dest_bits(dest) << 21) | (ft << 16) | (fs << 11) | op


def vux_f(op, fs, fsf, ft, ftf):
    return (18 << 26) | (1 << 25) | (ftf << 23) | (fsf << 21) | (ft << 16) | (fs << 11) | op


VU3 = {'vadd': 0x28, 'vmadd': 0x29, 'vmul': 0x2A, 'vmax': 0x2B, 'vsub': 0x2C, 'vmsub': 0x2D, 'vmini': 0x2F,
       'vmulq': 0x1C, 'vmuli': 0x1E, 'vaddq': 0x20, 'vmaddq': 0x21, 'vaddi': 0x22, 'vsubq': 0x24}
VUBC = {'vadd': 0x00, 'vsub': 0x04, 'vmadd': 0x08, 'vmsub': 0x0C, 'vmax': 0x10, 'vmini': 0x14, 'vmul': 0x18}
VUX = {'vadda': 0x2BC, 'vmadda': 0x2BD, 'vmula': 0x2BE, 'vopmula': 0x2FE, 'vabs': 0x1FD, 'vclip': 0x1FF,
       'vmove': 0x33C, 'vmr32': 0x33D, 'vitof0': 0x13C, 'vitof4': 0x13D, 'vitof12': 0x13E, 'vitof15': 0x13F,
       'vftoi0': 0x17C, 'vftoi4': 0x17D, 'vftoi12': 0x17E, 'vftoi15': 0x17F, 'vmulabc': 0x1BC,
       'vaddabc': 0x03C, 'vmaddabc': 0x0BC}


def f32(x):
    return struct.unpack('<I', struct.pack('<f', x))[0]


# ---------------------------------------------------------------- the program builder
class Suite:
    def __init__(self, seed=5900):
        self.lines = []
        # the pool's first word is the mask of groups to run (check_suite.py --groups patches it)
        self.pool = bytearray((0xFFFFFFFF).to_bytes(4, 'little') + bytes(12))
        self.pool_index = {}
        self.slots = []
        self.slot_off = 0
        self.label_n = 0
        self.rng = random.Random(seed)
        self.covered = set()
        self.group = ''

    def a(self, *lines):
        self.lines.extend('\t' + l for l in lines)

    def label(self, name):
        self.lines.append(f'{name}:')

    def new_label(self):
        self.label_n += 1
        return f'L{self.label_n}'

    def word(self, w, what):
        self.a(f'.word 0x{w & M32:08X}  # {what}')

    def cover(self, *names):
        self.covered.update(n.lower() for n in names)

    # constants come from the pool
    def pool_at(self, value, size):
        key = (value, size)
        if key not in self.pool_index:
            while len(self.pool) % 16:
                self.pool.append(0)
            self.pool_index[key] = len(self.pool)
            self.pool += (value & ((1 << (8 * size)) - 1)).to_bytes(size, 'little')
        off = self.pool_index[key]
        assert off < 0x8000, 'pool full'
        return off

    def c64(self, reg, v):
        self.a(f'ld ${reg}, {self.pool_at(v & M64, 8)}(${POOLR})')

    def c128(self, reg, v):
        self.word(i_type(30, POOLR, reg, self.pool_at(v & M128, 16)), f'lq ${reg}')

    def cf(self, freg, bits):
        self.a(f'lwc1 $f{freg}, {self.pool_at(bits, 4)}(${POOLR})')

    def cvf(self, vf, lanes4):
        v = sum((x & M32) << (32 * i) for i, x in enumerate(lanes4))
        self.word(i_type(54, POOLR, vf, self.pool_at(v, 16)), f'lqc2 $vf{vf}')

    # results
    def slot(self, name):
        if self.slot_off >= 0x7000:
            self.a(f'daddiu ${RESR}, ${RESR}, {self.slot_off}')
            self.slot_off = 0
        off = self.slot_off
        self.slot_off += 16
        self.slots.append(f'{self.group}/{name}')
        return off

    def s64(self, reg, name):
        self.a(f'sd ${reg}, {self.slot(name)}(${RESR})')

    def s128(self, reg, name):
        self.word(i_type(31, RESR, reg, self.slot(name)), f'sq ${reg}')

    def sf(self, freg, name):
        self.a(f'swc1 $f{freg}, {self.slot(name)}(${RESR})')

    def svf(self, vf, name):
        self.word(i_type(62, RESR, vf, self.slot(name)), f'sqc2 $vf{vf}')

    def begin_group(self, name):
        self.group = name
        self.lines.append(f'group_{name}:')
        self.a(f'move ${SAVERA}, $31')

    def end_group(self):
        self.a(f'jr ${SAVERA}', 'nop')

    # random values with edge cases mixed in
    def v64(self):
        edges = [0, 1, M64, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF80000000, 0x8000000000000000,
                 0x7FFFFFFFFFFFFFFF, 0x00000000FFFFFFFF, 0x123456789ABCDEF0]
        return self.rng.choice(edges) if self.rng.random() < 0.3 else self.rng.getrandbits(64)

    def v128(self):
        return self.rng.getrandbits(128) if self.rng.random() < 0.7 else \
            self.rng.choice([0, M128, 0x7FFF8000_7FFF8000_80007FFF_0001FFFF_FF00FF80_7F017F80_00000000_FFFFFFFF & M128,
                             0x80000000_7FFFFFFF_00000001_FFFFFFFF_0000FFFF_80007FFF_FF7F8001_007F0080 & M128])


# ---------------------------------------------------------------- the groups
def g_alu(s):
    s.begin_group('alu')
    three = ['addu', 'subu', 'daddu', 'dsubu', 'and', 'or', 'xor', 'nor', 'slt', 'sltu', 'movz', 'movn']
    for op in three:
        s.cover(op)
        for k in range(6):
            a, b = s.v64(), s.v64()
            if op in ('movz', 'movn') and k < 2:
                b = 0
            s.c64(8, a)
            s.c64(9, b)
            s.c64(10, 0x5555AAAA5555AAAA)
            if op in ('movz', 'movn'):  # MIPS IV, not in -march=mips3
                s.word(r_type(0, 8, 9, 10, 0, 10 if op == 'movz' else 11), f'{op} $10, $8, $9')
            else:
                s.a(f'{op} $10, $8, $9')
            s.s64(10, f'{op}#{k}')
    # add/sub/dadd/dsub without overflow
    for op, pairs in (('add', [(5, 7), (0x7FFFFFF0, 0xF), (0xFFFFFFFFFFFFFFF0, 3)]),
                      ('sub', [(5, 7), (0x10, 0x20), (0xFFFFFFFF80000010, 0x10)]),
                      ('dadd', [(5, 7), (0x1_0000_0000, 0xFFFF_FFFF)]),
                      ('dsub', [(5, 7), (0x1_0000_0000, 1)])):
        s.cover(op)
        for k, (a, b) in enumerate(pairs):
            s.c64(8, a)
            s.c64(9, b)
            s.a(f'{op} $10, $8, $9')
            s.s64(10, f'{op}#{k}')
    imm_ops = ['addiu', 'daddiu', 'slti', 'sltiu', 'andi', 'ori', 'xori']
    for op in imm_ops:
        s.cover(op)
        for k, imm in enumerate([0, 1, -1, 0x7FFF, -0x8000, 0x1234]):
            if op in ('andi', 'ori', 'xori'):
                imm &= 0xFFFF
            s.c64(8, s.v64())
            s.a(f'{op} $10, $8, {imm}')
            s.s64(10, f'{op}#{k}')
    s.cover('addi', 'daddi', 'lui')
    s.c64(8, 0x100)
    s.a('addi $10, $8, -0x200')
    s.s64(10, 'addi')
    s.a('daddi $10, $8, 0x7FFF')
    s.s64(10, 'daddi')
    for k, imm in enumerate([0, 1, 0x7FFF, 0x8000, 0xFFFF]):
        s.a(f'lui $10, {imm}')
        s.s64(10, f'lui#{k}')
    s.cover('plzcw')
    for k in range(6):
        s.c64(8, [0, M64, 1, 0x8000000000000000, 0x0000FFFF_F0000000, s.v64()][k])
        s.word(mmi(4, 8, 0, 10), 'plzcw $10, $8')
        s.s64(10, f'plzcw#{k}')
    # a 64-bit operation leaves bits 64-127 of its destination alone (ps2tek "EE Core": only MMI and
    # LQ write the upper half; PCSX2 writes UD[0])
    for k, op in enumerate(['addu $10, $8, $9', 'dsll $10, $8, 4', 'lui $10, 0x1234', 'mfhi $10']):
        s.c128(10, 0x11112222_33334444_55556666_77778888)
        s.c64(8, 0x89ABCDEF)
        s.c64(9, 0x01234567)
        s.a(op)
        s.s128(10, f'keeps-upper#{k}')
    s.c128(10, 0x11112222_33334444_55556666_77778888)
    s.word(r_type(0, 8, 9, 10, 0, 24), 'mult $10, $8, $9')
    s.s128(10, 'keeps-upper#mult')
    s.end_group()


def g_shift(s):
    s.begin_group('shift')
    for op in ['sll', 'srl', 'sra', 'dsll', 'dsrl', 'dsra', 'dsll32', 'dsrl32', 'dsra32']:
        s.cover(op)
        for k, sa in enumerate([0, 1, 7, 31]):
            s.c64(8, [0x8000000180000001, 0x123456789ABCDEF0, M64, 0x7FFFFFFF7FFFFFFF][k])
            s.a(f'{op} $10, $8, {sa}')
            s.s64(10, f'{op}#{k}')
    for op in ['sllv', 'srlv', 'srav', 'dsllv', 'dsrlv', 'dsrav']:
        s.cover(op)
        for k, amount in enumerate([0, 1, 31, 32, 33, 63, 0xFFFFFFFF_FFFFFF45]):
            s.c64(8, [0x8000000180000001, 0x123456789ABCDEF0, M64, 0xF0F0F0F0_0F0F0F0F][k % 4])
            s.c64(9, amount)
            s.a(f'{op} $10, $8, $9')
            s.s64(10, f'{op}#{k}')
    s.end_group()


def g_muldiv(s):
    s.begin_group('muldiv')
    pairs = [(3, 5), (0xFFFFFFFF, 0xFFFFFFFF), (0x80000000, 0x80000000), (0x7FFFFFFF, 0x7FFFFFFF),
             (0x12345678, 0x9ABCDEF0), (0xFFFFFFFF_FFFF0000, 0x00010000), (0x123456789, 0xFFFFFFFE)]
    for name, fn, pipe in (('mult', 24, 0), ('multu', 25, 0), ('mult1', 24, 1), ('multu1', 25, 1)):
        s.cover(name)
        for k, (a, b) in enumerate(pairs):
            s.c64(8, a)
            s.c64(9, b)
            if pipe:
                s.word(mmi(fn, 8, 9, 10), f'{name} $10, $8, $9')
            else:
                s.word(r_type(0, 8, 9, 10, 0, fn), f'{name} $10, $8, $9')
            s.s64(10, f'{name}#{k}.rd')
            if pipe:
                s.word(mmi(16, 0, 0, 11), 'mfhi1 $11')
                s.word(mmi(18, 0, 0, 12), 'mflo1 $12')
            else:
                s.a('mfhi $11', 'mflo $12')
            s.s64(11, f'{name}#{k}.hi')
            s.s64(12, f'{name}#{k}.lo')
    s.cover('mfhi', 'mflo', 'mfhi1', 'mflo1', 'mthi', 'mtlo', 'mthi1', 'mtlo1')
    dpairs = [(100, 7), (0xFFFFFF9C, 7), (100, 0xFFFFFFF9), (0x80000000, 0xFFFFFFFF), (5, 0), (0xFFFFFFFB, 0),
              (0xFFFFFFFF, 2), (0x7FFFFFFF, 0x10000)]
    for name, fn, pipe in (('div', 26, 0), ('divu', 27, 0), ('div1', 26, 1), ('divu1', 27, 1)):
        s.cover(name)
        for k, (a, b) in enumerate(dpairs):
            s.c64(8, a)
            s.c64(9, b)
            if pipe:
                s.word(mmi(fn, 8, 9, 0), f'{name} $8, $9')
                s.word(mmi(16, 0, 0, 11), 'mfhi1 $11')
                s.word(mmi(18, 0, 0, 12), 'mflo1 $12')
            else:
                s.word(r_type(0, 8, 9, 0, 0, fn), f'{name} $8, $9')
                s.a('mfhi $11', 'mflo $12')
            s.s64(11, f'{name}#{k}.hi')
            s.s64(12, f'{name}#{k}.lo')
    for name, fn, pipe in (('madd', 0, 0), ('maddu', 1, 0), ('madd1', 32, 1), ('maddu1', 33, 1)):
        s.cover(name)
        for k, (h, l, a, b) in enumerate([(0, 10, 3, 5), (1, 0x7FFFFFFF, 0xFFFFFFFF, 2),
                                          (0xFFFFFFFF, 0xFFFFFFF0, 0x10000, 0x10000), (0x7FFF, 0, 0x80000000, 3)]):
            s.c64(8, h)
            s.c64(9, l)
            if pipe:
                s.word(mmi(17, 8), 'mthi1 $8')
                s.word(mmi(19, 9), 'mtlo1 $9')
            else:
                s.a('mthi $8', 'mtlo $9')
            s.c64(8, a)
            s.c64(9, b)
            s.word(mmi(fn, 8, 9, 10), f'{name} $10, $8, $9')
            s.s64(10, f'{name}#{k}.rd')
            if pipe:
                s.word(mmi(16, 0, 0, 11), 'mfhi1 $11')
                s.word(mmi(18, 0, 0, 12), 'mflo1 $12')
            else:
                s.a('mfhi $11', 'mflo $12')
            s.s64(11, f'{name}#{k}.hi')
            s.s64(12, f'{name}#{k}.lo')
    # the two pipes are separate
    s.c64(8, 0x1111)
    s.c64(9, 0x2222)
    s.a('mthi $8', 'mtlo $9')
    s.c64(8, 0x3333)
    s.c64(9, 0x4444)
    s.word(mmi(17, 8), 'mthi1 $8')
    s.word(mmi(19, 9), 'mtlo1 $9')
    s.a('mfhi $11', 'mflo $12')
    s.s64(11, 'pipes.hi')
    s.s64(12, 'pipes.lo')
    s.word(mmi(9, 0, 0, 13, MMI2['pmfhi']), 'pmfhi $13')
    s.s128(13, 'pipes.pmfhi')
    s.end_group()


def g_branch(s):
    s.begin_group('branch')
    cases = [(0, 0), (1, 2), (5, 5), (0xFFFFFFFFFFFFFFFF, 1), (0x8000000000000000, 0), (0x100000000, 0)]
    two = ['beq', 'bne', 'beql', 'bnel']
    one = ['blez', 'bgtz', 'bltz', 'bgez', 'blezl', 'bgtzl', 'bltzl', 'bgezl']
    for op in two + one:
        s.cover(op)
        for k, (a, b) in enumerate(cases):
            lt = s.new_label()
            s.c64(8, a)
            s.c64(9, b)
            s.a('daddiu $10, $0, 0')
            s.a(f'{op} $8, $9, {lt}' if op in two else f'{op} $8, {lt}')
            s.a('daddiu $10, $10, 1')  # delay slot
            s.a('daddiu $10, $10, 0x10')
            s.label(lt)
            s.a('daddiu $10, $10, 0x100')
            s.s64(10, f'{op}#{k}')
    # calls: a leaf adds 0x1000 to $10 and returns; the delay slot runs before it
    for op in ['bltzal', 'bgezal', 'bltzall', 'bgezall']:
        s.cover(op)
        for k, a in enumerate([0, 1, 0xFFFFFFFFFFFFFFFF]):
            s.c64(8, a)
            s.a('daddiu $10, $0, 0', 'daddiu $31, $0, 0')
            s.a(f'{op} $8, leaf_add')
            s.a('daddiu $10, $10, 1')
            s.a('daddiu $10, $10, 0x10')
            s.s64(10, f'{op}#{k}')
            s.s64(31, f'{op}#{k}.ra')
    s.cover('j', 'jal', 'jr', 'jalr')
    lt = s.new_label()
    s.a('daddiu $10, $0, 0')
    s.a(f'j {lt}', 'daddiu $10, $10, 1', 'daddiu $10, $10, 0x10')
    s.label(lt)
    s.s64(10, 'j')
    s.a('daddiu $10, $0, 0', 'jal leaf_add', 'daddiu $10, $10, 1')
    s.s64(10, 'jal')
    s.s64(31, 'jal.ra')
    s.a('lui $24, %hi(leaf_add)', 'addiu $24, $24, %lo(leaf_add)')
    s.a('daddiu $10, $0, 0', 'jalr $31, $24', 'daddiu $10, $10, 2')
    s.s64(10, 'jalr')
    s.s64(31, 'jalr.rd')
    # a branch over a branch-likely whose slot must not run
    lt = s.new_label()
    s.a('daddiu $10, $0, 0', 'daddiu $8, $0, 1')
    s.a(f'beql $8, $0, {lt}', 'daddiu $10, $10, 1', 'daddiu $10, $10, 2')
    s.label(lt)
    s.a('daddiu $10, $10, 4')
    s.s64(10, 'beql-not-taken-slot')
    # a loop: sum 1..10 with bne and a delay slot doing the work
    lt = s.new_label()
    s.a('daddiu $10, $0, 0', 'daddiu $8, $0, 10')
    s.label(lt)
    s.a('daddu $10, $10, $8', 'daddiu $8, $8, -1')
    s.a(f'bnel $8, $0, {lt}', 'nop')
    s.s64(10, 'loop-sum')
    s.end_group()
    s.lines.append('leaf_add:')
    s.a('jr $31', 'daddiu $10, $10, 0x1000')


def g_mem(s):
    s.begin_group('mem')
    pattern = bytes((0x81 + 0x13 * i) & 0xFF for i in range(64))
    base = int.from_bytes(pattern, 'little')
    # the scratch area gets the pattern, then loads and stores work on it
    for i in range(4):
        s.c128(8, (base >> (128 * i)) & M128)
        s.word(i_type(31, SCR, 8, 16 * i), f'sq $8, {16 * i}($21)')
    loads = [('lb', 1), ('lbu', 1), ('lh', 2), ('lhu', 2), ('lw', 4), ('lwu', 4), ('ld', 8)]
    for op, size in loads:
        s.cover(op)
        for k, off in enumerate(range(0, 16, size) if size < 8 else (0, 8, 16)):
            s.a(f'{op} $10, {off}($21)')
            s.s64(10, f'{op}#{k}')
    s.cover('lq', 'sq')
    for k, off in enumerate((0, 16, 7, 0x1F)):
        s.word(i_type(30, SCR, 10, off), f'lq $10, {off}($21)')
        s.s128(10, f'lq#{k}')
    for op in ('lwl', 'lwr', 'ldl', 'ldr'):
        s.cover(op)
        n = 4 if op[1] == 'w' else 8
        for k in range(n):
            s.c64(10, 0xA5A5A5A5_5A5A5A5A ^ (k * 0x0101010101010101))
            s.a(f'{op} $10, {n + k}($21)')
            s.s64(10, f'{op}#{k}')
    # the usual unaligned pairs
    for k in range(4):
        s.a(f'lwl $10, {k + 3 + 32}($21)', f'lwr $10, {k + 32}($21)')
        s.s64(10, f'lwl+lwr#{k}')
    for k in range(8):
        s.a(f'ldl $10, {k + 7 + 32}($21)', f'ldr $10, {k + 32}($21)')
        s.s64(10, f'ldl+ldr#{k}')
    # stores: fill a 16-byte area, store, read it back with lq
    stores = [('sb', 1), ('sh', 2), ('sw', 4), ('sd', 8), ('swl', 1), ('swr', 1), ('sdl', 1), ('sdr', 1)]
    for op, step in stores:
        s.cover(op)
        n = 16 // step if op in ('sb', 'sh', 'sw', 'sd') else (4 if op[1] == 'w' else 8)
        for k in range(min(n, 8)):
            s.c128(9, 0xEEEEEEEE_DDDDDDDD_CCCCCCCC_BBBBBBBB)
            s.word(i_type(31, SCR, 9, 64), 'sq $9, 64($21)')
            s.c64(10, 0x0102030405060708)
            off = 64 + k * step
            s.a(f'{op} $10, {off}($21)')
            s.word(i_type(30, SCR, 11, 64), 'lq $11, 64($21)')
            s.s128(11, f'{op}#{k}')
    # the upper half of a GPR survives a 64-bit load (PCSX2 writes UD[0] only)
    s.c128(10, 0x11112222_33334444_55556666_77778888)
    s.a('ld $10, 8($21)')
    s.s128(10, 'ld-keeps-upper')
    s.end_group()


def g_mmi(s):
    s.begin_group('mmi')
    names = list(MMI0) + list(MMI1) + [n for n in MMI2 if n not in ('pmfhi', 'pmflo', 'pdivw', 'pdivbw')] + \
        [n for n in MMI3 if n not in ('pmthi', 'pmtlo', 'pdivuw')]
    hilo_ops = {'pmaddw', 'pmsubw', 'pmaddh', 'pmsubh', 'phmadh', 'phmsbh', 'pmultw', 'pmulth', 'pmadduw',
                'pmultuw'}
    for name in names:
        s.cover(name)
        for k in range(5):
            a, b = s.v128(), s.v128()
            if name == 'qfsrv':
                s.c64(8, k * 5 + 3)
                s.word(i_type(1, 8, 24, 0), 'mtsab $8, 0')
                s.cover('mtsab')
            s.c128(8, a)
            s.c128(9, b)
            if name in hilo_ops:
                # accumulators with LO's words below 2^31 (see the model's note on PMADDW)
                s.c128(11, s.rng.getrandbits(128) & 0x7FFFFFFF_7FFFFFFF_7FFFFFFF_7FFFFFFF)
                s.c128(12, s.rng.getrandbits(128) & 0x7FFFFFFF_7FFFFFFF_7FFFFFFF_7FFFFFFF)
                s.word(mmi(41, 11, 0, 0, MMI3['pmthi']), 'pmthi $11')
                s.word(mmi(41, 12, 0, 0, MMI3['pmtlo']), 'pmtlo $12')
            s.c128(10, 0xDEADBEEF_DEADBEEF_DEADBEEF_DEADBEEF)
            s.word(mmi_op(name, 10, 8, 9), f'{name} $10, $8, $9')
            s.s128(10, f'{name}#{k}')
            if name in hilo_ops and name not in ('phmadh', 'phmsbh'):
                s.word(mmi(9, 0, 0, 13, MMI2['pmfhi']), 'pmfhi $13')
                s.word(mmi(9, 0, 0, 14, MMI2['pmflo']), 'pmflo $14')
                s.s128(13, f'{name}#{k}.hi')
                s.s128(14, f'{name}#{k}.lo')
    s.cover('pmfhi', 'pmflo', 'pmthi', 'pmtlo', 'mtsah', 'mfsa', 'mtsa')
    # divisions with non-zero divisors
    for name, fn in (('pdivw', 9), ('pdivuw', 41), ('pdivbw', 9)):
        s.cover(name)
        for k in range(3):
            a = s.v128()
            b = s.v128() | 0x00010001_00010001_00010001_00010001
            if name == 'pdivbw':
                b = (b & ~0xFFFF) | (s.rng.randrange(1, 0x7FFF) * s.rng.choice([1, -1]) & 0xFFFF)
            s.c128(8, a)
            s.c128(9, b)
            s.word(mmi_op(name, 0, 8, 9), f'{name} $8, $9')
            s.word(mmi(9, 0, 0, 13, MMI2['pmfhi']), 'pmfhi $13')
            s.word(mmi(9, 0, 0, 14, MMI2['pmflo']), 'pmflo $14')
            s.s128(13, f'{name}#{k}.hi')
            s.s128(14, f'{name}#{k}.lo')
    # shifts by immediates
    for name, fn in (('psllh', 52), ('psrlh', 54), ('psrah', 55), ('psllw', 60), ('psrlw', 62), ('psraw', 63)):
        s.cover(name)
        for k, sa in enumerate((0, 1, 15, 31) if fn >= 60 else (0, 1, 8, 15)):
            s.c128(9, s.v128())
            s.word(mmi(fn, 0, 9, 10, sa), f'{name} $10, $9, {sa}')
            s.s128(10, f'{name}#{k}')
    # PMFHL / PMTHL
    for fmt, nm in enumerate(['lw', 'uw', 'slw', 'lh', 'sh']):
        s.cover('pmfhl.' + nm)
        for k in range(2):
            hi, lo = s.v128(), s.v128()
            if k == 1:
                hi, lo = 0x00000000_7FFFFFFF_FFFFFFFF_00000001, 0x00010000_80000000_00007FFF_FFFF8000
            s.c128(11, hi)
            s.c128(12, lo)
            s.word(mmi(41, 11, 0, 0, MMI3['pmthi']), 'pmthi $11')
            s.word(mmi(41, 12, 0, 0, MMI3['pmtlo']), 'pmtlo $12')
            s.word(mmi(48, 0, 0, 10, fmt), f'pmfhl.{nm} $10')
            s.s128(10, f'pmfhl.{nm}#{k}')
    s.cover('pmthl.lw')
    s.c128(8, 0x44444444_33333333_22222222_11111111)
    s.c128(11, M128)
    s.word(mmi(41, 11, 0, 0, MMI3['pmthi']), 'pmthi $11')
    s.word(mmi(41, 11, 0, 0, MMI3['pmtlo']), 'pmtlo $11')
    s.word(mmi(49, 8, 0, 0, 0), 'pmthl.lw $8')
    s.word(mmi(9, 0, 0, 13, MMI2['pmfhi']), 'pmfhi $13')
    s.word(mmi(9, 0, 0, 14, MMI2['pmflo']), 'pmflo $14')
    s.s128(13, 'pmthl.hi')
    s.s128(14, 'pmthl.lo')
    # SA: MTSAH, MTSA/MFSA round trip, then QFSRV by halfwords
    s.c64(8, 3)
    s.word(i_type(1, 8, 25, 1), 'mtsah $8, 1')
    s.c128(8, 0x0F0E0D0C_0B0A0908_07060504_03020100)
    s.c128(9, 0x1F1E1D1C_1B1A1918_17161514_13121110)
    s.word(mmi_op('qfsrv', 10, 8, 9), 'qfsrv $10, $8, $9')
    s.s128(10, 'mtsah+qfsrv')
    s.word(r_type(0, 0, 0, 11, 0, 40), 'mfsa $11')
    s.c64(12, 0)
    s.word(r_type(0, 12, 0, 0, 0, 41), 'mtsa $12')
    s.word(mmi_op('qfsrv', 10, 8, 9), 'qfsrv $10, $8, $9')
    s.s128(10, 'mtsa0+qfsrv')
    s.word(r_type(0, 11, 0, 0, 0, 41), 'mtsa $11')
    s.word(mmi_op('qfsrv', 10, 8, 9), 'qfsrv $10, $8, $9')
    s.s128(10, 'mfsa-mtsa+qfsrv')
    s.end_group()


def g_fpu(s):
    s.begin_group('fpu')
    one, two, half = f32(1.0), f32(2.0), f32(0.5)
    big = 0x7F7FFFFF
    fmax = 0x7FFFFFFF
    exp255 = 0x7F800000  # 2^128 on the PS2: a number, not infinity
    den = 0x00000001
    tiny = 0x00800000
    cases = {
        'add.s': [(one, two), (f32(1.5), f32(-0.25)), (big, big), (exp255, 0xFF000000), (den, one), (one, f32(-1.0)),
                  (one, 0x33C00000), (f32(-3.0), f32(-4.0)), (exp255, exp255)],
        'sub.s': [(one, two), (big, f32(-1e38)), (big | 0x80000000, big), (tiny, 0x00C00000)],
        'mul.s': [(two, f32(3.0)), (big, two), (exp255, half), (tiny, half), (den, two), (f32(-1.5), f32(4.0)),
                  (0x5F000000, 0x5F000000), (0x1F000000, 0x1F000000)],
        'div.s': [(one, two), (f32(-9.0), f32(3.0)), (one, 0), (0, 0), (f32(-1.0), 0x80000000), (exp255, two),
                  (one, den)],
        'sqrt.s': [(0, f32(4.0)), (0, f32(-16.0)), (0, f32(2.25)), (0, exp255)],
        'rsqrt.s': [(one, f32(4.0)), (f32(3.0), f32(9.0)), (f32(-2.0), f32(16.0))],
        'max.s': [(one, two), (f32(-1.0), f32(-2.0)), (exp255, big), (fmax, exp255)],
        'min.s': [(one, two), (f32(-1.0), f32(-2.0)), (f32(-3.0), f32(3.0))],
    }
    fns = {'add.s': 0, 'sub.s': 1, 'mul.s': 2, 'div.s': 3, 'sqrt.s': 4, 'rsqrt.s': 22, 'max.s': 40,
           'min.s': 41}
    for op, pairs in cases.items():
        s.cover(op)
        for k, (a, b) in enumerate(pairs):
            s.cf(1, a)
            s.cf(2, b)
            s.word(cop1s(fns[op], 3, 1, 2), f'{op} $f3, $f1, $f2')
            s.sf(3, f'{op}#{k}')
    for op, fn in (('abs.s', 5), ('mov.s', 6), ('neg.s', 7)):
        s.cover(op)
        for k, a in enumerate([f32(-2.5), exp255, 0x80000000, den]):
            s.cf(1, a)
            s.word(cop1s(fn, 3, 1, 0), f'{op} $f3, $f1')
            s.sf(3, f'{op}#{k}')
    s.cover('cvt.w.s', 'cvt.s.w', 'mtc1', 'mfc1', 'lwc1', 'swc1', 'cfc1', 'ctc1')
    for k, a in enumerate([f32(3.75), f32(-3.75), 0x4F000000, 0xCF000000, exp255, 0xFF800000, f32(0.5), den]):
        s.cf(1, a)
        s.word(cop1s(36, 3, 1, 0), 'cvt.w.s $f3, $f1')
        s.sf(3, f'cvt.w.s#{k}')
    for k, a in enumerate([5, 0xFFFFFFF9, 0, 0x01000000, 0x7FFFFF80]):
        s.c64(8, a)
        s.a('mtc1 $8, $f1')
        s.word(r_type(17, 20, 0, 1, 3, 32), 'cvt.s.w $f3, $f1')
        s.sf(3, f'cvt.s.w#{k}')
    s.c64(8, 0x80000001)
    s.a('mtc1 $8, $f4', 'mfc1 $9, $f4')
    s.s64(9, 'mfc1-sign')
    # the ACC operations
    acc_cases = [('adda.s', 24, f32(1.5), f32(2.0)), ('suba.s', 25, f32(1.5), f32(2.0)), ('mula.s', 26, f32(3.0), f32(-2.0))]
    for op, fn, a, b in acc_cases:
        s.cover(op, 'madd.s', 'msub.s', 'madda.s', 'msuba.s')
        s.cf(1, a)
        s.cf(2, b)
        s.word(cop1s(fn, 0, 1, 2), f'{op} $f1, $f2')
        s.cf(4, f32(4.0))
        s.cf(5, f32(0.25))
        s.word(cop1s(28, 3, 4, 5), 'madd.s $f3, $f4, $f5')
        s.sf(3, f'{op}+madd.s')
        s.word(cop1s(29, 3, 4, 5), 'msub.s $f3, $f4, $f5')
        s.sf(3, f'{op}+msub.s')
        s.word(cop1s(30, 0, 4, 5), 'madda.s $f4, $f5')
        s.word(cop1s(30, 0, 4, 5), 'madda.s $f4, $f5')
        s.word(cop1s(28, 3, 0, 0), 'madd.s $f3, $f0, $f0')
        s.sf(3, f'{op}+madda.s')
        s.word(cop1s(31, 0, 4, 5), 'msuba.s $f4, $f5')
        s.cf(0, 0)
        s.word(cop1s(28, 3, 0, 0), 'madd.s $f3, $f0, $f0')
        s.sf(3, f'{op}+msuba.s')
    # MADD.S clamps: ACC = max, + max*1
    s.cf(1, big)
    s.cf(2, one)
    s.word(cop1s(26, 0, 1, 2), 'mula.s $f1, $f2')
    s.word(cop1s(28, 3, 1, 2), 'madd.s $f3, $f1, $f2')
    s.sf(3, 'madd.s-overflow')
    # compares and the condition bit
    cmp_ = {'c.f.s': 48, 'c.eq.s': 50, 'c.lt.s': 52, 'c.le.s': 54}
    for op, fn in cmp_.items():
        s.cover(op, 'bc1t', 'bc1f', 'bc1tl', 'bc1fl')
        for k, (a, b) in enumerate([(one, two), (two, one), (one, one), (f32(-0.0), 0), (exp255, big)]):
            s.cf(1, a)
            s.cf(2, b)
            s.word(cop1s(fn, 0, 1, 2), f'{op} $f1, $f2')
            s.a('cfc1 $9, $31')
            s.a('lui $8, 0x80', 'and $9, $9, $8')
            lt, lf = s.new_label(), s.new_label()
            s.a('daddiu $10, $0, 0')
            s.a(f'bc1t {lt}', 'daddiu $10, $10, 1', 'daddiu $10, $10, 0x10')
            s.label(lt)
            s.a(f'bc1fl {lf}', 'daddiu $10, $10, 0x100', 'daddiu $10, $10, 0x1000')
            s.label(lf)
            s.a('dsll32 $10, $10, 0', 'or $10, $10, $9')
            s.s64(10, f'{op}#{k}')
    s.end_group()


def g_vu0(s):
    s.begin_group('vu0')
    one, two = f32(1.0), f32(2.0)
    big, exp255 = 0x7F7FFFFF, 0x7F800000
    va = [f32(1.0), f32(-2.0), f32(3.5), f32(0.25)]
    vb = [f32(4.0), f32(2.0), f32(-3.5), f32(8.0)]
    vc = [0x7FFFFFFF, exp255, 0x00000001, f32(-1.0)]
    # vd.y keeps exp255 - vd.y exact: how the adder truncates a far smaller operand is not
    # documented, so the suite does not depend on it
    vd = [0x7FFFFFFF, 0x7F000000, one, f32(1.0)]
    s.cvf(1, va)
    s.cvf(2, vb)
    s.cvf(3, vc)
    s.cvf(4, vd)
    s.c64(8, 0)
    s.word(cop2_ctl(6, 8, 16), 'ctc2 $8, $vi16 (clear sticky)')

    def flags(name):
        s.word(cop2_ctl(2, 9, 17), 'cfc2 $9, $vi17 (MAC)')
        s.word(cop2_ctl(2, 10, 16), 'cfc2 $10, $vi16 (status)')
        s.a('andi $10, $10, 0x3CF', 'dsll32 $10, $10, 0', 'or $9, $9, $10')
        s.s64(9, name + '.flags')

    for op in ('vadd', 'vsub', 'vmul', 'vmax', 'vmini'):
        s.cover(op)
        for k, (x, y, dest) in enumerate([(1, 2, 'xyzw'), (1, 2, 'xz'), (3, 4, 'xyzw'), (2, 1, 'w'),
                                          (1, 1, 'xyzw')]):
            s.cvf(5, [0xAAAAAAAA] * 4)
            s.word(vu(VU3[op], dest, 5, x, y), f'{op}.{dest} $vf5, $vf{x}, $vf{y}')
            s.svf(5, f'{op}#{k}')
            if op not in ('vmax', 'vmini'):
                flags(f'{op}#{k}')
    for op in ('vadd', 'vsub', 'vmul', 'vmadd', 'vmax', 'vmini'):
        s.cover(op + 'bc')
        for bc in range(4):
            s.word(vux(VUX['vmula'], 'xyzw', 1, 2), 'vmula $vf1, $vf2')
            s.cvf(5, [0xAAAAAAAA] * 4)
            s.word(vu(VUBC[op] | bc, 'xyzw', 5, 1, 2), f'{op}{"xyzw"[bc]} $vf5, $vf1, $vf2')
            s.svf(5, f'{op}bc#{bc}')
    s.cover('vmula', 'vmadd', 'vmsub', 'vadda', 'vmadda', 'vmulabc', 'vmaddabc')
    s.word(vux(VUX['vmula'], 'xyzw', 1, 2), 'vmula $vf1, $vf2')
    s.word(vu(VU3['vmadd'], 'xyzw', 5, 2, 2), 'vmadd $vf5, $vf2, $vf2')
    s.svf(5, 'vmula+vmadd')
    s.word(vu(VU3['vmsub'], 'xyz', 5, 1, 1), 'vmsub.xyz $vf5, $vf1, $vf1')
    s.svf(5, 'vmula+vmsub')
    s.word(vux(VUX['vadda'], 'xyzw', 1, 2), 'vadda $vf1, $vf2')
    s.word(vux(VUX['vmadda'], 'xyzw', 2, 1), 'vmadda $vf2, $vf1')
    s.word(vu(VU3['vmadd'], 'xyzw', 5, 0, 0), 'vmadd $vf5, $vf0, $vf0')
    s.svf(5, 'vadda+vmadda')
    s.word(vux(VUX['vmulabc'] | 0, 'xyzw', 1, 2) | 2, 'vmulaz $vf1, $vf2')
    s.word(vux(VUX['vmaddabc'] | 0, 'xyzw', 2, 1) | 1, 'vmadday $vf2, $vf1')
    s.word(vu(VU3['vmadd'], 'xyzw', 5, 0, 0), 'vmadd $vf5, $vf0, $vf0')
    s.svf(5, 'vmulabc+vmaddabc')
    # overflow clamps and the O flag; a denormal counts as zero
    s.word(vu(VU3['vadd'], 'xyzw', 5, 3, 4), 'vadd $vf5, $vf3, $vf4')
    s.svf(5, 'vadd-clamp')
    flags('vadd-clamp')
    s.word(vu(VU3['vmul'], 'xyzw', 5, 3, 3), 'vmul $vf5, $vf3, $vf3')
    s.svf(5, 'vmul-clamp')
    flags('vmul-clamp')
    # Q: VDIV, VSQRT, VRSQRT, VWAITQ, read back with CFC2 vi22 and used by VMULq/VADDq
    s.cover('vdiv', 'vsqrt', 'vrsqrt', 'vwaitq', 'vmulq', 'vaddq', 'vmuli', 'vaddi', 'cfc2', 'ctc2')
    for k, (op, fs, fsf, ft, ftf) in enumerate([(0x3BC, 1, 2, 2, 3), (0x3BC, 2, 0, 1, 1), (0x3BD, 0, 0, 2, 0),
                                                (0x3BD, 0, 0, 1, 1), (0x3BE, 1, 0, 2, 0), (0x3BC, 1, 0, 0, 0)]):
        s.word(vux_f(op, fs, fsf, ft, ftf), f'vdiv/vsqrt/vrsqrt #{k}')
        s.word(vux(0x3BF, '', 0, 0), 'vwaitq')
        s.word(cop2_ctl(2, 9, 22), 'cfc2 $9, $vi22 (Q)')
        s.s64(9, f'q#{k}')
    s.word(vux_f(0x3BC, 1, 2, 2, 3), 'vdiv Q, vf1z, vf2w')
    s.word(vux(0x3BF, '', 0, 0), 'vwaitq')
    s.word(vu(VU3['vmulq'], 'xyzw', 5, 2, 0), 'vmulq $vf5, $vf2, Q')
    s.svf(5, 'vmulq')
    s.word(vu(VU3['vaddq'], 'xyw', 5, 1, 0), 'vaddq.xyw $vf5, $vf1, Q')
    s.svf(5, 'vaddq')
    s.c64(8, f32(-0.5))
    s.word(cop2_ctl(6, 8, 21), 'ctc2 $8, $vi21 (I)')
    s.word(vu(VU3['vmuli'], 'xyzw', 5, 2, 0), 'vmuli $vf5, $vf2, I')
    s.svf(5, 'vmuli')
    s.word(vu(VU3['vaddi'], 'xyzw', 5, 2, 0), 'vaddi $vf5, $vf2, I')
    s.svf(5, 'vaddi')
    s.word(cop2_ctl(2, 9, 21), 'cfc2 $9, $vi21')
    s.s64(9, 'cfc2-i')
    # cross product: VOPMULA + VOPMSUB
    s.cover('vopmula', 'vopmsub')
    s.cvf(5, [0xAAAAAAAA] * 4)
    s.word(vux(VUX['vopmula'], 'xyz', 1, 2), 'vopmula.xyz ACC, $vf1, $vf2')
    s.word(vu(0x2E, 'xyz', 5, 2, 1), 'vopmsub.xyz $vf5, $vf2, $vf1')
    s.svf(5, 'cross')
    # conversions
    for op in ('vftoi0', 'vftoi4', 'vftoi12', 'vftoi15'):
        s.cover(op)
        s.cvf(6, [f32(1.75), f32(-2.5), f32(70000.0), 0x7F000000])
        s.word(vux(VUX[op], 'xyzw', 6, 5), f'{op} $vf5, $vf6')
        s.svf(5, op)
    for op in ('vitof0', 'vitof4', 'vitof12', 'vitof15'):
        s.cover(op)
        s.cvf(6, [7, 0xFFFFFFF0, 0x8000, 0x40000])
        s.word(vux(VUX[op], 'xyzw', 6, 5), f'{op} $vf5, $vf6')
        s.svf(5, op)
    for op, dest in (('vabs', 'xyzw'), ('vmove', 'xw'), ('vmr32', 'xyzw')):
        s.cover(op)
        s.cvf(5, [0xAAAAAAAA] * 4)
        s.word(vux(VUX[op], dest, 1, 5), f'{op}.{dest} $vf5, $vf1')
        s.svf(5, op)
    # VCLIP: three tests shift into the clip flag
    s.cover('vclip')
    s.c64(8, 0)
    s.word(cop2_ctl(6, 8, 18), 'ctc2 $8, $vi18')
    for k, (p, wv) in enumerate([([f32(2.0), f32(-2.0), f32(0.5), 0], f32(1.0)),
                                 ([f32(0.5), f32(5.0), f32(-5.0), 0], f32(-4.0)),
                                 ([f32(-9.0), f32(0.0), f32(9.0), 0], f32(8.5))]):
        s.cvf(6, p)
        s.cvf(7, [0, 0, 0, wv])
        s.word(vux(VUX['vclip'], 'xyz', 6, 7), 'vclipw.xyz $vf6, $vf7')
    s.word(cop2_ctl(2, 9, 18), 'cfc2 $9, $vi18')
    s.s64(9, 'vclip')
    # integer registers: CTC2/CFC2, VIADD, VISUB, VIADDI, VIAND, VIOR, VMTIR, VMFIR
    s.cover('viadd', 'visub', 'viaddi', 'viand', 'vior', 'vmtir', 'vmfir')
    s.c64(8, 0x1234)
    s.word(cop2_ctl(6, 8, 1), 'ctc2 $8, $vi1')
    s.c64(8, 0x0F0F)
    s.word(cop2_ctl(6, 8, 2), 'ctc2 $8, $vi2')
    for k, w in enumerate([vu(0x30, '', 3, 1, 2), vu(0x31, '', 3, 1, 2), vu(0x32, '', 0x1D, 1, 3),
                           vu(0x34, '', 3, 1, 2), vu(0x35, '', 3, 1, 2), vu(0x31, '', 3, 2, 1)]):
        s.word(w, f'vi op #{k}')
        s.word(cop2_ctl(2, 9, 3), 'cfc2 $9, $vi3')
        s.s64(9, f'vi#{k}')
    s.cvf(6, [0x00018765, f32(1.0), 0x12345678, 0])
    s.word(vux_f(0x3FC, 6, 2, 4, 0), 'vmtir $vi4, $vf6z')
    s.word(cop2_ctl(2, 9, 4), 'cfc2 $9, $vi4')
    s.s64(9, 'vmtir')
    s.word(vux_f(0x3FC, 6, 0, 4, 0), 'vmtir $vi4, $vf6x')
    s.cvf(5, [0xAAAAAAAA] * 4)
    s.word(vux(0x3FD, 'xyw', 4, 5), 'vmfir.xyw $vf5, $vi4')
    s.svf(5, 'vmfir')
    # QMFC2 / QMTC2 and the fixed vf0
    s.cover('qmfc2', 'qmtc2', 'lqc2', 'sqc2')
    s.c128(8, 0x0123456789ABCDEF_FEDCBA9876543210)
    s.word(cop2_ctl(5, 8, 7), 'qmtc2 $8, $vf7')
    s.word(cop2_ctl(1, 9, 7), 'qmfc2 $9, $vf7')
    s.s128(9, 'qmtc2+qmfc2')
    s.word(cop2_ctl(1, 9, 0), 'qmfc2 $9, $vf0')
    s.s128(9, 'vf0')
    s.word(cop2_ctl(5, 8, 0), 'qmtc2 $8, $vf0')
    s.svf(0, 'vf0-after-write')
    s.end_group()


GROUPS = [g_alu, g_shift, g_muldiv, g_branch, g_mem, g_mmi, g_fpu, g_vu0]


def build_asm(s):
    s.lines += ['.set noreorder', '.set noat', '.set nomacro', '.set oddspreg', '.text', '.globl _start', '_start:']
    s.a(f'lui ${POOLR}, 0x{POOL >> 16:04X}', f'lui ${RESR}, 0x{RESULTS >> 16:04X}',
        f'lui ${SCR}, 0x{SCRATCH >> 16:04X}')
    # the progress word (results area's first slot) counts finished groups
    s.a(f'move $16, ${RESR}', f'daddiu ${RESR}, ${RESR}, 16')
    body = []
    head = s.lines
    s.lines = body
    names = []
    for g in GROUPS:
        names.append(g.__name__[2:])
        g(s)
        s.lines.append(f'# end of group {g.__name__}')
    group_code = s.lines
    s.lines = head
    for i, n in enumerate(names):
        skip = s.new_label()
        s.a(f'lw $17, 0(${POOLR})', f'andi $17, $17, {1 << i}', f'beq $17, $0, {skip}', 'nop')
        s.a(f'jal group_{n}', 'nop')
        s.label(skip)
        s.a(f'daddiu $17, $0, {i + 1}', 'sw $17, 0($16)')
    s.a(f'lui $17, 0x{DONE_MAGIC >> 16:04X}', f'ori $17, $17, 0x{DONE_MAGIC & 0xFFFF:04X}', 'sw $17, 4($16)')
    # Exit; the runtime stops at its next check, so the program waits in a loop
    s.a('daddiu $3, $0, 4', 'syscall', 'nop')
    s.lines.append('exit_wait:')
    s.a('b exit_wait', 'nop')
    s.lines += group_code
    return names


# ---------------------------------------------------------------- the small linker
def link(obj, pool):
    d = obj
    shoff, = struct.unpack_from('<I', d, 32)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', d, 46)
    secs = [struct.unpack_from('<10I', d, shoff + i * shentsize) for i in range(shnum)]
    strtab_off = secs[shstrndx][4]

    def sname(sec):
        return d[strtab_off + sec[0]:].split(b'\0', 1)[0].decode()
    by = {sname(x): (i, x) for i, x in enumerate(secs)}
    ti, text_sec = by['.text']
    text = bytearray(d[text_sec[4]:text_sec[4] + text_sec[5]])
    symtab = by['.symtab'][1]
    syms = [struct.unpack_from('<IIIBBH', d, symtab[4] + i * 16) for i in range(symtab[5] // 16)]
    for name in ('.data', '.bss', '.rodata'):
        if name in by and by[name][1][5]:
            raise SystemExit(f'unexpected section {name}')

    def symval(i):
        st_name, value, size, info, other, shndx = syms[i]
        if shndx != ti:
            raise SystemExit(f'relocation against a symbol outside .text ({i})')
        return TEXT + value
    if '.rel.text' in by:
        rel = by['.rel.text'][1]
        ents = [struct.unpack_from('<II', d, rel[4] + i * 8) for i in range(rel[5] // 8)]
        pending_hi = []
        for off, info in ents:
            typ, sym = info & 0xFF, info >> 8
            S = symval(sym)
            insn, = struct.unpack_from('<I', text, off)
            if typ == 4:  # R_MIPS_26
                A = (insn & 0x3FFFFFF) << 2
                v = ((A | ((TEXT + off) & 0xF0000000)) + S) >> 2
                insn = (insn & ~0x3FFFFFF) | (v & 0x3FFFFFF)
                struct.pack_into('<I', text, off, insn)
            elif typ == 5:  # R_MIPS_HI16: resolved with the next LO16
                pending_hi.append((off, S))
            elif typ == 6:  # R_MIPS_LO16
                lo = insn & 0xFFFF
                for hoff, hS in pending_hi:
                    hinsn, = struct.unpack_from('<I', text, hoff)
                    ahl = ((hinsn & 0xFFFF) << 16) + (lo - 0x10000 if lo & 0x8000 else lo)
                    v = hS + ahl
                    struct.pack_into('<I', text, hoff, (hinsn & ~0xFFFF) | (((v + 0x8000) >> 16) & 0xFFFF))
                pending_hi = []
                v = S + (lo - 0x10000 if lo & 0x8000 else lo)
                struct.pack_into('<I', text, off, (insn & ~0xFFFF) | (v & 0xFFFF))
            else:
                raise SystemExit(f'relocation type {typ}')
    # ELF: header, two program headers, a .text section header for the recompiler
    ehdr = 52
    ph = 32
    text_off = 0x1000
    pool_off = text_off + ((len(text) + 0xFFF) & ~0xFFF)
    shstr = b'\0.text\0.shstrtab\0'
    shstr_off = pool_off + len(pool)
    sh_off = (shstr_off + len(shstr) + 3) & ~3
    out = bytearray(sh_off + 3 * 40)
    out[:16] = b'\x7fELF\x01\x01\x01' + bytes(9)
    struct.pack_into('<HHIIIIIHHHHHH', out, 16, 2, 8, 1, TEXT, ehdr, sh_off, 0x20924001, ehdr, ph, 2, 40, 3, 2)
    struct.pack_into('<8I', out, ehdr, 1, text_off, TEXT, TEXT, len(text), len(text), 5, 0x1000)
    struct.pack_into('<8I', out, ehdr + ph, 1, pool_off, POOL, POOL, len(pool), END - POOL, 6, 0x1000)
    out[text_off:text_off + len(text)] = text
    out[pool_off:pool_off + len(pool)] = pool
    out[shstr_off:shstr_off + len(shstr)] = shstr
    struct.pack_into('<10I', out, sh_off + 40, 1, 1, 6, TEXT, text_off, len(text), 0, 0, 4, 0)
    struct.pack_into('<10I', out, sh_off + 80, 7, 3, 0, 0, shstr_off, len(shstr), 0, 0, 1, 0)
    return bytes(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--clang', default='clang')
    ap.add_argument('--eerecomp', help='also recompile: eerecomp writes <out>/cpp, and <out>/suite_all.cpp '
                    'includes every unit (their count follows the code size)')
    ap.add_argument('--vurecomp', help='writes the (empty) VU1 program table next to the units')
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    s = Suite()
    groups = build_asm(s)
    asm = '\n'.join(s.lines) + '\n'
    (args.out / 'suite.s').write_text(asm)
    obj = args.out / 'suite.o'
    subprocess.run([args.clang, '--target=mipsel-unknown-elf', '-march=mips3', '-mabi=o32', '-c',
                    str(args.out / 'suite.s'), '-o', str(obj)], check=True)
    assert len(s.pool) <= RESULTS - POOL
    assert 16 + 16 * len(s.slots) <= SCRATCH - RESULTS
    (args.out / 'suite.elf').write_bytes(link(obj.read_bytes(), bytes(s.pool)))
    (args.out / 'slots.json').write_text(json.dumps({
        'results': RESULTS, 'pool': POOL, 'slots': s.slots, 'groups': groups, 'done_magic': DONE_MAGIC,
        'covered': sorted(s.covered)}, indent=0))
    print(f'{len(s.slots)} result slots, {len(s.covered)} instructions, {len(groups)} groups')
    if args.eerecomp:
        cpp = args.out / 'cpp'
        for old in cpp.glob('*') if cpp.exists() else []:
            old.unlink()
        r = subprocess.run([args.eerecomp, str(args.out / 'suite.elf'), '--out', str(cpp)], check=True,
                           capture_output=True, text=True)
        print(r.stdout.strip().splitlines()[-1] if r.stdout.strip() else 'eerecomp: no output')
        if args.vurecomp:
            novu = args.out / 'no_vu1'
            novu.mkdir(exist_ok=True)
            subprocess.run([args.vurecomp, str(novu), str(cpp)], check=True, capture_output=True)
        units = sorted(p.name for p in cpp.glob('*.cpp'))
        (args.out / 'suite_all.cpp').write_text(
            '// generated by gen_suite.py: every unit eerecomp wrote for the conformance program\n' +
            ''.join(f'#include "{u}"\n' for u in units))


if __name__ == '__main__':
    main()
