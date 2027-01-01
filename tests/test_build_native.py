from argparse import Namespace
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

from ps2wii import DiscError, make_parser, verify_ee_units
from tools import build_native as pipeline


class BuildTests(unittest.TestCase):
    def test_ee_unit_sizes_and_sources_must_match_the_table(self):
        cmd = ["translate-game", "example.elf", "--recompiler", "tool", "--output", "private"]
        parser = make_parser()
        self.assertEqual(parser.parse_args(cmd).ee_unit_kib, 16)
        with TemporaryDirectory() as tmp:
            base = Path(tmp)
            for kib in (4, 8, 16):
                args = parser.parse_args(cmd + ["--ee-unit-kib", str(kib)])
                words = kib * 8
                array = ("const std::uint32_t %s[" + str(2 * words) + "] = {0x80000000u," + "0u," * (words - 1) +
                         "0," + "1," * (words - 1) + "};\n")
                boot = (array % "entries_0000") + "case 1u: goto L_00100000;\nm_0001_A_unit_000A(c, 1u, depth);"
                external = (array % "m_0001_A_entries_000A") + "case 1u: goto L_00000000;"
                (base / "unit_0000.cpp").write_text(boot)
                (base / "m_0001_A_unit_000A.cpp").write_text(external)
                resident = "{0x00100000u, %du, &unit_0000, entries_0000},\n" % (1024 * kib)
                module = "{0x00000000u, %du, &m_0001_A_unit_000A, m_0001_A_entries_000A},\n" % (1024 * kib)
                table = base / "table.cpp"
                table.write_text(resident + module)
                self.assertEqual(verify_ee_units(base, args.ee_unit_kib),
                                 {"units": 2, "entries": 2, "direct_calls": 1})
                for bad in (boot.replace("00100000", "00100004"), boot.replace("c, 1u", "c, 2u"),
                            boot.replace("{0x80000000u,", "{0u,"), boot.replace("0u,0u,", "0u,", 1),
                            boot.replace("1,1,", "1,2,", 1)):
                    (base / "unit_0000.cpp").write_text(bad)
                    with self.assertRaises(DiscError):
                        verify_ee_units(base, kib)
                (base / "unit_0000.cpp").write_text(boot)
                table.write_text(resident + module.replace(str(1024 * kib), "512"))
                with self.assertRaisesRegex(DiscError, "unit sizes"):
                    verify_ee_units(base, kib)
                for broken in (resident, resident + module + module):
                    table.write_text(broken)
                    with self.assertRaisesRegex(DiscError, "unit sources"):
                        verify_ee_units(base, kib)

    def test_output_restrictions(self):
        with TemporaryDirectory() as tmp:
            base = Path(tmp)
            for path in (pipeline.ROOT / "source-copy", base, base / "bad path", base / "bad&name"):
                with self.assertRaises(ValueError):
                    pipeline.validate_output(path)
            (base / ".git").mkdir()
            with self.assertRaisesRegex(ValueError, "outside Git"):
                pipeline.validate_output(base / "generated")

    def test_host_tools_follow_the_installation(self):
        with TemporaryDirectory() as tmp:
            sdk = Path(tmp)
            (sdk / "devkitPPC/bin").mkdir(parents=True)
            native = sdk / "devkitPPC/bin/powerpc-eabi-g++"
            native.write_bytes(b"fixture")
            with patch.object(pipeline.shutil, "which", return_value="/usr/bin/make"):
                self.assertEqual(pipeline.host_tools(sdk), (native, Path("/usr/bin/make")))
            windows = sdk / "devkitPPC/bin/powerpc-eabi-g++.exe"
            windows.write_bytes(b"fixture")
            self.assertEqual(pipeline.host_tools(sdk), (windows, sdk / "msys2/usr/bin/make.exe"))

    def test_early_stop_and_isolated_strict_build(self):
        with TemporaryDirectory() as tmp:
            sdk = Path(tmp)
            for file in ("devkitPPC/bin/powerpc-eabi-g++.exe", "msys2/usr/bin/make.exe",
                         "devkitPPC/wii_rules", "test.iso", "ee.exe"):
                target = sdk / file
                target.parent.mkdir(exist_ok=True, parents=True)
                target.write_bytes(b"fixture")
            args = Namespace(iso=sdk / "test.iso", recompiler=sdk / "ee.exe", devkitpro=sdk,
                             output=sdk / "diagnostic", runtime_bin=None, slot_bytes=2 << 20, jobs=2, units_per_chunk=1,
                             ee_unit_kib=4)
            with patch.object(pipeline.subprocess, "run", return_value=subprocess.CompletedProcess([], 4)) as run:
                with self.assertRaisesRegex(ValueError, "modules failed"):
                    pipeline.build(args)
                self.assertEqual(run.call_count, 1)
            state = json.loads((args.output / "build-state.json").read_text())
            self.assertEqual((state["status"], state["current"], state["exit_code"]), ("stopped", "modules", 4))
            args.output = sdk / "second"
            with patch.dict("os.environ", {"PS2WII_VU_GENERATED": "stale"}), \
                    patch.object(pipeline.subprocess, "run", return_value=subprocess.CompletedProcess([], 0)) as run, \
                    patch("tools.wii_probe.overlay_files", side_effect=ValueError("missing fixture index")):
                with self.assertRaisesRegex(ValueError, "missing fixture index"):
                    pipeline.build(args)
                calls = run.call_args_list
                self.assertIn("--strict-aot", calls[3].args[0])
                command = calls[4].args[0]
                self.assertEqual(command[command.index("--ee-unit-kib") + 1], "4")
                self.assertIn("--units-per-chunk", calls[-2].args[0])
                self.assertIn("STRICT_AOT=1", calls[-1].args[0])
                self.assertIn("CODE_OVERLAYS=1", calls[-1].args[0])
                self.assertNotIn("PS2WII_VU_GENERATED", calls[-1].kwargs["env"])
            self.assertEqual(args.iso.read_bytes(), b"fixture")
            state = json.loads((args.output / "build-state.json").read_text())
            self.assertEqual((state["current"], state["status"]), ("verify-package", "stopped"))
            self.assertFalse(state["gameplay_verified"])
