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

    def changed(self, was, now):
        """The program with one half of a pair, the only one like it, made another."""
        code = bytearray(self.code)
        at = [i for i in range(0, 0x300, 4) if struct.unpack_from('<I', code, i)[0] == was]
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


if __name__ == '__main__':
    unittest.main()
