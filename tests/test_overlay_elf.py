"""Check extraction of simple read-only Wii overlay payloads."""
from pathlib import Path
import struct
import unittest

from ps2wii import _read_ppc_elf
from tools.overlay_elf import binary_payload


BASE = 0x92000200


def linked():
    # One segment covering the ELF header plus two sections with a nonzero
    # padding pattern in the file. The binary output must zero-fill the gap.
    data = bytearray(0x300)
    ident = b"\x7fELF\x01\x02\x01".ljust(16, b"\0")
    struct.pack_into(">16sHHIIIIIHHHHHH", data, 0, ident, 2, 20, 1, BASE, 52, 0x240, 0, 52, 32, 1, 40, 4, 3)
    struct.pack_into(">8I", data, 52, 1, 0, BASE-512, BASE-512, 0x20c, 0x20c, 5, 0x100)
    data[0x200:0x20c] = b"\x4e\x80\x00\x20xxxx\x01\x23\x45\x67"
    names = b"\0.text\0.rodata\0.shstrtab\0"
    data[0x210:0x210+len(names)] = names
    for i, fields in enumerate(((1, 1, 6, BASE, 512, 4), (7, 1, 2, BASE+8, 520, 4),
                                (15, 3, 0, 0, 0x210, len(names))), start=1):
        struct.pack_into(">10I", data, 0x240 + i*40, *fields, 0, 0, 4, 0)
    return bytes(data)


class ExtractionTests(unittest.TestCase):
    def setUp(self):
        self.data = linked()
        self.sections, _, _ = _read_ppc_elf(Path("synthetic.elf"), data=self.data)

    def test_section_bytes_and_zero_fill(self):
        self.assertEqual(binary_payload(self.data, self.sections[::-1], BASE, 12),
                         bytes.fromhex("4e800020 00000000 01234567"))

    def test_defer_unsupported_program_layouts(self):
        for offset, fmt, value in ((5, "B", 1), (16, "H", 1), (18, "H", 8), (28, "I", 0xffffff00),
                                    (42, "H", 12), (44, "H", 2), (52, "I", 4), (56, "I", 16),
                                    (64, "I", BASE), (68, "I", 128), (72, "I", 0), (76, "I", 7)):
            with self.subTest(offset=offset):
                data = bytearray(self.data)
                struct.pack_into(">" + fmt, data, offset, value)
                self.assertIsNone(binary_payload(bytes(data), self.sections, BASE, 12))
        for length in (0, 51, 83, 523):
            self.assertIsNone(binary_payload(self.data[:length], self.sections, BASE, 12))

    def test_defer_missing_overlapping_or_special_sections(self):
        for change in ({"type": 8}, {"flags": 3}, {"offset": 0}, {"size": 0},
                       {"address": BASE+2, "offset": 514}, {"size": 8}):
            with self.subTest(change=change):
                modified = [self.sections[0], {**self.sections[1], **change}]
                self.assertIsNone(binary_payload(self.data, modified, BASE, 12))
        for parts in ([], self.sections[:1], self.sections[1:]):
            self.assertIsNone(binary_payload(self.data, parts, BASE, 12))
