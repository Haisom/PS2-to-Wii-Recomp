"""Synthetic big-endian PowerPC objects, no SDK or title inputs required."""
from pathlib import Path
import struct
import unittest

from ps2wii import _read_ppc_elf
from tools.overlay_elf import rename_symbols


SH = 0x100
SYM = 0x50
STR = 0xa0


def relocatable():
    data = bytearray(SH + 6 * 40)
    struct.pack_into(">16sHHIIIIIHHHHHH", data, 0, b"\x7fELF\x01\x02\x01", 1, 20, 1, 0, 0, SH,
                     0, 52, 0, 0, 40, 6, 5)
    data[0x34:0x38] = b"\x48\x00\x00\x01"
    struct.pack_into(">III", data, 0x38, 0, (2 << 8) | 10, 0)  # R_PPC_REL24 to symbol 2
    names = b"\0.text\0.rela.text\0.symtab\0.strtab\0.shstrtab\0"
    strings = b"\0some_body\0callee\0"
    data[STR:STR + len(strings)] = strings
    data[0xc0:0xc0 + len(names)] = names
    for n, (name, section) in enumerate(((1, 1), (11, 0), (6, 0)), 1):
        struct.pack_into(">IIIBBH", data, SYM + 16*n, name, 0, 4 if section else 0, 0x12, 0, section)
    for i, row in enumerate((
        (1, 1, 6, 0, 0x34, 4, 0, 0, 4, 0),
        (7, 4, 0, 0, 0x38, 12, 3, 1, 4, 12),
        (18, 2, 0, 0, SYM, 64, 4, 1, 4, 16),
        (26, 3, 0, 0, STR, len(strings), 0, 0, 1, 0),
        (34, 3, 0, 0, 0xc0, len(names), 0, 0, 1, 0),
    ), 1):
        struct.pack_into(">10I", data, SH + 40*i, *row)
    return bytes(data)


class RenameTests(unittest.TestCase):
    def test_definition_sibling_reference_and_shared_suffix(self):
        original = relocatable()
        result = rename_symbols(original, {"some_body": "private_body", "callee": "private_sibling",
                                           "unused": "unused_sibling"})
        self.assertIsNotNone(result)
        sections, defined, undefined = _read_ppc_elf(Path("fixture.o"), data=result)
        self.assertEqual(defined, {"private_body": (0, 4, 1)})
        self.assertEqual(set(undefined), {"private_sibling", "body"})
        self.assertEqual(sections, _read_ppc_elf(Path("fixture.o"), data=original)[0])
        self.assertEqual(result[:SYM], original[:SYM])  # includes code and relocation
        for pos in (SYM + 16, SYM + 32):
            self.assertEqual(result[pos+4:pos+16], original[pos+4:pos+16])
        self.assertEqual(result[SYM+48:SH], original[SYM+48:SH])

    def test_fallback_for_missing_and_ambiguous_names(self):
        for mapping in ({}, {"absent": "new"}, {"some_body": "body"}, {"callee": "bad\0name"},
                        {"callee": "same", "some_body": "same"}):
            self.assertIsNone(rename_symbols(relocatable(), mapping))

    def test_fallback_for_unsupported_or_overlapping_tables(self):
        original = relocatable()
        for data in (original[:32], original[:-1], original + b"extra"):
            self.assertIsNone(rename_symbols(data, {"some_body": "new"}))
        for offset, fmt, value in (
            (5, "B", 1), (18, "H", 8), (16, "H", 2), (44, "H", 1), (SH+40+8, "I", 0x800),
            (SH+40+16, "I", SYM), (SH+120+24, "I", 5), (SH+120+36, "I", 24),
            (SH+160+16, "I", 0xfffffff0), (SYM+16, "I", 999), (SYM+32, "I", 1),
            (SYM+28, "B", 2), (STR, "B", 1),
        ):
            with self.subTest(offset=offset):
                data = bytearray(original)
                struct.pack_into(">" + fmt, data, offset, value)
                self.assertIsNone(rename_symbols(bytes(data), {"some_body": "new"}))
