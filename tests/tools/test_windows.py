"""wii/tools/windows.py: which parts of a memory dump become code images, and how a folder of them is kept small."""
import importlib.util
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOL = Path(__file__).resolve().parents[2] / "wii" / "tools" / "windows.py"
spec = importlib.util.spec_from_file_location("windows", TOOL)
windows = importlib.util.module_from_spec(spec)
spec.loader.exec_module(windows)


def elf(*segments):
    """(address, bytes in the file, bytes in memory, flags) each."""
    out = bytearray(0x1000)
    out[:7] = b"\x7fELF\x01\x01\x01"
    struct.pack_into("<HHIIIIIHHHHHH", out, 16, 2, 8, 1, 0x100000, 52, 0, 0, 52, 32, len(segments), 40, 0, 0)
    for i, (address, filed, size, flags) in enumerate(segments):
        struct.pack_into("<8I", out, 52 + 32 * i, 1, 0x1000, address, address, filed, size, flags, 16)
    return bytes(out)


def code(seed, size):
    return b"".join(struct.pack("<I", (seed * 2654435761 + i * 40503) & 0xFFFFFFFF | 1) for i in range(size // 4))


class Windows(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.at = Path(folder.name)
        self.images = self.at / "overlays"
        self.memory = bytearray(0x400000)

    def capture(self, program, *misses):
        (self.at / "game.elf").write_bytes(program)
        (self.at / "ram.bin").write_bytes(self.memory)
        (self.at / "misses.txt").write_text("".join(f"{m:x}\n" for m in misses))
        out = subprocess.run([sys.executable, str(TOOL), "capture", str(self.at / "game.elf"), str(self.at / "ram.bin"), str(self.images),
                              str(self.at / "misses.txt")], check=True, capture_output=True, text=True).stdout
        return out, (self.at / "misses.txt").read_text().split()

    def test_a_declared_window_is_kept_and_its_misses_named(self):
        self.memory[0x200000:0x208000] = code(1, 0x8000)
        out, misses = self.capture(elf((0x100000, 0x1000, 0x1000, 5), (0x200000, 0, 0x10000, 5)), 0x200010, 0x100020)
        (image,) = self.images.iterdir()
        self.assertEqual(image.read_bytes(), bytes(self.memory[0x200000:0x208000]))
        self.assertEqual(misses, [f"{image.stem}:10", "100020"])
        self.assertIn("captured " + image.stem, out)

    def test_code_outside_every_segment_is_an_image_around_the_miss(self):
        self.memory[0x280000:0x284000] = code(2, 0x4000)
        self.memory[0x290000:0x294000] = code(3, 0x4000)  # its data, past an empty stretch
        _, misses = self.capture(elf((0x100000, 0x1000, 0x1000, 5)), 0x280100)
        (image,) = self.images.iterdir()
        self.assertTrue(image.name.startswith("00280000_"))
        self.assertEqual(image.stat().st_size, 0x14000)
        self.assertEqual(misses, [f"{image.stem}:100"])

    def test_a_part_of_a_saved_image_is_not_kept(self):
        # the same module, captured again when the memory below it is empty: its image begins later
        program = elf((0x100000, 0x1000, 0x1000, 5))
        self.memory[0x280000:0x290000] = code(5, 0x10000)
        self.capture(program, 0x280100)
        (whole,) = self.images.iterdir()
        self.memory[0x280000:0x284000] = bytes(0x4000)
        out, misses = self.capture(program, 0x284010)
        self.assertEqual(out, "")
        self.assertEqual(list(self.images.iterdir()), [whole])
        self.assertEqual(misses, [f"{whole.stem}:4010"])

    def test_fold_moves_entries_to_the_larger_image(self):
        self.images.mkdir()
        whole, other = code(6, 0x10000), code(7, 0x4000)
        for name, blob in (("00280000_00000001", whole), ("00284000_00000002", whole[0x4000:]), ("00288000_00000003", other)):
            (self.images / f"{name}.bin").write_bytes(blob)
        entries = self.at / "entries.txt"
        entries.write_text("280000\n00284000_00000002:10\n00280000_00000001:4010\n00288000_00000003:8\n")
        self.assertEqual(windows.fold(self.images, entries), 1)
        self.assertEqual(sorted(p.stem for p in self.images.iterdir()), ["00280000_00000001", "00288000_00000003"])
        self.assertEqual(entries.read_text().split(), ["280000", "00280000_00000001:4010", "00288000_00000003:8"])

    def test_the_same_code_with_other_data_is_not_kept_twice(self):
        program = elf((0x100000, 0x1000, 0x1000, 5), (0x200000, 0, 0x10000, 5))
        self.memory[0x200000:0x204000] = code(4, 0x4000)
        self.capture(program, 0x200000)
        (first,) = self.images.iterdir()
        self.memory[0x203FF0:0x204000] = b"\x77" * 16
        out, misses = self.capture(program, 0x200040)
        self.assertEqual(out, "")
        self.assertEqual(list(self.images.iterdir()), [first])
        self.assertEqual(misses, [f"{first.stem}:40"])
        self.memory[0x200000:0x204000] = code(5, 0x4000)
        self.capture(program, 0x200040)
        self.assertEqual(len(list(self.images.iterdir())), 2)

    def test_a_folder_stays_within_its_limits(self):
        self.images.mkdir()
        for n in range(windows.PER_BASE + 3):
            (self.images / f"00200000_{n:08X}.bin").write_bytes(code(n + 10, 0x400))
        self.assertEqual(windows.trim(str(self.images)), 3)
        self.assertEqual(len(list(self.images.iterdir())), windows.PER_BASE)


if __name__ == "__main__":
    unittest.main()
