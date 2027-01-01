#!/usr/bin/env python3
"""strip_program.py <out.elf> [<out folder for the vector program>]: a synthetic EE program that draws textured triangle strips
with a VU1 program: a matrix, a division by W, a test of the GS's range and one of the way a triangle turns, and a no-draw bit in
each vertex.

For wii/tools/explore.py, which has to find that GX can move such vertices itself (wii/tools/vu_strips.py). One strip is seen in
perspective with a vertex out of the GS's range and a gap in it, one is flat (W the same everywhere), and one is seen from
behind, so that nothing of it is drawn. The vertices of a fourth are bent first, by another VU1 program that is called with them:
each by one or two joints' matrices and their weights. A program in its memory is never sent. No game data.
"""
import math
import struct
import sys
from pathlib import Path

TEXT, DATA = 0x00100000, 0x00180000
OUT, TAG = 500, 4            # the packet's quadword in VU1's memory, and the strip's tag in it
NOPU, NOPL, EBIT, IBIT = 0x000002FF, 0x8000033C, 1 << 30, 1 << 31
X, Y, Z, W, XYZ, ALL = 8, 4, 2, 1, 14, 15


def lower(op, dest, ft, fs, imm): return op << 25 | dest << 21 | ft << 16 | fs << 11 | imm & 0x7FF
def lq(dest, ft, base, imm): return lower(0x00, dest, ft, base, imm)
def sq(dest, fs, base, imm): return lower(0x01, dest, base, fs, imm)
def ilw(dest, it, base, imm): return lower(0x04, dest, it, base, imm)
def isw(dest, it, base, imm): return lower(0x05, dest, it, base, imm)
def iaddiu(it, is_, imm): return lower(0x08, imm >> 11 & 15, it, is_, imm)
def isubiu(it, is_, imm): return lower(0x09, imm >> 11 & 15, it, is_, imm)
def fcand(mask): return 0x12 << 25 | mask
def branch(op, it, is_, pairs): return lower(op, 0, it, is_, pairs)
def iand(rd, a, b): return 0x40 << 25 | b << 16 | a << 11 | rd << 6 | 0x34
def ior(rd, a, b): return 0x40 << 25 | b << 16 | a << 11 | rd << 6 | 0x35
def special(ix, dest, ft, fs): return 0x40 << 25 | dest << 21 | ft << 16 | fs << 11 | ix >> 2 << 6 | 0x3C | ix & 3
def upper(op, dest, ft, fs, fd): return dest << 21 | ft << 16 | fs << 11 | fd << 6 | op
def upper_acc(ix, dest, ft, fs): return dest << 21 | ft << 16 | fs << 11 | ix >> 2 << 6 | 0x3C | ix & 3


IBEQ, IBGTZ, XTOP, DIV, WAITQ, KICK = 0x28, 0x2D, 0x68, 0x38, 0x3B, 0x6C
wait = [(NOPL, NOPU)] * 4
loop = [
    (lq(ALL, 1, 11, 0), NOPU), (lq(ALL, 2, 11, 1), NOPU), (lq(15, 3, 11, 2), NOPU), (ilw(W, 5, 11, 0), NOPU), *wait,
    (NOPL, upper_acc(0x18, ALL, 1, 28)),             # MULAx acc, vf28, vf1x
    (NOPL, upper_acc(0x09, ALL, 1, 29)),             # MADDAy acc, vf29, vf1y
    (NOPL, upper_acc(0x0A, ALL, 1, 30)),             # MADDAz acc, vf30, vf1z
    (NOPL, upper(0x0B, ALL, 0, 31, 10)),             # MADDw vf10, vf31, vf0w
    (NOPL, upper(0x03, Z, 0, 0, 3)), *wait,          # ADDw.z vf3, vf0, vf0w
    (special(DIV, 15, 10, 0), NOPU),          # DIV Q, vf0w, vf10w (both fields: w)
    (special(WAITQ, 0, 0, 0), NOPU),
    (NOPL, upper(0x1C, XYZ, 0, 10, 8)), (NOPL, upper(0x1C, XYZ, 0, 3, 3)), *wait,
    (NOPL, upper_acc(0x1F, XYZ, 20, 8)),             # CLIPw.xyz vf8, vf20w
    (NOPL, upper(0x2C, X | Y, 7, 8, 9)),             # SUB.xy vf9, vf8, vf7: this edge; vf6 is the one before
    (NOPL, upper(0x1A, Z, 13, 12, 12)), *wait,       # MULz.z vf12, vf12, vf13z: every other triangle turns the other way
    (NOPL, upper(0x1A, X | Y, 12, 6, 6)), *wait,     # MULz.xy vf6, vf6, vf12z
    (NOPL, upper_acc(0x2E, XYZ, 9, 6)),              # OPMULA acc, vf6, vf9
    (NOPL, upper(0x2E, XYZ, 6, 9, 0)),               # OPMSUB vf0, vf9, vf6
    (NOPL, upper(0x28, X | Y, 0, 9, 6)),             # ADD.xy vf6, vf9, vf0
    (NOPL, upper(0x28, X | Y, 0, 8, 7)),             # ADD.xy vf7, vf8, vf0
    (NOPL, upper_acc(0x15, XYZ, 8, 8)),              # FTOI4.xyz vf8, vf8
    (0x1A << 25 | 6 << 16 | 3 << 11, NOPU),          # FMAND vi6, vi3: the sign of Z
    (fcand(0x0F), NOPU), (ior(1, 1, 6), NOPU), (iand(5, 5, 4), NOPU), (branch(IBEQ, 0, 1, 2), NOPU), (NOPL, NOPU), (ior(5, 5, 4), NOPU),
    (sq(ALL, 3, 12, 0), NOPU), (sq(ALL, 2, 12, 1), NOPU), (sq(XYZ, 8, 12, 2), NOPU), (isw(W, 5, 12, 2), NOPU),
    (iaddiu(11, 11, 3), NOPU), (isubiu(14, 14, 1), NOPU), (iaddiu(12, 12, 3), NOPU), (NOPL, NOPU),
]
program = [
    (special(XTOP, 0, 1, 0), NOPU), (iaddiu(2, 0, OUT), NOPU), *[(lq(ALL, 28 + i, 0, i), NOPU) for i in range(4)],
    (struct.unpack('<I', struct.pack('<f', 4095.9375))[0], NOPU | IBIT), (NOPL, upper(0x1D, W, 0, 0, 20)),  # LOI; MAXi.w vf20, vf0
    (ilw(W, 14, 1, 0), NOPU), (iaddiu(4, 0, 0x4000), NOPU), (iaddiu(4, 4, 0x4000), NOPU), (iaddiu(3, 0, 0x20), NOPU),
    (NOPL, upper(0x07, Z, 0, 0, 13)), (NOPL, upper(0x03, Z, 0, 0, 12)),  # SUBw.z vf13 (-1), ADDw.z vf12 (1)
    (ior(13, 14, 4), NOPU),
    (isw(X, 13, 2, TAG), NOPU), (iaddiu(11, 1, 1), NOPU), (iaddiu(12, 2, TAG + 1), NOPU), *loop,
    (branch(IBGTZ, 0, 14, -len(loop) - 1), NOPU), (NOPL, NOPU), (special(KICK, 0, 0, 2), NOPU), (NOPL, NOPU | EBIT), (NOPL, NOPU),
]

# The program that bends: XYZ of a vertex by joint Z of its weights' quadword (times X) and joint W (times Y, if that is not 0).
# CALLS starts it with the vertices in VI1 and then the one that draws; its address is given in VU1's memory.
CALLS, BENDS, ADDRESS, JOINTS, WEIGHTS = 96, 104, 10, 600, 90
IBNE = 0x29
def jalr(link, to): return lower(0x25, 0, link, to, 0)
def jr(to): return lower(0x24, 0, 0, to, 0)


calls = [(special(XTOP, 0, 1, 0), NOPU), (ilw(X, 3, 0, ADDRESS), NOPU), (iaddiu(1, 1, 1), NOPU), (NOPL, NOPU), (jalr(15, 3), NOPU), (NOPL, NOPU),
         (jr(0), NOPU), (NOPL, NOPU)]
bend = [
    (lq(XYZ, 1, 4, 0), NOPU), (lq(X | Y, 3, 5, 0), NOPU), (ilw(Z, 7, 5, 0), NOPU), (ilw(W, 9, 5, 0), NOPU), *wait,
    *[(lq(XYZ, 20 + i, 7, JOINTS + i), NOPU) for i in range(4)], *[(lq(XYZ, 24 + i, 9, JOINTS + i), NOPU) for i in range(4)],
    (NOPL, upper(0x18, ALL, 3, 1, 10)),              # MULx vf10, vf1, vf3x
    (NOPL, upper(0x19, ALL, 3, 1, 12)), *wait,       # MULy vf12, vf1, vf3y: all 0 when the weight is
    (0x1A << 25 | 8 << 16 | 6 << 11, NOPU),          # FMAND vi8, vi6
    (NOPL, upper_acc(0x18, XYZ, 10, 20)), (NOPL, upper_acc(0x09, XYZ, 10, 21)), (NOPL, upper_acc(0x0A, XYZ, 10, 22)),
    (isubiu(3, 3, 1), upper(0x0B, XYZ, 10, 23, 13)), *wait,   # MADDw vf13, vf23, vf10w
    (branch(IBEQ, 8, 6, 6), NOPU), (NOPL, NOPU),
    (NOPL, upper_acc(0x1B, XYZ, 0, 13)), (NOPL, upper_acc(0x08, XYZ, 12, 24)), (NOPL, upper_acc(0x09, XYZ, 12, 25)),
    (NOPL, upper_acc(0x0A, XYZ, 12, 26)), (NOPL, upper(0x0B, XYZ, 12, 27, 13)), *wait,
    (sq(XYZ, 13, 4, 0), NOPU), (iaddiu(4, 4, 3), NOPU), (iaddiu(5, 5, 1), NOPU), (NOPL, NOPU),
]
program += [(NOPL, NOPU)] * (CALLS - len(program)) + calls
program += [(ilw(W, 3, 1, -1), NOPU), (iaddiu(4, 1, 0), NOPU), (iaddiu(5, 1, WEIGHTS - 1), NOPU), (iaddiu(6, 0, 15), upper(0x13, W, 0, 0, 1)), *bend,
            (branch(IBNE, 0, 3, -len(bend) - 1), NOPU), (NOPL, NOPU), (jr(15), NOPU), (NOPL, NOPU)]
assert len(program) < 256 and len(calls) == BENDS - CALLS


def floats(*v): return list(struct.unpack(f'<{len(v)}I', struct.pack(f'<{len(v)}f', *v)))
def qw(lo, hi): return [lo & 0xFFFFFFFF, lo >> 32 & 0xFFFFFFFF, hi & 0xFFFFFFFF, hi >> 32]
def ad(reg, value): return qw(value, reg)
def tag(loops, eop, flg, nreg, regs): return qw(loops | eop << 15 | flg << 58 | nreg << 60, regs)


tex0 = 0x2000 | 1 << 14 | 4 << 26 | 4 << 30 | 1 << 34
head = tag(3, 0, 0, 1, 0xE) + ad(0x06, tex0) + ad(0x3F, 0) + ad(0x00, 4 | 1 << 3 | 1 << 4) + tag(0, 1, 0, 3, 0x412)
assert len(head) == 4 * (TAG + 1)


def strip(columns, rows, joints=()):
    """A strip's upload: the rows of its matrix (X, Y, Z and W of a vertex), and its vertices behind their number. joints: the
    columns of the matrices it is bent by, the first at its left end and the second at its right."""
    count = 2 * columns
    words = [0, 0, 0, count]
    for i in range(count):
        x, y = i // 2 - (columns - 1) / 2, i % 2 * 2.0 - 1.0
        gap = 0x8000 if i == 7 else 0
        words += floats(x, y, math.sin(x) * 0.5) + [gap]
        words += [255 - 16 * i & 255, 16 * i & 255, 128, 128]
        words += floats(x * 0.5, y * 0.5, 1.0, 0.0)
    matrix = [n for column in zip(*rows) for n in floats(*column)]
    words = [0x6C000000 | 4 << 16] + matrix + [0x6C000000 | TAG + 1 << 16 | OUT] + head + [0x6C008000 | len(words) // 4 << 16] + words
    if not joints:
        return words + [0x14000000]                  # MSCAL 0
    words += [0x6C000000 | 1 << 16 | ADDRESS, BENDS, 0, 0, 0, 0x6C000000 | 4 * len(joints) << 16 | JOINTS]
    words += [n for joint in joints for column in joint for n in floats(*column, 0.0)]
    words += [0x6C008000 | count << 16 | WEIGHTS]
    for i in range(count):
        share = min(1.0, max(0.0, (i // 2 - 2) / (columns - 5)))
        words += floats(1.0 - share, share) + [0, 4]
    return words + [0x14000000 | CALLS]


upload = [0, 0x03000000 | 100, 0x02000000 | 100, 0x01000101, 0x4A000000 | len(program) << 16]
if len(upload) % 2 == 0:                             # (MPG's code is aligned to eight bytes)
    upload.insert(0, 0)
for pair in program:
    upload += pair
# in perspective, its last vertices beyond the GS's 4096; then flat
upload += strip(14, [(300.0, 0.0, 2048.0, 2048.0 * 5), (0.0, 120.0, 2048.0, 2048.0 * 5 - 300.0), (0.0, 0.0, 0.0, 4.0e6), (0.0, 0.0, 1.0, 5.0)])
upload += [0x10000000]                               # FLUSHE
upload += strip(9, [(40.0, 0.0, 0.0, 2048.0), (0.0, 30.0, 0.0, 2160.0), (0.0, 0.0, 1000.0, 5.0e5), (0.0, 0.0, 0.0, 1.0)])
upload += [0x10000000]
upload += strip(9, [(-40.0, 0.0, 0.0, 2048.0), (0.0, 30.0, 0.0, 2000.0), (0.0, 0.0, 1000.0, 5.0e5), (0.0, 0.0, 0.0, 1.0)])
upload += [0x10000000]
upload += strip(9, [(40.0, 0.0, 0.0, 2048.0), (0.0, 30.0, 0.0, 1960.0), (0.0, 0.0, 1000.0, 5.0e5), (0.0, 0.0, 0.0, 1.0)],
                [[(1.0, 0.0, 0.0), (0.0, 1.0, 0.0), (0.0, 0.0, 1.0), (-1.0, 0.0, 0.0)], [(0.8, 0.6, 0.0), (-0.6, 0.8, 0.0), (0.0, 0.0, 1.0), (1.0, 0.5, 0.0)]])
upload += [0x10000000]
upload += [0] * (-len(upload) % 4)

# one that is never sent: what a later scene of a game would bring. Only a look through the memory finds it.
later = [0, 0x4A000000 | 8 << 16 | 200]
for pair in [(iaddiu(1, 0, 7), NOPU), (iaddiu(2, 0, 9), NOPU), (ior(3, 1, 2), NOPU), (isw(X, 3, 0, 1000), NOPU), (NOPL, NOPU), (NOPL, NOPU), (NOPL, NOPU | EBIT), (NOPL, NOPU)]:
    later += pair
later += [0x14000000 | 200, 0, 0, 0]
later += [0] * (-len(later) % 4)

texels = [0x80000000 | (0xFF if (x ^ y) & 4 else 0x60) * 0x010101 for y in range(16) for x in range(16)]
setup = [ad(0x4C, 10 << 16), ad(0x40, 639 << 16 | 447 << 48), ad(0x18, (2048 - 320) << 4 | (2048 - 224) << 36), ad(0x46, 1), ad(0x47, 1 << 16 | 1 << 17),
         ad(0x4E, 0x100 | 1 << 24), ad(0x1A, 1), ad(0x14, 1 << 5 | 1 << 6), ad(0x08, 0), ad(0x42, 0x44),
         ad(0x00, 6), ad(0x01, 0x80402010 | 0x3F800000 << 32), ad(0x05, (1728 << 4) | (1824 << 20)), ad(0x05, (2368 << 4) | (2272 << 20)),
         ad(0x47, 1 << 16 | 2 << 17), ad(0x50, 0x2000 << 32 | 1 << 48), ad(0x51, 0), ad(0x52, 16 | 16 << 32), ad(0x53, 0)]
gif = tag(len(setup), 0, 0, 1, 0xE) + [w for s in setup for w in s] + tag(64, 1, 2, 0, 0) + texels

ZERO, A0, T0, T1, T2 = 0, 4, 8, 9, 10
def lui(rt, v): return 0x3C000000 | rt << 16 | v & 0xFFFF
def ori(rt, rs, v): return 0x34000000 | rs << 21 | rt << 16 | v & 0xFFFF
def andi(rt, rs, v): return 0x30000000 | rs << 21 | rt << 16 | v & 0xFFFF
def lw(rt, off, rs): return 0x8C000000 | rs << 21 | rt << 16 | off & 0xFFFF
def sw(rt, off, rs): return 0xAC000000 | rs << 21 | rt << 16 | off & 0xFFFF
def ld(rt, off, rs): return 0xDC000000 | rs << 21 | rt << 16 | off & 0xFFFF
def sd(rt, off, rs): return 0xFC000000 | rs << 21 | rt << 16 | off & 0xFFFF
def bne(rs, rt, off): return 0x14000000 | rs << 21 | rt << 16 | off & 0xFFFF
def li(rt, v): return [lui(rt, v >> 16), ori(rt, rt, v)]


data, at = bytearray(), {}
display = [0xFF21, 1, 10 << 9, 3 << 23 | 2559 << 32 | 447 << 44]
for name, blob in (('gif', struct.pack(f'<{len(gif)}I', *gif)), ('vif', struct.pack(f'<{len(upload)}I', *upload)), ('later', struct.pack(f'<{len(later)}I', *later)), ('display', struct.pack('<4Q', *display))):
    at[name] = DATA + len(data), len(blob) // 16
    data += blob


def dma(base, name):
    address, quads = at[name]
    return [*li(A0, base), *li(T0, address), sw(T0, 0x10, A0), *li(T0, quads), sw(T0, 0x20, A0), ori(T0, ZERO, 0x101), sw(T0, 0, A0),
            lw(T0, 0, A0), andi(T0, T0, 0x100), bne(T0, ZERO, -3), 0]


main = [*li(A0, 0x1000E000), ori(T0, ZERO, 1), sw(T0, 0, A0), *dma(0x1000A000, 'gif'), *dma(0x10009000, 'vif'), *li(T1, at['display'][0])]
for i, reg in enumerate((0x12000000, 0x12000020, 0x12000070, 0x12000080)):
    main += [*li(A0, reg), ld(T2, i * 8, T1), sd(T2, 0, A0)]
main += [0x1000FFFF, 0]
code = struct.pack(f'<{len(main)}I', *main)
elf = bytearray(0x1000)
elf[:7] = b'\x7fELF\x01\x01\x01'
struct.pack_into('<HHIIIIIHHHHHH', elf, 16, 2, 8, 1, TEXT, 52, 0, 0x20924001, 52, 32, 2, 40, 0, 0)
for i, (address, blob) in enumerate(((TEXT, code), (DATA, bytes(data)))):
    struct.pack_into('<8I', elf, 52 + 32 * i, 1, len(elf), address, address, len(blob), len(blob), 7, 0x1000)
    elf += blob + bytes(-len(blob) % 0x1000)
Path(sys.argv[1]).write_bytes(bytes(elf))
if len(sys.argv) > 2:
    image = b''.join(struct.pack('<2I', *pair) for pair in program)
    for name in ('0123456789ABCDEF_0000', f'1123456789ABCDEF_{BENDS * 8:04X}'):
        (Path(sys.argv[2]) / f'{name}.bin').write_bytes(image + bytes(16384 - len(image)))
