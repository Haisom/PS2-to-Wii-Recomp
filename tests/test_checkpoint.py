"""No game, emulator, guest binary or real checkpoint is used here."""
import hashlib
from pathlib import Path
import tempfile
import unittest

from tools import checkpoint


def report():
    return dict(
        render_samples=[
            dict(copy=c, elapsed_ms=ms, picture_frame=c + 2)
            for c, ms in [(16, 100), (32, 900), (48, 1200), (64, 1700)]],
        followup_pictures=[dict(copy=15, sha256="a" * 64), dict(copy=57, sha256="b" * 64)],
        button_pulses=[
            dict(copy=scan, guest_vblanks=tick, requested_mask=mask, connected=True, pad_mask=pad)
            for scan, tick, mask, pad in [(36, 40, 8, 32), (39, 44, 0, 0)]],
        pad_polls=[dict(guest_vblanks=t, pad_mask=pad) for t, pad in [(1, 0), (40, 32), (44, 0)]])


LOG = (b"0:00 N[OSREPORT]: WII_PROGRESS display=32 target=64 ms=900\r\r\n"
       b"0:01 N[OSREPORT_HLE]: WII_PROGRESS display=48 target=64 ms=1200\n"
       b"0:02 N[OSREPORT]: WII_PROGRESS display=64 target=64 ms=1700\n")


class CheckpointTests(unittest.TestCase):
    def test_verify_all_files_and_reject_corruption(self):
        with tempfile.TemporaryDirectory() as d:
            paths = {name: Path(d) / name for name in ("state", "card", "build", "profile")}
            expected = {}
            for name, path in paths.items():
                payload = name.encode() + bytes(1 << 20)
                path.write_bytes(payload)
                expected[name] = hashlib.sha256(payload).hexdigest()
            checkpoint.verify_files(expected, paths)
            for name, path in paths.items():
                with self.subTest(file=name):
                    with path.open("r+b") as f:
                        f.seek(-1, 2)
                        f.write(b"!")
                        f.flush()
                    with self.assertRaisesRegex(ValueError, name):
                        checkpoint.verify_files(expected, paths)
                    path.write_bytes(name.encode() + bytes(1 << 20))

    def test_missing_extra_or_invalid_identity(self):
        for expected, paths in [({}, {}), ({"card": ""}, {}), ({}, {"card": "missing"}),
                                ({"state": "bad"}, {"state": "missing"})]:
            with self.assertRaises(ValueError):
                checkpoint.verify_files(expected, paths)

    def test_restart_gaps_clock_or_target(self):
        lines = LOG.splitlines(keepends=True)
        for bad in [b"Opening /dev/sdio/slot0\n" + LOG, LOG + lines[0], b"", LOG[len(lines[0]):],
                    LOG[:-len(lines[-1])], LOG.replace(b"48", b"32"), LOG.replace(b"=64", b"=80"),
                    LOG.replace(b"1200", b"900"), LOG.replace(b"1700", b"4294967296"),
                    LOG.replace(b"ms=900", b"missing"), LOG.replace(b"32 ", b"16 ")]:
            with self.subTest(log=bad), self.assertRaises(ValueError):
                checkpoint.progress(bad, 16, 64)
        for start, end in [(0, 64), (15, 64), (16, 63), (64, 64), (64, 16), (16, 1000000)]:
            with self.assertRaises(ValueError):
                checkpoint.progress(LOG, start, end)

    def compare(self, new, pictures=(57,), pulses=None):
        return checkpoint.replay_window(report(), new, checkpoint.progress(LOG, 16, 64) if pulses is None else pulses,
                                        script=[(40, 8, 32), (44, 0, 0)], pictures=pictures)

    def test_exclude_boundary_and_report_scan_drift(self):
        new = report()
        new["button_pulses"][0]["copy"] -= 1
        new["render_samples"][-1]["elapsed_ms"] += 200
        result = self.compare(new, pulses=checkpoint.progress(LOG.replace(b"1700", b"1900"), 16, 64))
        self.assertEqual(result["timed_copies"], 32)
        self.assertEqual(result["scan_offsets"], [-1, 0])
        self.assertEqual(result["cold"]["display_copies_per_second"], 40)
        self.assertEqual(result["elapsed_delta_ms"], 200)
        self.assertEqual(result["restored"]["worst_16_ms"], 700)

    def test_no_post_checkpoint_evidence(self):
        for pictures in [(), (15,), (57, 57), (57, 65)]:
            with self.assertRaises(ValueError):
                self.compare(report(), pictures)
        for pulses in [[], [(64, 1700)], [(32, 900), (64, 1700)]]:
            with self.assertRaises(ValueError):
                self.compare(report(), pulses=pulses)
        for key in report():
            trial = report()
            trial[key].pop()
            with self.subTest(field=key), self.assertRaises(ValueError):
                self.compare(trial)

    def test_changed_image_input_or_timing(self):
        for key, index, field, value in [
            ("button_pulses", 0, "requested_mask", 4), ("button_pulses", 0, "copy", 13),
            ("button_pulses", 1, "connected", False), ("pad_polls", -1, "guest_vblanks", 45),
            ("pad_polls", -1, "pad_mask", 32), ("followup_pictures", -1, "sha256", "a" * 64),
            ("render_samples", -1, "picture_frame", 67), ("render_samples", -1, "elapsed_ms", 1701)]:
            trial = report()
            trial[key][index][field] = value
            with self.subTest(field=field), self.assertRaises(ValueError):
                self.compare(trial)


if __name__ == "__main__":
    unittest.main()
