#!/usr/bin/env python3
"""check_machine.py <run> <run> [<run on GX>]: machine_program.py's two runs (each a folder with ram.bin and the pictures) are
the same, and the GX backend's picture shows the same shapes.

Both must also have got to the program's end and drawn what it draws: two runs that stop alike are no match.
"""
import struct
import sys
from pathlib import Path

END = struct.pack('<I', 0x600DF00D)
# the GIF's sprite, the VU1 program's, a near sprite's texel, a hole in it, and the far sprite around it
PIXELS = {(100, 50): (0xFF, 0x40, 0x20), (550, 350): (0x20, 0xE0, 0x40), (444, 228): (0xC0, 0xC0, 0), (428, 228): (0xE0, 0x20, 0xA0), (415, 215): (0xE0, 0x20, 0xA0)}


def picture(path):
    magic, size, _, pixels = path.read_bytes().split(b'\n', 3)
    width, height = map(int, size.split())
    if magic != b'P6' or len(pixels) != width * height * 3:
        raise SystemExit(f'{path}: not a picture this can read')
    return width, pixels


runs = [Path(a) for a in sys.argv[1:3]]
memory = [(r / 'ram.bin').read_bytes() for r in runs]
if memory[0].find(END, 0x200000, 0x210000) < 0:
    raise SystemExit('the program did not get to its end')
differ = [i for i in range(0, len(memory[0]), 4) if memory[0][i:i + 4] != memory[1][i:i + 4]] if memory[0] != memory[1] else []
if differ or len(memory[0]) != len(memory[1]):
    raise SystemExit(f'{len(differ)} words of memory differ, the first at 0x{(differ or [0])[0]:08X}')
names = [sorted(p.name for p in r.glob('*.ppm')) for r in runs]
if not names[0] or names[0] != names[1]:
    raise SystemExit(f'not the same pictures: {names}')
for name in names[0]:
    if (runs[0] / name).read_bytes() != (runs[1] / name).read_bytes():
        raise SystemExit(f'{name} differs')
for run, off in [(runs[0], 0)] + [(Path(a), 8) for a in sys.argv[3:]]:  # (GX keeps six bits of each colour)
    width, pixels = picture(run / names[0][-1])
    for (x, y), want in PIXELS.items():
        at = (y * width + x) * 3
        if any(abs(got - there) > off for got, there in zip(pixels[at:at + 3], want)):
            raise SystemExit(f'{run.name}: pixel {x},{y} is {tuple(pixels[at:at + 3])}, not {want}')
print(f'the whole machine: {len(memory[0]) >> 20} MB of memory and {len(names[0])} pictures the same on both' + (', the shapes the same on GX' if sys.argv[3:] else ''))
