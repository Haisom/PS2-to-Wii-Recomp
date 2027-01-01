#!/usr/bin/env python3
"""hidden_program.py <out.elf> [<out.pnach>]: a synthetic EE program whose code a translator cannot all find by reading it.

It calls a function whose address it works out with an exclusive or, then unpacks a second program (kept with every bit
turned over) into memory the ELF has no segment for and calls that. Each leaves a word at 0x00300000. For wii/tools/explore.py.
The patch file changes the third word's code, and writes two words of data: one in a section to be left out.
"""
import struct
import sys

TEXT, RESULT, UNPACKED, KEY = 0x00100000, 0x00300000, 0x00280000, 0x5A5A5A5A
ZERO, A0, A1, A2, T0, T1, T9, RA = 0, 4, 5, 6, 8, 9, 25, 31


def lui(rt, v): return 0x3C000000 | rt << 16 | v & 0xFFFF
def ori(rt, rs, v): return 0x34000000 | rs << 21 | rt << 16 | v & 0xFFFF
def addiu(rt, rs, v): return 0x24000000 | rs << 21 | rt << 16 | v & 0xFFFF
def lw(rt, off, rs): return 0x8C000000 | rs << 21 | rt << 16 | off & 0xFFFF
def sw(rt, off, rs): return 0xAC000000 | rs << 21 | rt << 16 | off & 0xFFFF
def xor(rd, rs, rt): return rs << 21 | rt << 16 | rd << 11 | 0x26
def nor(rd, rs, rt): return rs << 21 | rt << 16 | rd << 11 | 0x27
def jalr(rs): return rs << 21 | RA << 11 | 9
def bne(rs, rt, off): return 0x14000000 | rs << 21 | rt << 16 | off & 0xFFFF
def li(rt, v): return [lui(rt, v >> 16), ori(rt, rt, v)]


JR_RA, NOP, SYSCALL = 0x03E00008, 0, 0x0000000C


def leaves(offset, value):
    return [*li(A0, RESULT), *li(T0, value), JR_RA, sw(T0, offset, A0)]


hidden = leaves(4, 0x600D0001)
# (an image is at least 1 KiB: the rest of it is code never called)
unpacked = leaves(8, 0x600D0002) + [JR_RA, NOP] * 160
FUNCTION, PACKED = TEXT + 0x400, TEXT + 0x800
main = [
    *li(T9, FUNCTION ^ KEY), *li(T1, KEY), xor(T9, T9, T1), jalr(T9), NOP,
    *li(A0, PACKED), *li(A1, UNPACKED), *li(A2, PACKED + 4 * len(unpacked)),
    lw(T0, 0, A0), nor(T0, T0, ZERO), sw(T0, 0, A1), addiu(A0, A0, 4), bne(A0, A2, -5), addiu(A1, A1, 4),
    ori(3, ZERO, 0x64), ori(A0, ZERO, 2), SYSCALL,                    # FlushCache(2)
    *li(T9, UNPACKED ^ KEY), *li(T1, KEY), xor(T9, T9, T1), jalr(T9), NOP,
    *li(A0, RESULT), *li(T0, 0x600D0003), sw(T0, 12, A0), 0x1000FFFF, NOP,
]
image = bytearray(0x1000)
struct.pack_into(f'<{len(main)}I', image, 0, *main)
struct.pack_into(f'<{len(hidden)}I', image, FUNCTION - TEXT, *hidden)
struct.pack_into(f'<{len(unpacked)}I', image, PACKED - TEXT, *(w ^ 0xFFFFFFFF for w in unpacked))
elf = bytearray(0x1000)
elf[:7] = b'\x7fELF\x01\x01\x01'
struct.pack_into('<HHIIIIIHHHHHH', elf, 16, 2, 8, 1, TEXT, 52, 0, 0x20924001, 52, 32, 1, 40, 0, 0)
struct.pack_into('<8I', elf, 52, 1, 0x1000, TEXT, TEXT, len(image), len(image), 5, 0x1000)
open(sys.argv[1], 'wb').write(bytes(elf + image))
if len(sys.argv) > 2:
    third = TEXT + 4 * main.index(ori(T0, T0, 3))
    open(sys.argv[2], 'w').write(f'''gametitle=synthetic
[Another third word]
patch=0,EE,{third:08X},word,{ori(T0, T0, 0xBEEF):08X}
[Left out]
patch=1,EE,{RESULT + 0x20:08X},word,11111111
[A word every frame]
patch=1,EE,2{RESULT + 0x30:07X},extended,CAFE0001
''')
