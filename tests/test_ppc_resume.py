"""Interrupted native builds, using only synthetic PowerPC object files."""
from collections import Counter
from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import ps2wii
from tools.ppc_progress import object_digest


def fixture():
    # ELF32 MSB, ET_REL, EM_PPC, with a null section and one byte string table.
    ident = b"\x7fELF\x01\x02\x01".ljust(16, b"\0")
    header = struct.pack(">16sHHIIIIIHHHHHH", ident, 1, 20, 1, 0, 0, 52, 0, 52, 0, 0, 40, 2, 1)
    return header + bytes(40) + struct.pack(">10I", 0, 3, 0, 0, 132, 1, 0, 0, 1, 0) + b"\0"


class ResumeTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.generated = self.root / "generated"
        self.out = self.root / "objects"
        self.compiler = self.root / "compiler"
        self.compiler.write_bytes(b"compiler 1")
        self.include = self.root / "include"
        for path in (self.generated / "nested", self.include / "ps2"):
            path.mkdir(parents=True)
        (self.include / "ps2/generated.hpp").touch()
        for name in ("units.hpp", "table.cpp", "nested/unit.cpp", "unit.cpp"):
            (self.generated / name).write_text(name)
        self.calls = []
        self.error = None
        self.broken = False

    def invoke(self, cmd, **kwargs):
        if cmd[1:] == ["--version"]:
            return subprocess.CompletedProcess(cmd, 0, "compiler v1\n", "")
        name = Path(cmd[cmd.index("-c") + 1]).relative_to(self.generated).as_posix()
        self.calls.append(name)
        output = Path(cmd[cmd.index("-o") + 1])
        output.write_bytes(fixture()[:52] if self.broken else fixture())
        return subprocess.CompletedProcess(cmd, int(name == self.error), "", "")

    def compile(self, *extra):
        self.calls.clear()
        args = ps2wii.make_parser().parse_args([
            "compile-ppc", str(self.generated), "--compiler", str(self.compiler),
            "--output", str(self.out), "--runtime-include", str(self.include),
            "--jobs", "2", *extra,
        ])
        with patch("subprocess.run", side_effect=self.invoke), redirect_stdout(io.StringIO()):
            ps2wii.compile_ppc_command(args)
        return json.loads((self.out / "compile-report.json").read_bytes())

    def test_single_source_hash_and_noop_resume(self):
        with patch.object(ps2wii, "_sha256_file", wraps=ps2wii._sha256_file) as hashes:
            self.assertEqual(self.compile()["compile_attempts"], 3)
        self.assertEqual(Counter(c.args[0] for c in hashes.call_args_list if c.args[0].suffix == ".cpp"),
                         Counter(self.generated.rglob("*.cpp")))
        self.assertEqual(self.compile("--resume")["reused_objects"], 3)
        self.assertEqual(self.calls, [])
        self.compiler.write_bytes(b"compiler 2")
        self.assertEqual(self.compile("--resume")["compile_attempts"], 3)
        for extra in (["--resume", "--optimization", "Os"], ["--resume", "--boot-diagnostics"]):
            with self.assertRaisesRegex(ps2wii.DiscError, "Cannot resume"):
                self.compile(*extra)
        (self.include / "ps2/generated.hpp").write_bytes(b"changed")
        with self.assertRaisesRegex(ps2wii.DiscError, "Cannot resume"):
            self.compile("--resume")

    def test_failure_and_interrupted_receipt(self):
        self.error = "nested/unit.cpp"
        with self.assertRaisesRegex(ps2wii.DiscError, "1 of 3"):
            self.compile()
        self.assertFalse((self.out / "nested/unit.o").exists())
        self.assertFalse(list(self.out.rglob("*.tmp")))
        journal = self.out / "compile-progress.jsonl"
        with journal.open("ab") as fp:
            fp.write(b'["incomplete')
        self.error = None
        self.assertEqual(self.compile("--resume")["compile_attempts"], 1)
        self.assertEqual(self.calls, ["nested/unit.cpp"])
        self.assertEqual(self.compile("--resume")["reused_objects"], 3)
        journal.unlink()  # pre-receipt object directory
        self.assertEqual(self.compile("--resume")["compile_attempts"], 3)

    def test_changed_or_missing_object_rebuilt_individually(self):
        self.compile()
        obj = self.out / "unit.o"
        obj.write_bytes(fixture()[:-1] + b"!")
        self.assertEqual(self.compile("--resume")["compile_attempts"], 1)
        self.assertEqual(self.calls, ["unit.cpp"])
        self.assertEqual(obj.read_bytes(), fixture())
        obj.unlink()
        self.broken = True
        with self.assertRaisesRegex(ps2wii.DiscError, "1 of 3"):
            self.compile("--resume")
        self.assertFalse(obj.exists())
        for data in (fixture()[:52], fixture()[:131], fixture()[:-1], b"", b"not ELF",
                     fixture().replace(b"\x00\x14", b"\x00\x08", 1)):
            obj.write_bytes(data)
            self.assertIsNone(object_digest(obj))

    def test_strict_iop_header_invalidates_resume(self):
        (self.generated / "units.hpp").unlink()
        for name in ("ioprecomp.strict-aot", "iop_table.cpp", "iop_module_table.cpp"):
            (self.generated / name).touch()
        header = self.root / "src/iop/iop.hpp"
        header.parent.mkdir(parents=True)
        header.touch()
        self.assertEqual(self.compile()["translation_kind"], "iop")
        self.assertEqual(self.compile("--resume")["reused_objects"], 5)
        header.write_bytes(b"changed")
        with self.assertRaisesRegex(ps2wii.DiscError, "Cannot resume"):
            self.compile("--resume")
