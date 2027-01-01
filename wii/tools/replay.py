#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Plays recorded scenes of a game on a Wii with nobody at it, and says how fast each ran and what changed.

  replay.py run <suite> --wii 192.168.1.50 --title tekken5 [--only "fight story"] [--baseline <folder of a run before>]
  replay.py run <suite> --dolphin --sd <card folder> --title tekken5           the same in Dolphin
  replay.py record <suite> <scene> --wii 192.168.1.50 --title tekken5 --state fight3900.state     play it yourself once
  replay.py report <folder> [--baseline <folder>]                                  a run's report again

A scene is a save state, the pad's state frame by frame from there and a fixed clock, so the game goes the same way each time.
The Wii waits in the receiver (wii/README.md, "Runs on a Wii"), which comes back after every run, a crash too. The program, the
states and the pads' files go to its card over the network, each once. Only the disc has to be on the card already
(sd:/ps2/<title>/).

A suite is a text file, a scene a line, `#` begins a comment, paths are relative to it:

  <name> --state <file> [--frames 600] [--pads <file> | --moves "60:square 200:lright:40"] [--from <the state's frame>]
         [--mark <frame>:<label>]... [--shot <frame>]... [--settle 60] [--group <name>] [-- <more options of the runner>]

Frames count from the scene's start. --moves are play.py's. --pads is what `record` brings back, or a file by hand
(wii/host/pad_script.hpp). The state's frame is the number in its name (fight3900.state) if --from does not say it. Marks cut
a scene into phases that are reported apart; the first --settle frames are in none of them. Options every scene gets stand in
a line that begins with `*`: `* --sound`.

Results are in --out (build/replay/<date>-<suite>/): <scene>/log.txt, its pictures and frames.txt, report.txt and report.json.
--times N plays each scene N times and reports the middle one. With --baseline every phase's mean is held against that run's,
and every picture against its. The exit status: 0, all well; 1, a scene did not end as it should; 3, one is slower than
--slower percent (3) or a picture differs in more than --differs percent (1) of its pixels. Keep states, pads and results out
of Git: they are the game's. The idea and the report are xi-on-anything's tools/replay.
"""
import argparse
import json
import os
import re
import shlex
import struct
import subprocess
import sys
import time
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parent))
import play  # noqa: E402
import wii_net_run as net  # noqa: E402

CLOCK = "1104537600"  # (the PS2's clock in every run, as explore.py's)
SLOW_MS = 1000 / 30


class Bad(Exception):
    """What is wrong with a suite or a run, for its reader."""


# ---- suites --------------------------------------------------------------------------------------------------------------
def scene_parser():
    ap = argparse.ArgumentParser(prog="<scene>", add_help=False)
    ap.add_argument("--state")
    ap.add_argument("--from", dest="start", type=int)
    ap.add_argument("--frames", type=int, default=600)
    ap.add_argument("--pads")
    ap.add_argument("--moves", default="")
    ap.add_argument("--mark", action="append", default=[])
    ap.add_argument("--shot", type=int, action="append", default=[])
    ap.add_argument("--settle", type=int, default=60)
    ap.add_argument("--group", default="")
    return ap


def read_scene(words, folder):
    more = []
    if "--" in words:
        more = words[words.index("--") + 1:]
        words = words[:words.index("--")]
    name, *rest = words
    if not re.fullmatch(r"[A-Za-z0-9._-]+", name):
        raise Bad(f"a scene's name has only letters, digits, '.', '_' and '-': {name}")
    try:
        s = scene_parser().parse_args(rest)
    except SystemExit:
        raise Bad(f"the scene {name} is not understood") from None
    s.name, s.more = name, more
    if s.state:
        s.state = (folder / s.state).resolve()
        digits = re.search(r"(\d+)$", s.state.stem)
        if s.start is None:
            if not digits:
                raise Bad(f"{name}: --from <frame>: the state's name does not end in its frame")
            s.start = int(digits.group(1))
    s.start = s.start or 0
    if s.pads and s.moves:
        raise Bad(f"{name}: --pads or --moves, not both")
    s.pads = s.pads and (folder / s.pads).resolve()
    s.marks = []
    for mark in s.mark:
        at, _, label = mark.partition(":")
        if not at.isdigit() or not label or int(at) >= s.frames:
            raise Bad(f"{name}: --mark {mark}: not <frame>:<label> inside the scene")
        s.marks.append((int(at), label))
    s.marks.sort()
    if any(f >= s.frames for f in s.shot) or s.settle >= s.frames:
        raise Bad(f"{name}: a --shot or --settle behind its {s.frames} frames")
    return s


def read_suite(path, only=""):
    """(the scenes asked for, by name or group; what every scene's runner gets)."""
    scenes, common = [], []
    for line in Path(path).read_text().splitlines():
        words = shlex.split(line, comments=True)
        if not words:
            continue
        if words[0] == "*":
            common += words[1:]
        else:
            scenes.append(read_scene(words, Path(path).resolve().parent))
    names = [s.name for s in scenes]
    if len(set(names)) != len(names):
        raise Bad("two scenes have one name")
    wanted = only.split()
    for w in wanted:
        if not any(w in (s.name, s.group) for s in scenes):
            raise Bad(f"no scene and no group {w}")
    return [s for s in scenes if not wanted or s.name in wanted or s.group in wanted], common


def pads_of_moves(moves, start, frames):
    """play.py's moves as a pad script (wii/host/pad_script.hpp) for the frames from `start` on."""
    names = ("select", "l3", "r3", "start", "up", "right", "down", "left", "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square")
    axes = {"rx": 0, "ry": 1, "lx": 2, "ly": 3}
    args = play.parse_moves(" ".join(play.read_moves(moves)), start)
    held, tilted = [], []
    for option, value in zip(args[::2], args[1::2]):
        at, what, *rest = value.split(":")
        if option == "--press":
            mask = 0
            for button in what.split("+"):
                if button not in names:
                    raise Bad(f"no button {button}")
                mask |= 1 << names.index(button)
            held.append((int(at), int(at) + int(rest[0]), mask))
        else:
            tilted.append((int(at), int(at) + int(rest[1]), axes[what], int(rest[0])))
    end = start + frames
    edges = sorted({start, *(e for a, b, *_ in held + tilted for e in (a, b) if start < e < end)})
    lines = ["pads 1"]
    for at in edges:
        buttons, stick = 0, [128] * 4
        for a, b, mask in held:
            if a <= at < b:
                buttons |= mask
        for a, b, axis, value in tilted:
            if a <= at < b:
                stick[axis] = value
        lines.append(f"{at} {buttons:04x} " + " ".join(map(str, stick)))
    return "\n".join(lines + [f"{end} end"]) + "\n"


# ---- what a run took -----------------------------------------------------------------------------------------------------
def read_frames(path):
    """frames.txt: microseconds a vblank."""
    lines = Path(path).read_text().split("\n")
    if not lines[0].startswith("frames 1 "):
        raise Bad(f"{path} is no list of frame times")
    return [int(x) for x in lines[1:] if x]


def percentile(ordered, q):
    return ordered[min(len(ordered) - 1, int(q * len(ordered)))]


def measure(times, label, lo, hi):
    ms = [t / 1000 for t in times[lo:hi]]
    p = {"phase": label, "from": lo, "to": hi, "frames": len(ms)}
    if ms:
        s, mean = sorted(ms), sum(ms) / len(ms)
        p.update(fps=1000 / mean, mean_ms=mean, p50_ms=percentile(s, 0.5), p95_ms=percentile(s, 0.95), p99_ms=percentile(s, 0.99),
                 max_ms=s[-1], slow=sum(v > SLOW_MS + 0.1 for v in ms))
    return p


def phases_of(times, frames, settle, marks):
    """A scene's phases, from each mark to the next, and "all" of it but its first frames."""
    found = [measure(times, label, max(at, settle), marks[i + 1][0] if i + 1 < len(marks) else frames) for i, (at, label) in enumerate(marks)]
    return [p for p in found if p["to"] > p["from"]] + [measure(times, "all", settle, frames)]


def middle(plays):
    """Of several plays the one whose mean is in the middle."""
    good = sorted((p for p in plays if p["status"] == "ok" and p["phases"]), key=lambda p: p["phases"][-1].get("mean_ms", 0))
    return good[len(good) // 2] if good else plays[-1]


def table(report):
    lines = [f'{"scene":<20} {"phase":<12} {"frames":>11} {"a second":>8} {"mean ms":>8} {"p50":>7} {"p95":>7} {"p99":>7} {"max":>8} {">33ms":>5}  ']
    for s in report["scenes"]:
        if s["status"] != "ok":
            lines.append(f'{s["name"][:20]:<20} {s["status"].upper()}: {s["reason"]}')
        for p in s["phases"]:
            stats = f'{p["fps"]:8.2f} {p["mean_ms"]:8.2f} {p["p50_ms"]:7.2f} {p["p95_ms"]:7.2f} {p["p99_ms"]:7.2f} {p["max_ms"]:8.2f} {p["slow"]:5d}' if p["frames"] else " no frames"
            against = f'  {p["change"]:+.1f}%' if "change" in p else ""
            lines.append(f'{s["name"][:20]:<20} {p["phase"][:12]:<12} {p["from"]:5d}-{p["to"]:<5d} {stats}{against}{"  SLOWER" if p.get("slower") else ""}')
        for shot in s.get("shots_changed", []):
            lines.append(f'{"":<20} {shot["name"]}: {100 * shot["share"]:.1f}% of it differs from the baseline\'s')
    return "\n".join(lines)


def read_bmp(path):
    b = Path(path).read_bytes()
    offset, = struct.unpack_from("<I", b, 10)
    w, h = struct.unpack_from("<ii", b, 18)
    return w, h, b[offset:]


def pictures_apart(one, other):
    """The share of the pixels that two 24-bit BMPs show clearly differently (more than 32 of 255); 1 for two sizes."""
    (w, h, x), (w2, h2, y) = read_bmp(one), read_bmp(other)
    if (w, h) != (w2, h2):
        return 1.0
    if x == y:
        return 0.0
    pitch, off = (w * 3 + 3) & ~3, 0
    for row in range(abs(h)):
        a, b = x[row * pitch:row * pitch + w * 3], y[row * pitch:row * pitch + w * 3]
        if a != b:
            off += sum(any(abs(p - q) > 32 for p, q in zip(a[i:i + 3], b[i:i + 3])) for i in range(0, w * 3, 3))
    return off / (w * abs(h))


def hold_against(report, folder, baseline, slower, differs):
    """Each phase's mean and each picture against an earlier run's: into the report. Whether all is as it was."""
    before = {s["name"]: s for s in json.loads((baseline / "report.json").read_text())["scenes"]}
    same = True
    for s in report["scenes"]:
        old = before.get(s["name"])
        if not old or old["status"] != "ok" or s["status"] != "ok":
            continue
        means = {p["phase"]: p["mean_ms"] for p in old["phases"] if p["frames"]}
        for p in s["phases"]:
            if p["frames"] and p["phase"] in means:
                p["change"] = 100 * (p["mean_ms"] / means[p["phase"]] - 1)
                p["slower"] = p["change"] > slower
                same = same and not p["slower"]
        s["shots_changed"] = []
        for shot in s["shots"]:
            was = baseline / old["folder"] / shot
            if was.exists() and (folder / s["folder"] / shot).exists():
                share = pictures_apart(folder / s["folder"] / shot, was)
                if 100 * share > differs:
                    s["shots_changed"].append({"name": shot, "share": share})
                    same = False
    return same


# ---- running -------------------------------------------------------------------------------------------------------------
def card_plan(a, s, folder):
    """A scene's files for the card ((name below sd:/ps2, path) ...) and the runner's options."""
    files, options = [], ["--no-launcher", "--clock", CLOCK, "--run", str(s.frames), "--report-every", "60", "--frame-times"]

    def put(path):
        files.append((f"{a.title}/replay/{path.name}", path))
        return f"replay/{path.name}"
    if s.state:
        options += ["--load-state", put(s.state)]
    pads = s.pads
    if s.moves:
        folder.mkdir(parents=True, exist_ok=True)
        pads = folder / f"{s.name}.pads"
        pads.write_text(pads_of_moves(s.moves, s.start, s.frames))
    if pads:
        options += ["--pads", put(pads)]
    for shot in sorted(s.shot):
        options += ["--shot", str(shot)]
    return files, options + a.common + s.more


def started_at(log):
    m = re.search(r"the state is loaded: frame (\d+)", log)
    return int(m.group(1)) if m else None


def on_wii(a, s, folder, log):
    """One play on the console. (status, reason)"""
    files, options = card_plan(a, s, folder)
    if net.wait_either(a.wii, (a.net.program_port, net.HBC_PORT), a.net.back_timeout) is None:
        raise Bad(f"nothing answers at {a.wii}: neither the receiver nor the Homebrew Channel")
    a.net.out = str(folder.parent)
    res = net.run_one(a.net, folder.name, options, log, files)
    for name in res["files"]:
        src = folder / "files" / net.safe_relative(name)
        if src.exists():
            src.replace(folder / src.name)
    for name in (folder / "files").glob("*"):
        name.replace(folder / name.name)
    return res["status"], res["reason"]


def in_dolphin(a, s, folder, log):
    """The same in Dolphin, from a card's folder."""
    files, options = card_plan(a, s, folder)
    folder.mkdir(parents=True, exist_ok=True)
    home = a.sd / "ps2" / a.title
    for name, path in files:
        there = a.sd / "ps2" / name
        there.parent.mkdir(parents=True, exist_ok=True)
        if not there.exists() or there.stat().st_size != path.stat().st_size or there.stat().st_mtime < path.stat().st_mtime:
            there.write_bytes(path.read_bytes())
    config = home / "config.txt"
    was = config.read_text() if config.exists() else None
    tool = Path(__file__).with_name("dolphin_run.py")
    try:  # (the card's own options first, as on a console, and left as they were)
        config.write_text((was or "") + "\n" + "\n".join(shlex.join(pair) for pair in lines_of(options)) + "\n")
        done = subprocess.run([sys.executable, str(tool), str(a.net.program), "--name", f"replay-{s.name}", "--sd", str(a.sd), "--sd-out", str(folder / "card"),
                               "--mmu", "--unthrottled", "--seconds", str(a.net.seconds or 300), "--until", "vblanks written", "--fail", net.DEFAULT_FAIL,
                               "--fail-grace", "5"], capture_output=True, text=True)
    finally:
        if was is None:
            config.unlink()
        else:
            config.write_text(was)
    (folder / "log.txt").write_text(done.stdout + done.stderr)
    for f in (folder / "card" / "ps2" / a.title).glob("*"):
        if f.is_file():
            f.replace(folder / f.name)
    log(f"{s.name}: Dolphin ended {done.returncode}")
    return ("ok", "") if done.returncode == 0 else ("failed", {1: "a failure line", 2: "it did not end"}.get(done.returncode, "Dolphin did not run"))


def lines_of(options):
    """A command line as config.txt has it: an option and its value a line."""
    out = []
    for word in options:
        if word.startswith("--") or not out:
            out.append([word])
        else:
            out[-1].append(word)
    return out


def play_scene(a, s, folder, log):
    where = folder.relative_to(a.out).as_posix()
    status, reason = (in_dolphin if a.dolphin else on_wii)(a, s, folder, log)
    result = {"name": s.name, "folder": where, "status": status, "reason": reason, "phases": [], "shots": sorted(f.name for f in folder.glob("shot-*.bmp"))}
    text = (folder / "log.txt").read_text(errors="replace") if (folder / "log.txt").exists() else ""
    at = started_at(text)
    if s.state and at is not None and at != s.start:
        result.update(status="failed", reason=f"the state is of frame {at}, not {s.start}: give --from {at}")
    elif status == "ok":
        try:
            times = read_frames(folder / "frames.txt")
            if len(times) < s.frames - 2:
                result.update(status="failed", reason=f"{len(times)} of {s.frames} frames were played")
            else:
                result["phases"] = phases_of(times, len(times), s.settle, s.marks)
        except (OSError, ValueError, Bad) as e:
            result.update(status="failed", reason=f"no frame times came back ({e})")
    return result


def finish(a, report):
    same = hold_against(report, a.out, a.baseline, a.slower, a.differs) if a.baseline else True
    text = table(report)
    (a.out / "report.txt").write_text(text + "\n")
    (a.out / "report.json").write_text(json.dumps(report, indent=1) + "\n")
    print(text)
    print(f"{a.out / 'report.txt'}")
    return 1 if any(s["status"] != "ok" for s in report["scenes"]) else 0 if same else 3


def run(a, log):
    scenes, a.common = read_suite(a.suite, a.only)
    for s in scenes:
        for path in (s.state, s.pads):
            if path and not path.exists():
                raise Bad(f"{s.name}: {path} is not there")
    report = {"suite": str(a.suite), "program": str(a.net.program), "where": "Dolphin" if a.dolphin else "a Wii", "scenes": []}
    for s in scenes:
        plays = [play_scene(a, s, a.out / (s.name if a.times == 1 else f"{s.name}-{k + 1}"), log) for k in range(a.times)]
        chosen = middle(plays)
        if any(p["status"] != "ok" for p in plays):  # (one that fails once is not well)
            chosen = next(p for p in plays if p["status"] != "ok")
        report["scenes"].append(chosen)
        log(f"{s.name}: {chosen['status']}" + (f", {chosen['phases'][-1]['fps']:.2f} a second" if chosen["phases"] else f" ({chosen['reason']})"))
    return finish(a, report)


def record(a, log):
    """A scene played by someone at the console: its pad comes back as <suite's folder>/<scene>.pads, its line goes into the suite."""
    words = [a.scene, *(["--state", os.path.relpath(a.state.resolve(), a.suite.resolve().parent)] if a.state else []), *(["--from", str(a.start)] if a.start else []),
             "--frames", str(a.frames)]
    s = read_scene(words, a.suite.resolve().parent)
    a.common = read_suite(a.suite)[1] if a.suite.exists() else []
    s.more = ["--record-pads", f"{s.name}.pads"]
    log(f"{s.name}: play it with the controller; HOME ends it, or {s.frames} frames do")
    folder = a.out / s.name
    status, reason = on_wii(a, s, folder, log)
    got = folder / f"{s.name}.pads"
    if status != "ok" or not got.exists():
        raise Bad(f"no recording came back ({reason or status})")
    rows = got.read_text().split("\n")
    end = next(int(r.split()[0]) for r in rows if r.endswith(" end"))
    frames = end - int(rows[1].split()[0])
    kept = a.suite.resolve().parent / f"{s.name}.pads"
    kept.write_bytes(got.read_bytes())
    words[words.index("--frames") + 1] = str(frames)
    with open(a.suite, "a") as f:
        f.write(shlex.join([*words, "--pads", kept.name]) + "\n")
    log(f"{s.name}: {frames} frames, {len(rows) - 3} changes of the pad: {kept}, and a line in {a.suite}")
    return 0


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="what", required=True)
    for what in ("run", "record", "report"):
        p = sub.add_parser(what)
        if what == "report":
            p.add_argument("out", type=Path)
        else:
            p.add_argument("suite", type=Path)
            p.add_argument("--title", default="title", help="the title's folder on the card, sd:/ps2/<title>")
            p.add_argument("--program", type=Path, default=Path(net.BUILD) / "ps2wii.dol", help="the runner's DOL (build/wii/ps2wii.dol)")
            p.add_argument("--loader", type=Path, help="the loader's DOL (ps2wii_loader.dol beside the program)")
            p.add_argument("--wii", help="the Wii's IP address")
            p.add_argument("--port", type=int, default=7777, help="the port the runs' logs and files come from (7777)")
            p.add_argument("--out", type=Path)
            p.add_argument("--seconds", type=float, default=900, help="the longest a scene may take (900)")
            p.add_argument("--echo", action="store_true", help="print the runs' logs as they come")
        if what == "record":
            p.add_argument("scene")
            p.add_argument("--state", type=Path)
            p.add_argument("--from", dest="start", type=int)
            p.add_argument("--frames", type=int, default=3600, help="the longest it goes (3600)")
        else:
            p.add_argument("--baseline", type=Path, help="the folder of a run before")
            p.add_argument("--slower", type=float, default=3, help="percent a phase may take longer than the baseline's (3)")
            p.add_argument("--differs", type=float, default=1, help="percent of a picture that may differ (1)")
        if what == "run":
            p.add_argument("--only", default="", help="scenes or groups, by name")
            p.add_argument("--times", type=int, default=1, help="how often each is played; the middle one counts")
            p.add_argument("--dolphin", action="store_true", help="in Dolphin, no Wii")
            p.add_argument("--sd", type=Path, help="with --dolphin: a folder that stands for the card, the disc in ps2/<title>/")
    a = ap.parse_args(argv)

    def log(text):
        print(time.strftime("%H:%M:%S ") + text, flush=True)
    try:
        if a.what == "report":
            return finish(a, json.loads((a.out / "report.json").read_text()))
        a.dolphin = getattr(a, "dolphin", False)
        if a.dolphin == bool(a.wii):
            raise Bad("--wii <its address>" + (", or --dolphin" if a.what == "run" else ""))
        if a.dolphin and not (a.sd and (a.sd / "ps2" / a.title).is_dir()):
            raise Bad(f"--sd <folder> with ps2/{a.title}/ and the disc in it")
        loader = a.loader or a.program.with_name("ps2wii_loader.dol")
        for path in (a.program, *(() if a.dolphin else (loader,))):
            if not path.exists():
                raise Bad(f"{path} is not there")
        a.out = (a.out or Path(net.REPO) / "build" / "replay" / f"{time.strftime('%Y%m%d-%H%M%S')}-{a.suite.stem}").resolve()
        a.out.mkdir(parents=True, exist_ok=True)
        a.net = SimpleNamespace(wii=a.wii, program=str(a.program), loader=str(loader),
                                port=a.port, program_port=7778, wiiload=os.environ.get("WIILOAD_BIN", "/opt/devkitpro/tools/bin/wiiload"), fail=net.DEFAULT_FAIL,
                                fail_grace=10.0, idle=60.0, seconds=a.seconds, connect_timeout=120.0, quit_wait=20.0, back_timeout=180.0, echo=a.echo, echo_pattern="")
        return run(a, log) if a.what == "run" else record(a, log)
    except Bad as why:
        print(f"replay.py: {why}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
