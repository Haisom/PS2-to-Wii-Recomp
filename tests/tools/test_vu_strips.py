# SPDX-License-Identifier: MIT
"""wii/tools/vu_strips.py: which vector programs leave their strips' vertices to GX, on the program of tests/ee/strip_program.py
and on ones a little different from it."""
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'wii/tools'))
import vu_strips  # noqa: E402

NOP = 0x8000033C, 0x000002FF


class Strips(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with tempfile.TemporaryDirectory() as folder:
            subprocess.run([sys.executable, ROOT / 'tests/ee/strip_program.py', Path(folder) / 'strip.elf', folder], check=True)
            cls.code = (Path(folder) / '0123456789ABCDEF_0000.bin').read_bytes()

    def changed(self, was, now, where=(0, 0x300)):
        """The program with one half of a pair, the only one like it, made another."""
        code = bytearray(self.code)
        at = [i for i in range(*where, 4) if struct.unpack_from('<I', code, i)[0] == was]
        self.assertEqual(len(at), 1)
        struct.pack_into('<I', code, at[0], now)
        return bytes(code)

    def taken(self, code):
        vu_strips.TOP, vu_strips.OUT = 400, 700
        return vu_strips.strips_of(code, 0)

    def find(self, what, half):
        """The one instruction (half 0: the lower one) for which what() holds."""
        words = [struct.unpack_from('<I', self.code, i + 4 * half)[0] for i in range(0, 0x300, 8)]
        found, = {w for w in words if what(w)}
        return found

    def test_the_program_as_it_is(self):
        taken, left = self.taken(self.code)
        self.assertEqual(left, [])
        (form, fixed, moving, turn), = taken
        self.assertEqual(turn, 1)
        self.assertEqual((form.stride, form.tag, form.light, form.env), (3, 4, None, None))
        self.assertEqual(vu_strips.OUT_FROM, ('fixed', 500))
        self.assertEqual(form.rows['w'], [vu_strips.mk('in', 'M', q, 3) for q in range(4)])
        # what it leaves: VI11 behind the last vertex (top + 1 + 3 count), VI14 run down, and the last vertex in registers
        fixed = dict(fixed)
        self.assertEqual(fixed['i', 11], (1, 1, 0, 3))
        self.assertEqual(fixed['i', 14], (0, 0, 0, 0))
        self.assertIn(('f', 1, 0), moving)
        self.assertNotIn(('f', 28, 0), moving)

    def test_the_code(self):
        lines, row, _ = vu_strips.program(('0123456789ABCDEF', 0, self.code, None))
        text = '\n'.join(lines)
        self.assertIn('ps2::vu::top(), out = 500u;', text)
        self.assertIn('d.stride = 3u; d.tag = 4u;', text)
        self.assertEqual(len(row), 1)
        # (only the ways a run was seen to go)
        self.assertEqual(vu_strips.program(('0123456789ABCDEF', 0, self.code, {'0123456789ABCDEF t'}))[:2], ([], []))

    def refused(self, code, why):
        taken, left = self.taken(code)
        self.assertEqual(taken, [])
        self.assertTrue(any(why in w for _, w in left), left)

    def test_no_division(self):
        mulq = self.find(lambda w: w & 0x3F == 0x1C and w >> 6 & 31 == 8, 1)
        self.refused(self.changed(mulq, NOP[1]), '')

    def test_another_q(self):
        # (Q is one over vf10.z, not over W)
        div = self.find(lambda w: w >> 25 == 0x40 and w & 0x7FF == 0x3BC, 0)
        self.refused(self.changed(div, div & ~(3 << 23) | 2 << 23), '')

    def test_a_place_that_is_not_a_row(self):
        # (MULAx vf28, vf1x made vf1, vf1x: a square of the vertex's number)
        mula = self.find(lambda w: w & 0x7FF == 0x1BC and w >> 11 & 31 == 28, 1)
        self.refused(self.changed(mula, mula & ~(31 << 11) | 1 << 11), 'place')

    def test_the_other_turn(self):
        # (vf12 starts at -1 instead of 1: what GX would leave out is drawn)
        add = self.find(lambda w: w & 0x3F == 0x03 and w >> 6 & 31 == 12, 1)
        self.refused(self.changed(add, add & ~0x3F | 0x07), 'turns the other way')

    def test_triangles_left_out_by_something_else(self):
        # the range's test looks at 1 and not at 4095.9: nearly everything is left out
        self.refused(self.changed(struct.unpack('<I', struct.pack('<f', 4095.9375))[0], struct.unpack('<I', struct.pack('<f', 2040.0))[0]), 'test of its own')

    # ---- the program that bends vertices, at BENDS
    BENDS = 104 * 8

    def bends_not(self, was, now):
        with self.assertRaises(vu_strips.No) as why:
            self.bend_of(self.changed(was, now, (self.BENDS, 0x800)))
        return str(why.exception)

    def bend_of(self, code):
        vu_strips.TOP, vu_strips.OUT = 400, 700
        return vu_strips.bend_of(code, self.BENDS)

    def test_bending(self):
        f = self.bend_of(self.code)
        self.assertEqual((f.stride, f.pace, f.place, f.to, f.normal, f.normal_to), (3, 1, 0, 0, None, None))
        self.assertEqual((f.weights, f.joints, f.weight, f.index, f.base), (90, 2, [0, 1], [2, 3], 600))
        fixed = dict(f.finals)
        self.assertEqual(fixed['i', 4], (1, 1, 0, 3))    # behind the last vertex
        self.assertEqual(fixed['i', 5], (90, 1, 0, 1))
        self.assertEqual(fixed['i', 3], (0, 0, 0, 0))
        self.assertIn(('f', 13, 0), f.moving)
        self.assertIn(('f', 24, 0), f.moving)

    def test_bending_as_code(self):
        job = '1123456789ABCDEF', self.BENDS, self.code
        lines, row, _ = vu_strips.program((*job, None))
        self.assertIn('bend<kBend1123456789ABCDEF>', '\n'.join(lines))
        self.assertEqual(len(row), 1)
        self.assertEqual(vu_strips.program((*job, {'1123456789ABCDEF bend'}))[:2], (lines, row))
        self.assertEqual(vu_strips.program((*job, {'0123456789ABCDEF t'}))[:2], ([], []))

    def test_bending_some_other_way(self):
        acc = lambda ix, dest, ft, fs: dest << 21 | ft << 16 | fs << 11 | ix >> 2 << 6 | 0x3C | ix & 3
        # (the second joint's third column is its second again)
        self.assertIn('form', self.bends_not(acc(0x0A, 14, 12, 26), acc(0x0A, 14, 12, 25)))
        # (the first joint's sum is dropped when there is a second)
        self.assertIn('joints', self.bends_not(acc(0x1B, 14, 0, 13), acc(0x1B, 14, 0, 0)))
        # (the test leaves W out: a vertex at the origin loses its second joint)
        mask = lambda m: 0x08 << 25 | 6 << 16 | m
        self.assertIn('some other way', self.bends_not(mask(15), mask(14)))


if __name__ == '__main__':
    unittest.main()
