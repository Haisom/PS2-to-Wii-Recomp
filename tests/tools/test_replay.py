# SPDX-License-Identifier: MIT
"""wii/tools/replay.py and wii/tools/wii_net_run.py against a stand-in for the console."""
import json
import socket
import struct
import sys
import tempfile
import threading
import unittest
import zlib
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "wii" / "tools"))
import replay  # noqa: E402
import wii_net_run as net  # noqa: E402


def bmp(path, colour):
    w, h = 4, 2
    rows = (bytes(colour) * w) * h
    path.write_bytes(b"BM" + struct.pack("<IHHI", 54 + len(rows), 0, 0, 54) + struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, len(rows), 0, 0, 0, 0) + rows)


class Console:
    """What listens on a Wii: takes connections one after another and hands each to `serve`."""

    def __init__(self, serve):
        self.server = socket.create_server(("127.0.0.1", 0))
        self.port = self.server.getsockname()[1]
        self.thread = threading.Thread(target=self.loop, args=(serve,), daemon=True)
        self.thread.start()

    def loop(self, serve):
        while True:
            try:
                sock, _ = self.server.accept()
            except OSError:
                return
            with sock, sock.makefile("rb") as lines:
                serve(sock, lines)

    def close(self):
        self.server.shutdown(socket.SHUT_RDWR)
        self.server.close()
        self.thread.join(5)


class Suites(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.at = Path(self.dir.name)

    def suite(self, text):
        path = self.at / "suite.txt"
        path.write_text(text)
        return path

    def test_scenes_groups_and_shared_options(self):
        path = self.suite("# all\n* --sound\nfight --state fight3900.state --frames 300 --mark 100:hit --group quick\nmenu --frames 200 -- --census\n")
        scenes, common = replay.read_suite(path)
        self.assertEqual([s.name for s in scenes], ["fight", "menu"])
        self.assertEqual((scenes[0].start, scenes[0].marks, common), (3900, [(100, "hit")], ["--sound"]))
        self.assertEqual(scenes[1].more, ["--census"])
        self.assertEqual([s.name for s in replay.read_suite(path, "quick")[0]], ["fight"])

    def test_what_is_wrong_with_a_suite_is_said(self):
        for text in ("a --state x.state\n", "a\na\n", "a --frames 100 --mark 100:late\n", "a/b\n", "a --frames 50\n", "a --pads p --moves '1:cross'\n"):
            with self.subTest(text), self.assertRaises(replay.Bad):
                replay.read_suite(self.suite(text))
        with self.assertRaises(replay.Bad):
            replay.read_suite(self.suite("a\n"), "b")

    def test_moves_become_a_pad_script(self):
        rows = replay.pads_of_moves("10:square", 100, 50).splitlines()
        self.assertEqual(rows[0], "pads 1")
        self.assertEqual(rows[1], "100 0000 128 128 128 128")
        self.assertTrue(rows[2].startswith("110 8000 "), rows[2])
        self.assertEqual(rows[-1], "150 end")

    def test_phases_and_the_play_in_the_middle(self):
        phases = replay.phases_of([20000] * 50 + [40000] * 50, 100, 10, [(0, "calm"), (50, "busy")])
        self.assertEqual([(p["phase"], p["from"], p["to"], round(p["fps"])) for p in phases], [("calm", 10, 50, 50), ("busy", 50, 100, 25), ("all", 10, 100, 32)])
        self.assertEqual(phases[1]["slow"], 50)
        plays = [{"status": "ok", "phases": [{"mean_ms": m}]} for m in (30, 10, 20)]
        self.assertIs(replay.middle(plays), plays[2])

    def report(self, name, mean, colour):
        folder = self.at / name
        (folder / "fight").mkdir(parents=True)
        bmp(folder / "fight" / "shot-1.bmp", colour)
        report = {"scenes": [{"name": "fight", "folder": "fight", "status": "ok", "reason": "", "shots": ["shot-1.bmp"],
                              "phases": [replay.measure([mean] * 10, "all", 0, 10)]}]}
        (folder / "report.json").write_text(json.dumps(report))
        return folder

    def test_a_baseline_decides_the_exit_status(self):
        before = self.report("before", 20000, (0, 0, 0))
        for name, mean, colour, status in (("same", 20400, (9, 9, 9), 0), ("slow", 21000, (0, 0, 0), 3), ("other", 20000, (200, 0, 0), 3)):
            now = self.report(name, mean, colour)
            with self.subTest(name), mock.patch("builtins.print"):
                self.assertEqual(replay.main(["report", str(now), "--baseline", str(before)]), status)


class Network(unittest.TestCase):
    def console(self, serve):
        c = Console(serve)
        self.addCleanup(c.close)
        return c

    def test_the_receiver_is_waited_for_until_it_is_paired(self):
        answers = [b"XI-READY 2 0\n", b"XI-READY 3 1\n"]

        def serve(sock, lines):
            if lines.read(16) == b"XI-RECEIVER-INFO":
                sock.sendall(answers.pop(0))
        with mock.patch.object(net, "HBC_PORT", self.console(serve).port), mock.patch.object(net.time, "sleep"):
            self.assertEqual(net.wait_receiver("127.0.0.1", 30), 3)

    def test_nothing_or_something_else_is_no_receiver(self):
        with mock.patch.object(net, "HBC_PORT", self.console(lambda sock, lines: sock.sendall(b"hello\n")).port), mock.patch.object(net.time, "sleep"):
            self.assertIsNone(net.wait_receiver("127.0.0.1", 0))

    def push(self, held, refuse=False):
        """A program, a file and the arguments sent to a loader: (whether it went, what the loader got)."""
        got = {}

        def serve(sock, lines):
            for line in lines:
                word, *rest = line.decode().rstrip("\n").split(" ", 3)
                if word == "GO":
                    sock.sendall(b"OK\n")
                    return
                if word == "ARGS":
                    got[word] = lines.read(int(rest[0]))
                elif word == "FILE" and refuse:
                    sock.sendall(b"FAIL card\n")
                    continue
                elif word in held:
                    sock.sendall(b"HAVE\n")
                    continue
                else:
                    sock.sendall(b"SEND\n")
                    data = lines.read(int(rest[0]))
                    self.assertEqual(zlib.crc32(data), int(rest[1], 16))
                    got[" ".join([word, *rest[2:]])] = data
                sock.sendall(b"OK\n")
        with tempfile.TemporaryDirectory() as d:
            for name in ("program", "loader", "state"):
                (Path(d) / name).write_bytes(name.encode() * 100)
            went = net.push_program("127.0.0.1", self.console(serve).port, f"{d}/program", 5, lambda text: None, f"{d}/loader", ["--run", "5"],
                                    [("t/replay/a b.state", f"{d}/state")])
        return went, got

    def test_program_files_and_arguments_arrive(self):
        went, got = self.push(held=())
        self.assertTrue(went)
        self.assertEqual(got, {"PROGRAM": b"program" * 100, "FILE t/replay/a b.state": b"state" * 100, "LOADER": b"loader" * 100, "ARGS": b"--run\x005\x00"})

    def test_what_the_card_or_the_receiver_has_is_not_sent(self):
        went, got = self.push(held=("PROGRAM", "FILE", "LOADER"))
        self.assertTrue(went)
        self.assertEqual(got, {"ARGS": b"--run\x005\x00"})

    def test_a_run_without_its_files_does_not_start(self):
        went, got = self.push(held=("PROGRAM",), refuse=True)
        self.assertFalse(went)
        self.assertNotIn("ARGS", got)

    def test_a_scene_that_finds_no_console_is_said(self):
        a = SimpleNamespace(wii="127.0.0.1", title="t", common=[], net=SimpleNamespace(program_port=1, back_timeout=0))
        s = SimpleNamespace(state=None, moves="", pads=None, shot=[], frames=10, more=[], name="a")
        with self.assertRaises(replay.Bad):
            replay.on_wii(a, s, Path("unused"), lambda text: None)


if __name__ == "__main__":
    unittest.main()
