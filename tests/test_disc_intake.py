"""Exercise the real CLI with a small synthetic ISO-9660 directory and MIPS ELF."""

import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest


def record(name, block, size, flags=0):
    row = bytearray((33 + len(name) + 1) & ~1)
    row[0], row[25], row[32] = len(row), flags, len(name)
    for offset, value in ((2, block), (10, size)):
        struct.pack_into("<I", row, offset, value)
        struct.pack_into(">I", row, offset + 4, value)
    row[28:32] = b"\x01\x00\x00\x01"
    row[33:33 + len(name)] = name
    return row


def image(*, machine=8, file_bytes=None, boot_sector=21, code=bytes(4), config=None):
    sector = 2048
    data = bytearray(22 * sector)
    pvd = 16 * sector
    data[pvd:pvd + 7] = b"\x01CD001\x01"
    data[pvd + 128:pvd + 132] = struct.pack("<H", sector) + struct.pack(">H", sector)
    root = record(b"\x00", 18, sector, 2)
    data[pvd + 156:pvd + 156 + len(root)] = root
    data[17 * sector:17 * sector + 7] = b"\xffCD001\x01"
    if config is None:
        config = b"BOOT = cdrom0:\\OLD.ELF;1\r\nBOOT2 = cdrom0:\\DEMO.ELF;1\r\n"
    ident = b"\x7fELF\x01\x01\x01" + bytes(9)
    elf = struct.pack("<16sHHIIIIIHHHHHH", ident, 2, machine, 1, 0x100000,
                      52, 0, 0x00920000, 52, 32, 1, 0, 0, 0)
    if file_bytes is None:
        file_bytes = len(code)
    elf += struct.pack("<8I", 1, 84, 0x100000, 0x100000, file_bytes, len(code) + 4, 5, 4) + code
    directory = (root + record(b"\x01", 18, sector, 2) +
                 record(b"SYSTEM.CNF;1", 19, len(config)) +
                 record(b"DEMO.ELF;1", boot_sector, len(elf)))
    for lba, content in ((18, directory), (19, config), (21, elf)):
        data[lba * sector:lba * sector + len(content)] = content
    return data, elf


class DiscIntakeTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.iso = Path(tmp.name) / "synthetic.iso"
        self.out = Path(tmp.name) / "workspace"

    def cli(self, action, *args, expected=0):
        result = subprocess.run([sys.executable, "ps2wii.py", action, self.iso, *args],
                                cwd=Path(__file__).resolve().parents[1], capture_output=True, text=True)
        self.assertEqual(result.returncode, expected, result.stderr)
        return result

    def test_boot2_selection_load_plan_and_extraction_preserve_input(self):
        original, elf = image()
        self.iso.write_bytes(original)
        report = json.loads(self.cli("inspect").stdout)
        self.assertEqual(report["boot_file"], "DEMO.ELF;1")
        self.assertEqual(report["elf"]["entry"], 0x100000)
        plan = report["elf_load_plan"]
        self.assertTrue(plan["entry_in_executable_segment"])
        segment, = plan["load_segments"]
        self.assertEqual((segment["file_bytes"], segment["memory_bytes"]), (4, 8))
        self.assertFalse(report["bootable_wii_conversion"])
        self.cli("scaffold", "-o", self.out)
        self.assertEqual((self.out / "assets/game.elf").read_bytes(), elf)
        self.assertEqual(self.iso.read_bytes(), original)

    def test_odd_but_valid_system_cnf_names_the_same_program(self):
        for config in (
                b"boot2 = cdrom0:\\DEMO.ELF;1\r\n", b"BOOT2\t=\tCDROM0:\\DEMO.ELF;1\r\nVER\t= 1.00\r\n",
                b"  BOOT2 = cdrom0:\\DEMO.ELF;1   \r\n", b"VER = 1.00\rBOOT2 = cdrom0:\\DEMO.ELF;1\r",
                b"\xef\xbb\xbfBOOT2 = cdrom0:\\DEMO.ELF;1\r\n", b"BOOT2 = cdrom0:\\DEMO.ELF\r\n",
                b"VER = 1.00\nBOOT2 = cdrom0:/DEMO.ELF;1"):
            with self.subTest(config=config):
                self.iso.write_bytes(image(config=config)[0])
                self.assertIn("DEMO.ELF", self.cli("inspect").stdout)
        for config in (b"VER = 1.00\r\nBOOT20 = x\r\n", b"BOOT2 =\r\n", b"BOOT2 = cdrom0:\\*;1\r\n",
                       b"BOOT2 = cdrom0:\\SUB\\DEMO.ELF;1\r\n"):
            with self.subTest(config=config):
                self.iso.write_bytes(image(config=config)[0])
                self.cli("inspect", expected=2)

    def test_invalid_input_never_creates_a_workspace(self):
        for options, detail in (({"boot_sector": 22}, "outside the image"),
                                ({"machine": 20}, "MIPS"), ({"file_bytes": 8}, "beyond the executable")):
            with self.subTest(options=options):
                original, _ = image(**options)
                self.iso.write_bytes(original)
                result = self.cli("scaffold", "-o", self.out, expected=2)
                self.assertIn(detail, result.stderr)
                self.assertFalse(self.out.exists())
                self.assertEqual(self.iso.read_bytes(), original)
