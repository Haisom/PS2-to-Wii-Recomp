"""The host side of the tools in wii/tools, on made-up data."""

import importlib.util
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

TOOLS = Path(__file__).resolve().parents[1] / "wii/tools"


def load(name):
    spec = importlib.util.spec_from_file_location(name, TOOLS / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class WiiToolTests(unittest.TestCase):
    def test_vector_program_keys_match_the_runtime(self):
        # tests/fixtures/guest_order.cpp checks the same numbers on big-endian PowerPC.
        vu_static = load("vu_static")
        code = bytes((i * 7 + (i >> 8)) & 0xFF for i in range(16384))
        pcs = [0x100, 0x108, 0x110]
        self.assertEqual(vu_static.program_key_moved(code, pcs, 0x108, 16383), 0xC741FF31BD09A084)
        self.assertEqual(vu_static.program_key(code, pcs, 0x108), 0x2994E6086268536A)

    def test_a_moved_program_keeps_its_key(self):
        vu_static = load("vu_static")
        body = bytes(range(1, 25))
        keys = set()
        for at in (0x0, 0x800, 0x3FF0):  # the last one goes on at 0
            code = bytearray(16384)
            for i, b in enumerate(body):
                code[(at + i) & 16383] = b
            pcs = sorted((at + i) & 16383 for i in range(0, 24, 8))
            keys.add(vu_static.program_key_moved(bytes(code), pcs, at, 16383))
        self.assertEqual(len(keys), 1)

    def test_a_made_memory_card_checks_and_a_spoiled_one_does_not(self):
        with TemporaryDirectory() as tmp:
            tool, card = TOOLS / "mcformat.py", Path(tmp) / "card.ps2"

            def run(*args):
                return subprocess.run([sys.executable, tool, *args], capture_output=True, text=True).returncode

            self.assertEqual(run(card), 0)
            self.assertEqual(card.stat().st_size, 16384 * 528)
            self.assertEqual(run("check", card), 0)
            self.assertNotEqual(run(card), 0)  # an existing card is not overwritten
            self.assertEqual(run(card, "--force", "--break-ecc", "0"), 0)
            self.assertNotEqual(run("check", card), 0)

    def test_split_disc_joins_to_the_same_bytes(self):
        with TemporaryDirectory() as tmp:
            iso, out = Path(tmp) / "a.iso", Path(tmp) / "card"
            data = bytes((i * 31 + (i >> 11)) & 0xFF for i in range(2048 * 40))
            iso.write_bytes(data)
            subprocess.run([sys.executable, TOOLS / "ps2_disc.py", "split", iso, out, "--piece", str(2048 * 16)], check=True,
                           stdout=subprocess.DEVNULL)
            pieces = sorted(p for p in out.iterdir() if p.suffix[1:].isdigit())
            self.assertGreater(len(pieces), 1)
            self.assertEqual(b"".join(p.read_bytes() for p in pieces), data)

    def test_command_lines(self):
        for tool in ("dolphin_hostprof", "dolphin_run", "png_compare", "ps2_disc", "qemu_icount", "step_census", "vu_static",
                     "vudis", "wii_net_run", "wl_profile"):
            with self.subTest(tool):
                subprocess.run([sys.executable, TOOLS / (tool + ".py"), "--help"], check=True, stdout=subprocess.DEVNULL)


if __name__ == "__main__":
    unittest.main()
