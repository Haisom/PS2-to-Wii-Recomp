"""wii/tools/explore.py: what it tunes a translation by."""
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "wii" / "tools"))
import explore

NOP = (0x8000033C, 0x000002FF)


def program(*pairs):
    return b"".join(struct.pack("<II", *p) for p in (*pairs, *[NOP] * (512 - len(pairs))))


class Explore(unittest.TestCase):
    def test_flag_readers_are_found(self):
        self.assertFalse(explore.reads_flags(program()))
        for op in (0x14, 0x15, 0x16, 0x17, 0x18, 0x1A, 0x1B):
            self.assertTrue(explore.reads_flags(program(NOP, (op << 25, 0x2FF))), hex(op))
        for op in (0x10, 0x12, 0x1C, 0x24):  # the clip flags' instructions and a jump
            self.assertFalse(explore.reads_flags(program((op << 25, 0x2FF))), hex(op))

    def test_a_number_is_not_an_instruction(self):
        self.assertFalse(explore.reads_flags(program((0x1A << 25, 0x800002FF))))

    def test_samples_are_counted_by_unit(self):
        symbols = """0000000000001000 T main
0000000000001100 T _ZN3gen26m_001F0160_00000001_unit_0001ERN3ps23CpuEjj
0000000000001200 T _ZN3gen26m_001F0160_00000001_unit_0002ERN3ps23CpuEjj
0000000000001300 T _ZN3ps25otherEv
"""
        counts = explore.count_units(symbols, [-0x10, 0, 0x100, 0x1FF, 0x200, 0x300])
        self.assertEqual(counts, {"m_001F0160_00000001_unit_0001": 2, "m_001F0160_00000001_unit_0002": 1})
        self.assertEqual(explore.count_units("", [1, 2]), {})

    def test_the_busiest_units_hold_the_share_asked_for(self):
        counts = {"a": 90, "b": 6, "c": 3, "d": 1}
        self.assertEqual(explore.busiest(counts, 90), ["a"])
        self.assertEqual(explore.busiest(counts, 97), ["a", "b", "c"])
        self.assertEqual(explore.busiest({}, 97), [])

    def test_covers_of_several_runs(self):
        with tempfile.TemporaryDirectory() as folder:
            kept, more, generated = Path(folder) / "cover.txt", Path(folder) / "more.txt", Path(folder) / "generated"
            more.write_text("main 00100000\nmain 00101010 F\nm_001F0160_42CFEE72_ 001f2000\nhalf a li")
            explore.merge_cover(kept, more)
            more.write_text("main 00100000\nmain 00100000 F\n")
            explore.merge_cover(kept, more)
            self.assertEqual(kept.read_text(), "m_001F0160_42CFEE72_ 001f2000\nmain 00100000\nmain 00100000 F\nmain 00101010 F\n")
            generated.mkdir()
            for name, at in (("unit_0000", "00100000"), ("unit_0001", "00101000"), ("unit_0002", "001F2000"), ("m_001F0160_42CFEE72_unit_0002", "001F2000"), ("vu1_unseen_000", "00100000")):
                (generated / f"{name}.cpp").write_text(f"PS2_AT(0x{at}u);\n")
            self.assertEqual(explore.units_that_ran(generated, kept), ["m_001F0160_42CFEE72_unit_0002", "unit_0000"])

    def test_blocks_of_several_runs(self):
        with tempfile.TemporaryDirectory() as folder:
            kept, more = Path(folder) / "iop.txt", Path(folder) / "more.txt"
            more.write_text("00000100 2 5 0000000A 0000000B\n00000200 1 1 0000000C\n00000300 2 7 0000000D")  # (the last is cut off)
            explore.merge_blocks(kept, more)
            self.assertEqual(kept.read_text(), "00000100 2 5 0000000A 0000000B\n00000200 1 1 0000000C\n")
            more.write_text("00000100 2 3 0000000A 0000000B\n00000100 2 1 0000000A 0000000C\n")
            explore.merge_blocks(kept, more)
            self.assertEqual(kept.read_text(), "00000100 2 8 0000000A 0000000B\n00000100 2 1 0000000A 0000000C\n00000200 1 1 0000000C\n")

    def test_what_a_check_of_strips_found(self):
        with tempfile.TemporaryDirectory() as folder:
            report = Path(folder) / "strips.txt"
            report.write_text("0123456789ABCDEF tft 12 400 wrong: 0 0 0 0 0; 3; 0.06 2.5\n"
                              "1123456789ABCDEF - 1 20 wrong: 0 0 2 0 0; 0; 0.06 1e+06\n"
                              "2123456789ABCDEF t 0 0 wrong: 0 0 0 0 0; 9; 0 0\n"
                              "3123456789ABCDEF t 5 200 wrong: 0 0 2 0 0; 0; 0.06 1\n"
                              "4123456789ABCDEF t 5 2000 wrong: 0 0 0 0 1; 0; 0.06 1\n"
                              "5123456789ABCDEF bend 9 300 wrong: 0 0 0 0 0; 0; 0 0\n"
                              "6123456789ABCDEF bend 9 3000 wrong: 0 0 1 0 0; 0; 0 0\n")
            ways, wrong = explore.found_by_check(report)
            self.assertEqual(ways, {"0123456789ABCDEF tft", "1123456789ABCDEF -", "3123456789ABCDEF t", "4123456789ABCDEF t", "5123456789ABCDEF bend", "6123456789ABCDEF bend"})  # (the third was refused each time)
            self.assertEqual(wrong, {"1123456789ABCDEF", "4123456789ABCDEF", "6123456789ABCDEF"})
            self.assertEqual(explore.found_by_check(Path(folder) / "none"), (set(), set()))

    def test_how_far_pictures_are_apart(self):
        with tempfile.TemporaryDirectory() as folder:
            runs = [Path(folder) / n for n in "abc"]
            for run, pixels in zip(runs, (bytes(300), bytes([32]) * 297 + b"\0\x21\0", bytes(300))):
                (run / "frames").mkdir(parents=True)
                (run / "frames" / "1.ppm").write_bytes(b"P6\n10 10\n255\n" + pixels)
            (runs[2] / "frames" / "2.ppm").write_bytes(b"")
            self.assertEqual(explore.far_apart(runs[0], runs[0]), 0.0)
            self.assertAlmostEqual(explore.far_apart(runs[0], runs[1]), 0.01)
            self.assertEqual(explore.far_apart(runs[0], runs[2]), 1.0)

    def test_runs_are_the_same_by_memory_and_pictures(self):
        with tempfile.TemporaryDirectory() as folder:
            runs = [Path(folder) / n for n in ("one", "other")]
            for r in runs:
                (r / "frames").mkdir(parents=True)
                (r / "frames" / "frame_00030.ppm").write_bytes(b"picture")
                (r / "ram.bin").write_bytes(b"memory")
            self.assertTrue(explore.same_run(*runs))
            (runs[1] / "frames" / "frame_00030.ppm").write_bytes(b"pictura")
            self.assertFalse(explore.same_run(*runs))
            (runs[1] / "frames" / "frame_00030.ppm").write_bytes(b"picture")
            (runs[1] / "ram.bin").write_bytes(b"memorx")
            self.assertFalse(explore.same_run(*runs))
            (runs[1] / "ram.bin").unlink()
            self.assertFalse(explore.same_run(*runs))


if __name__ == "__main__":
    unittest.main()
