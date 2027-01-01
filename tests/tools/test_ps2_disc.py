#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# ps2_disc.py on synthetic images (no game data): split and its check, pack from a trace (merged,
# overlapping, out of order), the pack's bytes and index, info on both, and refusals.
import contextlib
import io
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "wii", "tools"))
import ps2_disc  # noqa: E402

SECTOR = 2048


def image(sectors):
    data = bytearray(sectors * SECTOR)
    for i in range(0, len(data), 4):
        data[i:i + 4] = struct.pack("<I", (i * 2654435761) & 0xFFFFFFFF)
    # a primary volume descriptor at sector 16, for info
    if sectors > 16:
        pvd = 16 * SECTOR
        data[pvd:pvd + 6] = b"\x01CD001"
        data[pvd + 40:pvd + 72] = b"SYNTHETIC".ljust(32)
    return bytes(data)


def slurp(path):
    with open(path, "rb") as f:
        return f.read()


def run(*argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = ps2_disc.main(list(argv))
    return rc, out.getvalue() + err.getvalue()


class DiscTool(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name
        self.data = image(40)
        self.iso = os.path.join(self.dir, "disc.iso")
        with open(self.iso, "wb") as f:
            f.write(self.data)

    def tearDown(self):
        self.tmp.cleanup()

    def path(self, name):
        return os.path.join(self.dir, name)

    def test_split_pieces_join_back(self):
        for piece, count in (("10000", 9), ("8K", 10), ("1G", 1)):
            out = self.path(f"cut{piece}")
            rc, text = run("split", self.iso, out, "--piece", piece)
            self.assertEqual(rc, 0, text)
            names = sorted(os.listdir(out))
            self.assertEqual(names, [f"disc.{i:03d}" for i in range(count)])
            joined = b"".join(slurp(os.path.join(out, n)) for n in names)
            self.assertEqual(joined, self.data)
            rc, text = run("info", os.path.join(out, "disc"))
            self.assertEqual(rc, 0, text)
            self.assertIn(f"{len(self.data)} bytes", text)
            self.assertIn("SYNTHETIC", text)

    def test_split_refuses_a_piece_too_big_for_fat32(self):
        rc, text = run("split", self.iso, self.path("x"), "--piece", "4G")
        self.assertEqual(rc, 1)
        self.assertIn("FAT32", text)
        rc, text = run("split", self.iso, self.path("x"), "--piece", "0")
        self.assertEqual(rc, 1)

    def write_trace(self, text):
        p = self.path("trace.txt")
        with open(p, "w") as f:
            f.write(text)
        return p

    def test_pack_holds_the_traced_sectors(self):
        trace = self.write_trace("# a comment\n16 1\n30 4\n0 2\n17 2\n31 1\n1 1\n\n39 1\n")
        out = self.path("p.wlpk")
        rc, text = run("pack", self.iso, trace, out)
        self.assertEqual(rc, 0, text)
        st = ps2_disc.Stored(out)
        disc, ranges = ps2_disc.read_pack_index(st)
        self.assertEqual(disc, len(self.data))
        self.assertEqual([(a, b) for a, b, _ in ranges], [(0, 2), (16, 3), (30, 4), (39, 1)])
        for first, count, at in ranges:
            self.assertEqual(st.read(at, count * SECTOR), self.data[first * SECTOR:(first + count) * SECTOR])
            self.assertEqual(at % SECTOR, 0)
        st.close()
        self.assertEqual(os.path.getsize(out), SECTOR + 10 * SECTOR)
        rc, text = run("info", out, "--ranges")
        self.assertEqual(rc, 0, text)
        self.assertIn("4 ranges, 10 sectors held", text)
        self.assertIn("16 3", text)

    def test_pack_from_pieces_matches_pack_from_the_image(self):
        run("split", self.iso, self.path("cut"), "--piece", "6000")
        trace = self.write_trace("5 7\n20 3\n")
        self.assertEqual(run("pack", self.iso, trace, self.path("a.wlpk"))[0], 0)
        self.assertEqual(run("pack", self.path("cut/disc"), trace, self.path("b.wlpk"))[0], 0)
        self.assertEqual(slurp(self.path("a.wlpk")), slurp(self.path("b.wlpk")))

    def test_a_bad_trace_is_refused(self):
        for text in ("39 2\n", "1\n", "a b\n", "3 0\n", "-1 2\n", "1 " + "1" * 300 + "\n"):
            rc, msg = run("pack", self.iso, self.write_trace(text), self.path("bad.wlpk"))
            self.assertEqual(rc, 1, text)

    def test_a_bad_pack_is_refused(self):
        trace = self.write_trace("2 3\n10 1\n")
        good = self.path("g.wlpk")
        run("pack", self.iso, trace, good)
        blob = slurp(good)

        def altered(at, raw):
            b = bytearray(blob)
            b[at:at + len(raw)] = raw
            p = self.path("bad.wlpk")
            with open(p, "wb") as f:
                f.write(b)
            return run("info", p)

        self.assertEqual(altered(0, b"WLPS2PAK")[0], 0)
        self.assertEqual(altered(8, struct.pack("<I", 2))[0], 1)
        self.assertEqual(altered(24, struct.pack("<I", 1 << 28))[0], 1)  # more ranges than the file holds
        self.assertEqual(altered(HEADER_ENTRY1 + 0, struct.pack("<I", 3))[0], 1)  # overlaps range 0
        self.assertEqual(altered(HEADER_ENTRY1 + 8, struct.pack("<Q", 1 << 40))[0], 1)  # data past the end
        rc, text = run("pack", good, trace, self.path("again.wlpk"))
        self.assertEqual(rc, 1)
        self.assertIn("a pack already", text)


HEADER_ENTRY1 = ps2_disc.HEADER + ps2_disc.ENTRY

if __name__ == "__main__":
    unittest.main()
