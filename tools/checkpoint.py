"""Offline checks for a fixed-clock Wii diagnostic resumed from a local checkpoint.

Callers must independently validate the native trace, image bytes and final
stop marker. A matching window alone cannot establish full equivalence.
"""
from hashlib import sha256
from pathlib import Path
import re


def verify_files(expected, paths):
    """Check a trusted map of SHA-256 digests against caller-selected paths.

    Never derive paths from a saved state. Stream large storage images. This
    detects accidental corruption, not malicious replacement of both files
    and their trusted reference.
    """
    if not expected or expected.keys() != paths.keys():
        raise ValueError("Missing or unexpected checkpoint files")
    for key, path in paths.items():
        wanted = expected[key]
        if not isinstance(wanted, str) or not re.fullmatch("[0-9a-f]{64}", wanted):
            raise ValueError("Invalid checkpoint digest")
        digest = sha256()
        with Path(path).open("rb") as stream:
            for block in iter(lambda: stream.read(1 << 20), b""):
                digest.update(block)
        if digest.hexdigest() != wanted:
            raise ValueError(f"Checkpoint mismatch for {key}")


def progress(log, saved, target):
    """Require a fresh log with every remaining 16-copy Wii progress pulse."""
    if (type(saved) is not int or type(target) is not int or not 0 < saved < target <= 999984
            or saved % 16 or target % 16):
        raise ValueError("Invalid checkpoint range")
    if b"Opening /dev/sdio/slot0" in log:
        raise ValueError("SD reopened during restore, possible cold boot")
    rows = []
    for line in log.splitlines():
        if b"WII_PROGRESS" not in line:
            continue
        match = re.search(rb"(?:^|\[OSREPORT(?:_HLE)?\]: )WII_PROGRESS display=([0-9]{1,6}) "
                          rb"target=([0-9]{1,6}) ms=([0-9]{1,10})$", line)
        if not match:
            raise ValueError("Malformed progress pulse")
        copy, end, ms = map(int, match.groups())
        if (end != target or copy != saved + 16 * (len(rows) + 1)
                or not (rows[-1][1] if rows else 0) < ms <= 0xffffffff):
            raise ValueError("Unexpected copy, target or clock")
        rows.append((copy, ms))
    if not rows or rows[-1][0] != target:
        raise ValueError("Missing final progress pulse")
    return rows


def replay_window(cold, replay, pulses, *, script, pictures):
    """Compare validated exports. Measure only full intervals after the first new pulse.

    script contains (guest tick, requested mask, observed pad mask) tuples.
    pictures contains copy numbers that must be captured after resuming.
    Return Wii-clock throughput, never host FPS or gameplay FPS.
    """
    if len(pulses) < 2:
        raise ValueError("Need at least two new progress pulses")
    copies = [copy for copy, _ in pulses]
    first, last = copies[0], copies[-1]
    if (first < 32 or first % 16 or last > 999984
            or copies != list(range(first, last + 1, 16))):
        raise ValueError("Invalid replay window")
    if not pictures or sorted(set(pictures)) != list(pictures) or not first <= pictures[0] <= pictures[-1] <= last:
        raise ValueError("Expected fresh pictures in the replay window")
    ticks = [tick for tick, _, _ in script]
    if not ticks or sorted(set(ticks)) != ticks:
        raise ValueError("Missing or unordered replay script")

    def evidence(report, restored):
        samples = [r for r in report["render_samples"] if r["copy"] >= first]
        if [r["copy"] for r in samples] != copies:
            raise ValueError("Incomplete display history")
        times = [r["elapsed_ms"] for r in samples]
        frames = [r["picture_frame"] for r in samples]
        intervals = [b - a for a, b in zip(times, times[1:])]
        if (min(intervals) <= 0 or frames != sorted(set(frames))
                or (restored and times != [ms for _, ms in pulses])):
            raise ValueError("Display history and live clock disagree")
        buttons = report["button_pulses"]
        actual = [(b["guest_vblanks"], b["requested_mask"], b["pad_mask"]) for b in buttons]
        scans = [b["copy"] for b in buttons]
        if (actual != list(script) or not all(b["connected"] is True for b in buttons)
                or scans != sorted(scans) or not first <= scans[0] <= scans[-1] <= last
                or not frames[0] < ticks[0] <= ticks[-1] <= frames[-1]):
            raise ValueError("Missing, early or changed controller input")
        polls = [(p["guest_vblanks"], p["pad_mask"]) for p in report["pad_polls"]
                 if frames[0] < p["guest_vblanks"] <= frames[-1]]
        if polls != [(tick, mask) for tick, _, mask in script]:
            raise ValueError("Guest did not observe the scripted input")
        images = [(r["copy"], r["sha256"]) for r in report["followup_pictures"] if r["copy"] >= first]
        if ([copy for copy, _ in images] != list(pictures)
                or not all(re.fullmatch("[0-9a-f]{64}", sha) for _, sha in images)):
            raise ValueError("Incomplete post-restore images")
        return frames, images, scans, dict(elapsed_ms=sum(intervals), worst_16_ms=max(intervals),
                                           display_copies_per_second=1000 * (last - first) / sum(intervals))

    old_frames, old_images, old_scans, before = evidence(cold, False)
    new_frames, new_images, new_scans, after = evidence(replay, True)
    if old_frames != new_frames or old_images != new_images:
        raise ValueError("Changed picture frames or pixels")
    return dict(first_copy=first, last_copy=last, timed_copies=last - first, pictures=len(pictures),
                transitions=len(script), scan_offsets=[b - a for a, b in zip(old_scans, new_scans)],
                cold=before, restored=after, elapsed_delta_ms=after["elapsed_ms"] - before["elapsed_ms"])
