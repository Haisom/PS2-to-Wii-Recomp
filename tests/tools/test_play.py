"""wii/tools/play.py's moves: what a stretch's buttons become for ps2check."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "wii" / "tools"))
import play  # noqa: E402


class Moves(unittest.TestCase):
    def test_buttons_sticks_and_repeats_from_the_stretchs_start(self):
        self.assertEqual(play.parse_moves("0:start 20:cross+up:3", 100), ["--press", "100:start:8", "--press", "120:cross+up:3"])
        self.assertEqual(play.parse_moves("5:square:2@10*3", 0), ["--press", "5:square:2", "--press", "15:square:2", "--press", "25:square:2"])
        self.assertEqual(play.parse_moves("0:lup+cross:4", 0), ["--press", "0:cross:4", "--axis", "0:ly:0:4"])
        self.assertEqual(play.parse_moves("0:rs90", 0), ["--axis", "0:rx:255:8", "--axis", "0:ry:127:8"])

    def test_files_and_comments(self):
        with tempfile.TemporaryDirectory() as folder:
            moves = Path(folder) / "menu"
            moves.write_text("0:start  # the title\n30:cross\n")
            self.assertEqual(play.read_moves(f"@{moves} 60:down # more"), ["0:start", "30:cross", "60:down"])

    def test_a_bad_move_is_refused(self):
        with self.assertRaises(SystemExit):
            play.parse_moves("start", 0)


if __name__ == "__main__":
    unittest.main()
