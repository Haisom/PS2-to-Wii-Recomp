"""wii/tools/autotests.py without the network or a build: a program's text in the log, and the verdict on it."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "wii" / "tools"))
import autotests  # noqa: E402


class Autotests(unittest.TestCase):
    def text(self, log):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "log"
            path.write_bytes(log)
            return autotests.text_of(path)

    def test_the_runtimes_own_lines_are_not_the_programs(self):
        got = self.text(b"[ee] boot\r\n-- TEST BEGIN\r\n  a: 1 \r\n[mc] card in slot 1\n\nb [x] 2\n-- TEST END\n[ee] stopped\n")
        self.assertEqual(got, (["-- TEST BEGIN", "  a: 1", "", "b [x] 2", "-- TEST END"], True))

    def test_a_run_that_ends_early_says_so(self):
        self.assertEqual(self.text(b"-- TEST BEGIN\na\n"), (["-- TEST BEGIN", "a"], False))
        self.assertEqual(self.text(b"[ee] halted: no\n"), ([], False))

    def test_verdicts(self):
        self.assertEqual(autotests.judge(["a", "b"], ["a", "b"], True), ("PASS", "2 lines"))
        status, note = autotests.judge(["a", "b", "c"], ["a", "x", "c", "d"], True)
        self.assertEqual(status, "DIFF")
        self.assertIn("2 of 3 lines; line 2: `b` came out `x`", note)
        self.assertEqual(autotests.judge(["a"], [], False)[0], "HANG")

    def test_names(self):
        tests = {"cpu-ee-alu": "", "dma-spr-chain": "", "dma-vif-basic": ""}
        self.assertEqual(autotests.chosen(tests, ["dma-*"]), ["dma-spr-chain", "dma-vif-basic"])
        self.assertEqual(autotests.chosen(tests, ["cpu/ee"]), ["cpu-ee-alu"])
        self.assertEqual(autotests.chosen(tests, []), list(tests))


if __name__ == "__main__":
    unittest.main()
