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
