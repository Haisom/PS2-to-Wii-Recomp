#!/usr/bin/env python3
"""machine_program.py <out> [<clang>]: a synthetic EE program for the paths where the host's byte order matters.

Writes <out>/machine.elf: scalar, unaligned and 128-bit loads and stores, MMI, the FPU, VU0 macro mode and its data
memory, VIF0/VIF1 unpacks, a VU1 micro program with XGKICK, and GIF DMA that draws and uploads CT32/CT16/T8/T4 images.
Results land in RAM from 0x00200000. tests/check_ee.sh runs it on a little-endian and a big-endian host and compares main
memory and the pictures byte for byte. No game data: every value here is synthetic. From WiiLibs.
"""
import struct
import subprocess
import sys
from pathlib import Path

DATA = 0x00180000
RES = 0x00200000

out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)

# ---------------------------------------------------------------- data blob
data = bytearray(0x10000)
labels = {}


def place(name, offset, blob):
    data[offset:offset + len(blob)] = blob
    labels[name] = DATA + offset


# 0x0000: 64 bytes of a byte ramp with distinct values per byte
place('ramp', 0x0000, bytes((i * 37 + 11) & 0xFF for i in range(256)))
# 0x0100: floats
place('floats', 0x0100, struct.pack('<8f', 1.5, -2.25, 3.0e5, 0.125, 7.0, -0.5, 1.0e-3, 12345.678))
# 0x0140: integers for cvt
place('ints', 0x0140, struct.pack('<4i', 7, -9, 100000, -2))


def qw(lo, hi):
    return struct.pack('<QQ', lo & (2**64 - 1), hi & (2**64 - 1))


def giftag(nloop, eop, flg, nreg, regs, prim=None):
    lo = nloop | (eop << 15) | (flg << 58) | ((nreg & 15) << 60)
    if prim is not None:
        lo |= (1 << 46) | (prim << 47)
    return qw(lo, regs)


def ad(addr, value):
    return qw(value, addr)


def xyz(x, y, z=0):
    return (x << 4) | ((y << 4) << 16) | (z << 32)


def uv(u, v):
    return (u << 4) | ((v << 4) << 16)


def rgbaq(r, g, b, a=0x80):
    return r | (g << 8) | (b << 16) | (a << 24) | (0x3F800000 << 32)


def image(dbp, dbw, dpsm, x, y, w, h, payload):
    pk = bytearray()
    regs = [ad(0x50, (dbp << 32) | (dbw << 48) | (dpsm << 56)), ad(0x51, (x << 32) | (y << 48)),
            ad(0x52, w | (h << 32)), ad(0x53, 0)]
    pk += giftag(len(regs), 0, 0, 1, 0xE) + b''.join(regs)
    assert len(payload) % 16 == 0
    pk += giftag(len(payload) // 16, 0, 2, 0, 0) + payload
    return pk


gif = bytearray()
setup = [ad(0x4C, 0 | (10 << 16)), ad(0x40, 639 << 16 | (447 << 48)), ad(0x18, 0), ad(0x47, 0),
         ad(0x4E, 0x100 | (1 << 32)), ad(0x1A, 1), ad(0x14, 0), ad(0x08, 0)]
gif += giftag(len(setup), 0, 0, 1, 0xE) + b''.join(setup)
draw = [ad(0x00, 6), ad(0x01, rgbaq(0xFF, 0x40, 0x20)), ad(0x05, xyz(16, 16)), ad(0x05, xyz(200, 100)),
        ad(0x00, 3 | (1 << 3)), ad(0x01, rgbaq(0xFF, 0, 0)), ad(0x05, xyz(20, 300)),
        ad(0x01, rgbaq(0, 0xFF, 0)), ad(0x05, xyz(260, 300)), ad(0x01, rgbaq(0, 0, 0xFF)), ad(0x05, xyz(140, 420))]
gif += giftag(len(draw), 0, 0, 1, 0xE) + b''.join(draw)
# CT32 image straight into the frame
px32 = b''.join(struct.pack('<I', (x * 16) | ((y * 16) << 8) | (((x ^ y) * 16) << 16) | 0x80000000)
                for y in range(16) for x in range(16))
gif += image(0, 10, 0, 300, 40, 16, 16, px32)
# CT16 texture, decal sprite
px16 = b''.join(struct.pack('<H', (x * 2) | ((y * 2) << 5) | (((x + y) & 31) << 10) | 0x8000)
                for y in range(16) for x in range(16))
gif += image(0x2000, 1, 0x02, 0, 0, 16, 16, px16)
tex = [ad(0x06, 0x2000 | (1 << 14) | (0x02 << 20) | (4 << 26) | (4 << 30) | (1 << 34) | (1 << 35)),
       ad(0x00, 6 | (1 << 4) | (1 << 8)), ad(0x03, uv(0, 0)), ad(0x05, xyz(320, 120)),
       ad(0x03, uv(16, 16)), ad(0x05, xyz(384, 184))]
gif += giftag(len(tex), 0, 0, 1, 0xE) + b''.join(tex)
# T8 texture with a CT32 CLUT (16x16 entries)
clut8 = b''.join(struct.pack('<I', (i * 7 & 0xFF) | ((255 - i) << 8) | ((i * 3 & 0xFF) << 16) | 0x80000000) for i in range(256))
gif += image(0x2100, 1, 0x00, 0, 0, 16, 16, clut8)
t8 = bytes((x * 16 + y * 5) & 0xFF for y in range(16) for x in range(16))
gif += image(0x2200, 2, 0x13, 0, 0, 16, 16, t8)
tex8 = [ad(0x06, 0x2200 | (2 << 14) | (0x13 << 20) | (4 << 26) | (4 << 30) | (1 << 34) | (1 << 35) | (0x2100 << 37) | (1 << 61)),
        ad(0x00, 6 | (1 << 4) | (1 << 8)), ad(0x03, uv(0, 0)), ad(0x05, xyz(420, 120)),
        ad(0x03, uv(16, 16)), ad(0x05, xyz(484, 184))]
gif += giftag(len(tex8), 0, 0, 1, 0xE) + b''.join(tex8)
# T4 texture with a CT32 CLUT (8x2 entries)
clut4 = b''.join(struct.pack('<I', (i * 16) | ((i * 9 & 0xFF) << 8) | (0xC0 << 16) | 0x80000000) for i in range(16))
gif += image(0x2400, 1, 0x00, 0, 0, 8, 2, clut4)
t4 = bytes((((x + y) & 15) | (((x * 3 + y) & 15) << 4)) for y in range(16) for x in range(8))
gif += image(0x2300, 2, 0x14, 0, 0, 16, 16, t4)
tex4 = [ad(0x06, 0x2300 | (2 << 14) | (0x14 << 20) | (4 << 26) | (4 << 30) | (1 << 34) | (1 << 35) | (0x2400 << 37) | (1 << 61)),
        ad(0x00, 6 | (1 << 4) | (1 << 8)), ad(0x03, uv(0, 0)), ad(0x05, xyz(500, 120)),
        ad(0x03, uv(16, 16)), ad(0x05, xyz(564, 184))]
gif += giftag(len(tex4), 0, 0, 1, 0xE) + b''.join(tex4)
# a near sprite with holes (every other 4x4 texels has alpha 0, which the alpha test drops), then a far one behind it: it
# shows through the holes, as what the test drops leaves no depth
cut = b''.join(struct.pack('<I', 0x0000C0C0 | (0x80000000 if (x // 4 + y // 4) & 1 else 0)) for y in range(16) for x in range(16))
gif += image(0x2500, 1, 0x00, 0, 0, 16, 16, cut)
depth_test = (1 << 16) | (2 << 17)
# (the depth cleared there first, as a game does: a sprite of depth 0 that always passes and writes no colour)
holes = [ad(0x4E, 0x100), ad(0x47, (1 << 16) | (1 << 17)), ad(0x4C, (10 << 16) | (0xFFFFFFFF << 32)), ad(0x00, 6),
         ad(0x05, xyz(400, 200)), ad(0x05, xyz(504, 298)), ad(0x4C, 10 << 16), ad(0x47, 1 | (6 << 1) | (0x40 << 4) | depth_test),
         ad(0x06, 0x2500 | (1 << 14) | (4 << 26) | (4 << 30) | (1 << 34) | (1 << 35)),
         ad(0x00, 6 | (1 << 4) | (1 << 8)), ad(0x03, uv(0, 0)), ad(0x05, xyz(420, 220, 0x800000)),
         ad(0x03, uv(16, 16)), ad(0x05, xyz(484, 284, 0x800000)),
         ad(0x47, depth_test), ad(0x00, 6), ad(0x01, rgbaq(0xE0, 0x20, 0xA0)), ad(0x05, xyz(410, 210, 0x400000)), ad(0x05, xyz(494, 294, 0x400000)),
         ad(0x47, 0), ad(0x4E, 0x100 | (1 << 32))]
gif += giftag(len(holes), 1, 0, 1, 0xE) + b''.join(holes)
assert len(gif) % 16 == 0
place('gif', 0x1000, gif)
labels['gif_qwc'] = len(gif) // 16

# VU1 micro program: (lower, upper) pairs
NOPU, NOPL, EBIT = 0x000002FF, 0x8000033C, 1 << 30


def lq(dest, ft, is_, imm): return (0x00 << 25) | (dest << 21) | (ft << 16) | (is_ << 11) | (imm & 0x7FF)
def sq(dest, fs, it, imm): return (0x01 << 25) | (dest << 21) | (it << 16) | (fs << 11) | (imm & 0x7FF)
def ilw(dest, it, is_, imm): return (0x04 << 25) | (dest << 21) | (it << 16) | (is_ << 11) | (imm & 0x7FF)
def isw(dest, it, is_, imm): return (0x05 << 25) | (dest << 21) | (it << 16) | (is_ << 11) | (imm & 0x7FF)
def iaddiu(it, is_, imm): return (0x08 << 25) | (((imm >> 11) & 15) << 21) | (it << 16) | (is_ << 11) | (imm & 0x7FF)
def xgkick(is_): return (0x40 << 25) | (is_ << 11) | (27 << 6) | 0x3C
def vu_up(dest, ft, fs, fd, funct): return (dest << 21) | (ft << 16) | (fs << 11) | (fd << 6) | funct
def vu_sp(dest, ft, fs, row, col): return (dest << 21) | (ft << 16) | (fs << 11) | (row << 6) | 0x3C | col


prog = [
    (lq(15, 1, 0, 0), NOPU), (lq(15, 2, 0, 1), NOPU), (iaddiu(1, 0, 20), NOPU),
    (NOPL, vu_up(15, 2, 1, 3, 0x28)),           # ADD vf3, vf1, vf2
    (NOPL, vu_up(15, 2, 1, 4, 0x18)),           # MULx vf4, vf1, vf2x
    (NOPL, vu_sp(15, 5, 3, 5, 1)),              # FTOI4 vf5, vf3
    (NOPL, vu_up(14, 2, 1, 0, 0x2E)),           # OPMSUB.xyz vf0? (dest ignored for vf0)
    (sq(15, 3, 1, 0), NOPU), (sq(15, 4, 1, 1), NOPU), (sq(15, 5, 1, 2), NOPU),
    (isw(4, 1, 1, 3), NOPU), (ilw(4, 2, 1, 3), NOPU), (iaddiu(3, 2, 4), NOPU), (isw(1, 3, 1, 4), NOPU),
    (iaddiu(4, 0, 24), NOPU), (xgkick(4), NOPU),
    (NOPL, NOPU | EBIT), (NOPL, NOPU),
]
vif1 = bytearray()
words = [0, 0x4A000000 | (len(prog) << 16)]
for lo, up in prog:
    words += [lo, up]
words += [0x01000101]
# V4-32 inputs at 0..3
vec = [0x3FC00000, 0xC0100000, 0x40400000, 0x3F800000, 0x41200000, 0x3E800000, 0xBF000000, 0x40000000,
       0x12345678, 0x9ABCDEF0, 0x0F1E2D3C, 0x4B5A6978, 0x00000001, 0x80000000, 0x7FFFFFFF, 0xFFFFFFFF]
words += [0x6C000000 | (4 << 16) | 0] + vec
words += [0x65000000 | (2 << 16) | 4] + [0x8001_7FFF, 0x1234_FEDC]               # V2-16 signed
words += [0x6E000000 | (2 << 16) | 0x4000 | 6] + [0x80FF7F01, 0x0A0B0C0D]        # V4-8 unsigned
words += [0x6F000000 | (2 << 16) | 8] + [0x7C1F_83E0]                            # V4-5
words += [0x68000000 | (2 << 16) | 10] + [0x11111111, 0x22222222, 0x33333333, 0x44444444, 0x55555555, 0x66666666]
words += [0x61000000 | (4 << 16) | 12] + [0x8000_7FFF, 0x0001_FFFE]              # S-16 signed
words += [0x20000000, 0b01_10_11_00_01_10_11_00_00_01_10_11_11_10_01_00]         # STMASK
words += [0x30000000, 0xAAAA0001, 0xBBBB0002, 0xCCCC0003, 0xDDDD0004]             # STROW
words += [0x31000000, 0x0C0C0C0C, 0x0D0D0D0D, 0x0E0E0E0E, 0x0F0F0F0F]             # STCOL
words += [0x7C000000 | (2 << 16) | 16] + list(range(0x100, 0x108))               # V4-32 masked
words += [0x05000001]                                                             # STMOD offset
words += [0x64000000 | (2 << 16) | 18] + [5, 6, 7, 8]                             # V2-32 + row
words += [0x05000000]
# GIF packet for XGKICK at qword 24
kick = giftag(4, 1, 0, 1, 0xE) + ad(0x00, 6) + ad(0x01, rgbaq(0x20, 0xE0, 0x40)) + ad(0x05, xyz(500, 300)) + ad(0x05, xyz(600, 400))
words += [0x6C000000 | (5 << 16) | 24] + list(struct.unpack('<20I', kick))
words += [0x14000000]                                                             # MSCAL 0
while len(words) % 4:
    words.append(0)
vif1 = struct.pack(f'<{len(words)}I', *words)
place('vif1', 0x4000, vif1)
labels['vif1_qwc'] = len(vif1) // 16

vif0w = [0x01000101, 0x6D000000 | (2 << 16) | 4] + [0x0001_8000, 0x7FFF_FFFF, 0x1234_5678, 0x9ABC_DEF0]  # V4-16 signed
vif0w += [0x6C000000 | (1 << 16) | 6] + [0xDEADBEEF, 0x01020304, 0xA0B0C0D0, 0x55AA55AA]
while len(vif0w) % 4:
    vif0w.append(0)
place('vif0', 0x6000, struct.pack(f'<{len(vif0w)}I', *vif0w))
labels['vif0_qwc'] = len(vif0w) * 4 // 16

# ---------------------------------------------------------------- code
A = []


def e(s):
    A.append('    ' + s)


def li(reg, v):
    e(f'lui ${reg}, 0x{(v >> 16) & 0xFFFF:X}')
    e(f'ori ${reg}, ${reg}, 0x{v & 0xFFFF:X}')


res = [0]


def take(n=16):
    at = RES + res[0]
    res[0] += n
    return at


def word(w):
    e(f'.word 0x{w & 0xFFFFFFFF:08X}')


LQ = lambda rt, off, base: 0x78000000 | (base << 21) | (rt << 16) | (off & 0xFFFF)
SQ = lambda rt, off, base: 0x7C000000 | (base << 21) | (rt << 16) | (off & 0xFFFF)
MMI = lambda rd, rs, rt, sub, funct: 0x70000000 | (rs << 21) | (rt << 16) | (rd << 11) | (sub << 6) | funct
COP2 = lambda rs, rt, rd: 0x48000000 | (rs << 21) | (rt << 16) | (rd << 11)
VU = lambda dest, ft, fs, fd, funct: 0x4A000000 | (dest << 21) | (ft << 16) | (fs << 11) | (fd << 6) | funct
VUS = lambda dest, ft, fs, row, col: 0x4A000000 | (dest << 21) | (ft << 16) | (fs << 11) | (row << 6) | 0x3C | col

e('.set noreorder')
e('.set noat')
A.append('.text')
A.append('.globl _start')
A.append('_start:')
li(29, 0x01F00000)
li(4, labels['ramp'])
li(5, RES)

# --- A: scalar loads and stores
for i, (op, size) in enumerate([('lb', 1), ('lbu', 1), ('lh', 2), ('lhu', 2), ('lw', 4), ('lwu', 4), ('ld', 8)]):
    for off in (0, 8):
        at = take(8)
        e(f'{op} $8, {off + (size if size < 8 else 0)}($4)')
        e(f'sd $8, {at - RES}($5)')
li(8, 0x89ABCDEF)
at = take(16)
e(f'sb $8, {at - RES + 1}($5)')
e(f'sh $8, {at - RES + 2}($5)')
e(f'sw $8, {at - RES + 4}($5)')
e('dsll32 $9, $8, 0')
e('or $9, $9, $8')
e(f'sd $9, {at - RES + 8}($5)')
# unaligned
for op in ('lwl', 'lwr', 'ldl', 'ldr'):
    for off in range(8):
        at = take(8)
        li(8, 0x55555555)
        e('dsll32 $9, $8, 0')
        e('or $8, $8, $9')
        e(f'{op} $8, {16 + off}($4)')
        e(f'sd $8, {at - RES}($5)')
for op in ('swl', 'swr', 'sdl', 'sdr'):
    for off in range(8):
        at = take(16)
        e(f'ld $9, 32($4)')
        e(f'sd $9, {at - RES}($5)')
        e(f'sd $9, {at - RES + 8}($5)')
        e(f'ld $8, 48($4)')
        e(f'{op} $8, {at - RES + off}($5)')

# --- B: 128-bit and MMI
word(LQ(8, 64, 4))
word(LQ(9, 80, 4))
at = take()
word(SQ(8, at - RES, 5))
mmi_ops = {
    'paddw': (8, 0), 'psubh': (8, 5), 'pcgtb': (8, 10), 'pextlw': (8, 18), 'ppacw': (8, 19), 'pextlh': (8, 22),
    'ppach': (8, 23), 'paddsb': (8, 24), 'pextlb': (8, 26), 'ppacb': (8, 27), 'pext5': (8, 30), 'ppac5': (8, 31),
    'pabsw': (40, 1), 'pceqh': (40, 6), 'padsbh': (40, 4), 'pextuw': (40, 18), 'pextuh': (40, 22), 'pextub': (40, 26),
    'psllvw': (9, 2), 'pinth': (9, 10), 'pcpyld': (9, 14), 'pand': (9, 18), 'pexeh': (9, 26), 'prevh': (9, 27),
    'pexew': (9, 30), 'prot3w': (9, 31), 'pinteh': (41, 10), 'pcpyud': (41, 14), 'pnor': (41, 19),
    'pexch': (41, 26), 'pcpyh': (41, 27), 'pexcw': (41, 30), 'psravw': (41, 3),
}
for name, (funct, sub) in mmi_ops.items():
    word(MMI(10, 8, 9, sub, funct))
    word(SQ(10, take() - RES, 5))
word(MMI(10, 8, 0, 0, 4))   # plzcw
word(SQ(10, take() - RES, 5))
word(MMI(10, 0, 9, 5, 52))  # psllh 5
word(SQ(10, take() - RES, 5))
word(MMI(10, 0, 9, 7, 63))  # psraw 7
word(SQ(10, take() - RES, 5))
for sa in (0, 3, 7, 12, 15):
    e(f'.word 0x{0x04180000 | (sa & 0xFFFF):08X}')  # mtsab $0, sa
    word(MMI(10, 8, 9, 27, 40))                     # qfsrv
    word(SQ(10, take() - RES, 5))
word(MMI(10, 8, 9, 28, 9))  # pmulth -> lo/hi
word(SQ(10, take() - RES, 5))
for mode in range(5):
    word(MMI(11, 0, 0, mode, 48))  # pmfhl
    word(SQ(11, take() - RES, 5))
word(MMI(0, 8, 0, 0, 49))   # pmthl.lw
word(MMI(11, 0, 0, 8, 9))   # pmfhi
word(SQ(11, take() - RES, 5))
word(MMI(11, 0, 0, 9, 9))   # pmflo
word(SQ(11, take() - RES, 5))
word(0x70000000 | (8 << 21) | (9 << 16) | 24)  # mult1 $8, $9
word(0x70000000 | (12 << 11) | 16)  # mfhi1
e(f'sd $12, {take(8) - RES}($5)')
word(0x70000000 | (12 << 11) | 18)  # mflo1
e(f'sd $12, {take(8) - RES}($5)')
word(0x70000000 | (8 << 21) | 17)   # mthi1 $8
word(MMI(11, 0, 0, 8, 9))           # pmfhi
word(SQ(11, take() - RES, 5))
# scratchpad
li(6, 0x70000000)
word(SQ(8, 0x40, 6))
e('lw $12, 0x44($6)')
e('lh $13, 0x4A($6)')
e(f'sw $12, {take(8) - RES}($5)')
e(f'sw $13, {take(8) - RES}($5)')
word(LQ(11, 0x40, 6))
word(SQ(11, take() - RES, 5))

# --- C: FPU
li(6, labels['floats'])
e('lwc1 $f0, 0($6)')
e('lwc1 $f1, 4($6)')
e('lwc1 $f2, 8($6)')
e('lwc1 $f3, 12($6)')
e('add.s $f4, $f0, $f1')
e('mul.s $f5, $f2, $f3')
e('div.s $f6, $f2, $f1')
e('sqrt.s $f7, $f2')
e('sub.s $f8, $f3, $f0')
for r in range(4, 9):
    e(f'swc1 $f{r}, {take(4) - RES}($5)')
li(6, labels['ints'])
e('lwc1 $f9, 0($6)')
e('lwc1 $f10, 4($6)')
e('cvt.s.w $f9, $f9')
e('cvt.s.w $f10, $f10')
e(f'swc1 $f9, {take(4) - RES}($5)')
e(f'swc1 $f10, {take(4) - RES}($5)')
e('cvt.w.s $f11, $f5')
e(f'swc1 $f11, {take(4) - RES}($5)')
e('mfc1 $12, $f6')
e(f'sw $12, {take(4) - RES}($5)')
word(0x46000000 | (0 << 16) | (1 << 11) | 0x34)  # c.lt.s $f1, $f0 (R5900 encoding)
e('cfc1 $12, $31')
e(f'sw $12, {take(4) - RES}($5)')

# --- D: VU0 macro mode
li(6, labels['floats'])
word(LQ(8, 0, 6))
word(LQ(9, 16, 6))
word(COP2(5, 8, 1))   # qmtc2 $8, vf1
word(COP2(5, 9, 2))   # qmtc2 $9, vf2
vu_ops = [VU(15, 2, 1, 3, 0x28), VU(15, 2, 1, 4, 0x19), VU(15, 2, 1, 5, 0x1B), VU(15, 2, 1, 6, 0x2A),
          VUS(14, 2, 1, 11, 2), VU(14, 1, 2, 7, 0x2E),     # OPMULA / OPMSUB
          VUS(15, 8, 3, 5, 1), VUS(15, 9, 8, 4, 0),         # FTOI4 vf8,vf3; ITOF0 vf9,vf8
          VUS(15, 10, 1, 12, 1),                             # MR32 vf10, vf1
          VUS(5, 11, 2, 12, 0),                              # MOVE.xz vf11, vf2
          0x4A000000 | (1 << 23) | (2 << 16) | (1 << 11) | (14 << 6) | 0x3C,  # DIV Q, vf1x, vf2y
          VU(15, 0, 1, 12, 0x1C)]                            # MULq vf12, vf1, Q
for op in vu_ops:
    word(op)
for vf in range(3, 13):
    word(COP2(1, 10, vf))  # qmfc2 $10, vf
    word(SQ(10, take() - RES, 5))
# lqc2/sqc2 through memory
word(0xD8000000 | (4 << 21) | (13 << 16) | 96)       # lqc2 vf13, 96($4)
word(0xF8000000 | (5 << 21) | (13 << 16) | (take() - RES))  # sqc2 vf13
# VU0 data memory through VI registers
word(VU(0, 1, 0, 2, 0x32))             # VIADDI vi1, vi0, 2
word(VUS(15, 3, 1, 13, 1))             # VSQI vf3, (vi1++)
word(VUS(15, 4, 1, 13, 1))             # VSQI vf4, (vi1++)
word(VU(0, 2, 0, 5, 0x32))             # VIADDI vi2, vi0, 5  (vi2 = 5)
word(VUS(1, 2, 1, 15, 3))              # VISWR.w vi2, (vi1)
word(VU(0, 4, 0, 2, 0x32))             # VIADDI vi4, vi0, 2
word(VUS(4, 3, 4, 15, 2))              # VILWR.y vi3, (vi4)
word(VUS(15, 14, 3, 15, 1))            # VMFIR vf14, vi3
word(COP2(1, 10, 14))
word(SQ(10, take() - RES, 5))
word(VUS(15, 15, 4, 13, 0))            # VLQI vf15, (vi4++)
word(COP2(1, 10, 15))
word(SQ(10, take() - RES, 5))
for vi in (1, 2, 3, 4):
    word(COP2(2, 12, vi))              # cfc2 $12, vi
    e(f'sw $12, {take(4) - RES}($5)')

# --- E/F/G: DMA
li(6, 0x1000E000)
e('ori $7, $0, 1')
e('sw $7, 0($6)')            # D_CTRL.DMAE


def dma(base, addr, qwc, label):
    li(6, base)
    li(7, addr)
    e('sw $7, 0x10($6)')
    e(f'ori $7, $0, {qwc}')
    e('sw $7, 0x20($6)')
    e('ori $7, $0, 0x101')
    e('sw $7, 0($6)')
    A.append(f'{label}:')
    e('lw $7, 0($6)')
    e('andi $7, $7, 0x100')
    e(f'bne $7, $0, {label}')
    e('nop')


dma(0x10008000, labels['vif0'], labels['vif0_qwc'], 'wait_vif0')
# (the GIF's first: it sets the frame up that the VU1 program's packet draws into)
dma(0x1000A000, labels['gif'], labels['gif_qwc'], 'wait_gif')
dma(0x10009000, labels['vif1'], labels['vif1_qwc'], 'wait_vif1')
# a while for the micro program
li(7, 20000)
A.append('spin:')
e('addiu $7, $7, -1')
e('bne $7, $0, spin')
e('nop')
# copy VU0 data (16 qwords) and VU1 data (32 qwords) into the results
for base, n in ((0x11004000, 16), (0x1100C000, 32)):
    li(6, base)
    for q in range(n):
        word(LQ(10, q * 16, 6))
        word(SQ(10, take() - RES, 5))
li(6, 0x1100C000)
e('lw $12, 0x14($6)')
e('lhu $13, 0x52($6)')
e(f'sw $12, {take(4) - RES}($5)')
e(f'sw $13, {take(4) - RES}($5)')
# display: PMODE, SMODE2, DISPFB1, DISPLAY1 (64-bit stores)
for reg, value in ((0x12000000, 0xFF21), (0x12000020, 1), (0x12000070, 10 << 9),
                   (0x12000080, (3 << 23) | (2559 << 32) | (447 << 44))):
    li(6, reg)
    li(8, value >> 32)
    e('dsll32 $8, $8, 0')
    li(9, value & 0xFFFFFFFF)
    e('dsll32 $9, $9, 0')
    e('dsrl32 $9, $9, 0')
    e('or $8, $8, $9')
    e('sd $8, 0($6)')
li(8, 0x600DF00D)
e(f'sw $8, {take(4) - RES}($5)')
A.append('done:')
e('b done')
e('nop')
(out / 'machine.S').write_text('\n'.join(A) + '\n')

# ---------------------------------------------------------------- ELF
# Branches are PC-relative and every address is spelled out, so .text has no
# relocations and needs no MIPS linker.
clang = sys.argv[2] if len(sys.argv) > 2 else 'clang'
subprocess.run([clang, '--target=mipsel-unknown-elf', '-march=mips3', '-mabi=o32', '-modd-spreg', '-c',
                str(out / 'machine.S'), '-o', str(out / 'machine.o')], check=True)
obj = (out / 'machine.o').read_bytes()
shoff, = struct.unpack_from('<I', obj, 32)
shentsize, shnum, shstrndx = struct.unpack_from('<HHH', obj, 46)
sections = [struct.unpack_from('<10I', obj, shoff + i * shentsize) for i in range(shnum)]
named = {obj[sections[shstrndx][4] + x[0]:].split(b'\0', 1)[0]: x for x in sections}
if b'.rel.text' in named:
    raise SystemExit('the program has relocations')
code = obj[named[b'.text'][4]:named[b'.text'][4] + named[b'.text'][5]]
segments = [(0x00100000, code, 5), (DATA, bytes(data), 6)]
elf = bytearray(0x1000)
elf[:7] = b'\x7fELF\x01\x01\x01'
struct.pack_into('<HHIIIIIHHHHHH', elf, 16, 2, 8, 1, 0x00100000, 52, 0, 0, 52, 32, len(segments), 40, 0, 0)
for i, (vaddr, blob, flags) in enumerate(segments):
    struct.pack_into('<8I', elf, 52 + 32 * i, 1, len(elf), vaddr, vaddr, len(blob), len(blob), flags, 16)
    elf += blob + bytes(-len(blob) % 0x1000)
(out / 'machine.elf').write_bytes(bytes(elf))
print(f'{out / "machine.elf"}: results {res[0]} bytes at 0x{RES:08X}, gif {labels["gif_qwc"]} qw, vif1 {labels["vif1_qwc"]} qw')
