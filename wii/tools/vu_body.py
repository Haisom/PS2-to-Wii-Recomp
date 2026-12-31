#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The hash a hand-written vector program is found by (ps2::vu::NativeBody, runtime/include/ps2/vu_ops.hpp): of the
bytes of ranges of VU1's code memory, as ps2::vu::body_hash makes it.

  vu_body.py <image.bin> <first>:<bytes> [<first>:<bytes> ...]      (hexadecimal)

The image is 16 KiB of VU1's code memory (a recording of PS2_VU_STATS or PS2_VU_RECORD).
"""
import sys


def body_hash(code, ranges):
    h = 0x811C9DC5
    for first, size in ranges:
        for i in range(size):
            h = ((h ^ code[(first + i) & 16383]) * 0x01000193) & 0xFFFFFFFF
    return h


def main():
    code = open(sys.argv[1], 'rb').read()
    ranges = [tuple(int(x, 16) for x in a.split(':')) for a in sys.argv[2:]]
    print(f'0x{body_hash(code, ranges):08X}u, {{' + ', '.join(f'{{0x{a:04X}u, 0x{n:X}u}}' for a, n in ranges) + '}')


if __name__ == '__main__':
    sys.exit(main())
