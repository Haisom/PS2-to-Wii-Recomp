#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests for wii/tools/png_compare.py on synthetic pictures: a BMP (the console's shot) pairs with a PNG of the
same name, --brighten scales both before the threshold, --regions reports each region and the correlation
(the same view darker: 1; another view: far from it)."""

import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[2] / "wii/tools"
sys.path.insert(0, str(TOOLS))
import png_compare  # noqa: E402

W, H = 64, 48


def picture(fn) -> bytes:
    return bytes(v for y in range(H) for x in range(W) for v in fn(x, y))


def write_bmp(path: Path, rgb: bytes) -> None:
    pitch = (W * 3 + 3) & ~3
    rows = b""
    for y in range(H - 1, -1, -1):  # bottom-up, BGR
        line = bytearray()
        for x in range(W):
            r, g, b = rgb[(y * W + x) * 3:(y * W + x) * 3 + 3]
            line += bytes((b, g, r))
        rows += bytes(line) + b"\0" * (pitch - W * 3)
    head = struct.pack("<2sIHHI", b"BM", 54 + len(rows), 0, 0, 54)
    info = struct.pack("<IiiHHIIiiII", 40, W, H, 1, 24, 0, len(rows), 2835, 2835, 0, 0)
    path.write_bytes(head + info + rows)


def scene(x, y):  # a lit doorway: a bright frame round a dark middle
    v = 40 if 16 <= x < 48 and 12 <= y < 36 else 200
    return (v, v, v // 2)


class PngCompareTests(unittest.TestCase):
    def test_bmp_reads_as_its_png(self):
        with tempfile.TemporaryDirectory() as d:
            rgb = picture(lambda x, y: (x * 4, y * 5, (x + y) & 255))
            write_bmp(Path(d) / "a.bmp", rgb)
            png_compare.write_png(Path(d) / "a.png", W, H, rgb)
            self.assertEqual(png_compare.read_picture(Path(d) / "a.bmp"), (W, H, 3, rgb))
            self.assertEqual(png_compare.read_picture(Path(d) / "a.png"), (W, H, 3, rgb))

    def test_a_dark_console_picture_brightened(self):
        with tempfile.TemporaryDirectory() as d:
            host, console, diff = Path(d) / "host", Path(d) / "console", Path(d) / "diff"
            host.mkdir()
            console.mkdir()
            png_compare.write_png(host / "tex_40.png", W, H, picture(scene))
            write_bmp(console / "tex_40.bmp", picture(lambda x, y: tuple(v // 5 for v in scene(x, y))))
            png_compare.write_png(host / "tex_50.png", W, H, picture(lambda x, y: (100, 100, 100)))
            plain = subprocess.run([sys.executable, str(TOOLS / "png_compare.py"), str(host), str(console),
                                    "--regions", "2x2", "--diff", str(diff)], capture_output=True, text=True)
            self.assertEqual(plain.returncode, 1)  # tex_40 only (tex_50 has no pair)
            self.assertIn("tex_40: ", plain.stdout)
            self.assertNotIn("tex_50", plain.stdout)
            self.assertIn("correlation over 32x24 1.000", plain.stdout)  # the same view, darker
            self.assertTrue((diff / "tex_40_side.png").exists())
            w, h, _, _ = png_compare.read_png(diff / "tex_40_side.png")
            self.assertEqual((w, h), (3 * W, H))
            # the console's alone brightened 5 times matches the host's within the threshold but for
            # rounding (each channel v // 5 * 5 is at most 4 below v)
            bright = subprocess.run([sys.executable, str(TOOLS / "png_compare.py"), str(host / "tex_40.png"),
                                     str(console / "tex_40.bmp"), "--brighten", "1,5"], capture_output=True, text=True)
            self.assertEqual(bright.returncode, 0, bright.stdout)
            self.assertIn("(A brightened x1, B x5)", bright.stdout)
            both = subprocess.run([sys.executable, str(TOOLS / "png_compare.py"), str(host / "tex_40.png"),
                                   str(console / "tex_40.bmp"), "--brighten", "5"], capture_output=True, text=True)
            self.assertEqual(both.returncode, 1)  # both brightened: the host's clamps, the console's does not
            self.assertIn("(brightened x5)", both.stdout)

    def test_another_view_correlates_badly(self):
        a = png_compare.luma_grid(W, H, 3, picture(scene), 32, 24)
        b = png_compare.luma_grid(W, H, 3, picture(lambda x, y: scene(W - 1 - x, (y + 24) % H)), 32, 24)
        self.assertLess(png_compare.correlation(a, b), 0.5)
        self.assertAlmostEqual(png_compare.correlation(a, a), 1.0)


if __name__ == "__main__":
    unittest.main()
