#!/usr/bin/env python3
"""play.py - play a game in ps2check in short stretches: some frames with scripted buttons, look at the pictures, go on.

    play.py <ps2check> --disc <game.iso> --work <folder> --frames 600 --moves "300:start 600:cross"      # from the power-on
    play.py <ps2check> --disc <game.iso> --work <folder> --from <folder>/f000600.state --frames 900 --moves "0:lup:200 250:square:3@12*20"

Every stretch ends with a save state named after its last frame (give the next one --from it) and some small pictures, also as
one sheet. The states are what --load-state takes, and a run with PS2_VU_RECORD set keeps the vector programs it meets: this is
how to reach a part of the game that needs translating. Buttons are written from the stretch's start, so the same moves work from
any state. A move is
    WHEN:BUTTONS[:LENGTH][@PERIOD*COUNT]
WHEN and LENGTH are frames (8 if not said; a menu missed presses of 6). BUTTONS are joined with +: cross, circle, square,
triangle, start, select, up, down, left, right, l1, l2, r1, r2, l3, r3, and the sticks: lup, ldown, lleft, lright (full tilt), or
ls<degrees> and rs<degrees> (0 up, 90 right). `@12*20` is the move 20 times, 12 frames apart. Spaces or new lines between moves,
`#` begins a comment, @<file> stands for the moves in a file. Every stretch is noted in <folder>/log.txt.

The pictures need Pillow. They and the states are the game's: keep the folder outside Git. From ps2-native-recomp.
"""
import argparse
import math
import re
import subprocess
import sys
import time
from pathlib import Path

MOVE = re.compile(r"^(\d+):([a-z0-9+]+)(?::(\d+))?(?:@(\d+)\*(\d+))?$")
# what is worth a line in the summary; everything else stays in the full log next to the pictures
INTERESTING = re.compile(r"unhandled|missing|halted|cannot|error|fault|warn|\[mc\]|\[disc\]|\[state\]|\[ee\] stopped|\[gpu\]|unknown|unsupported", re.I)


def stick_axes(name):
    """The left stick of one button name as {axis: value} (0x80 is the rest position), or None for an ordinary button.
    lup, ldown, lleft, lright are full tilt; ls<degrees> tilts the stick fully towards that angle, 0 up, 90 right, 180 down,
    270 left (ls45 is the same as lup+lright)."""
    digital = {"lup": ("ly", 0x00), "ldown": ("ly", 0xFF), "lleft": ("lx", 0x00), "lright": ("lx", 0xFF)}
    if name in digital:
        axis, value = digital[name]
        return {axis: value}
    m = re.fullmatch(r"([lr])s(\d{1,3})", name)  # ls = left stick, rs = right stick (dodging in God of War II)
    if not m:
        return None
    x, y = math.sin(math.radians(int(m.group(2)))), -math.cos(math.radians(int(m.group(2))))
    scale = 1 / max(abs(x), abs(y))  # the stick's corners, like the digital diagonal
    side = m.group(1)
    return {side + "x": max(0, min(255, round(127.5 + 127.5 * x * scale))), side + "y": max(0, min(255, round(127.5 + 127.5 * y * scale)))}


def parse_moves(text, start):
    """The moves as the arguments for ps2check: ["--press", "F:buttons:len", "--axis", "F:lx:value:len", ...]."""
    args = []
    for line in text.splitlines():
        for token in line.split("#")[0].split():
            m = MOVE.match(token)
            if not m:
                sys.exit(f"bad move '{token}' (expected WHEN:BUTTONS[:LENGTH][@PERIOD*COUNT])")
            when, buttons, length, period, count = m.groups()
            keys, axes = [], {}
            for name in buttons.split("+"):
                tilt = stick_axes(name)
                if tilt is None:
                    keys.append(name)
                else:
                    axes.update(tilt)
            for i in range(int(count) if count else 1):
                at = start + int(when) + i * int(period or 0)
                if keys:
                    args += ["--press", f"{at}:{'+'.join(keys)}:{length or 8}"]
                for axis, value in axes.items():
                    args += ["--axis", f"{at}:{axis}:{value}:{length or 8}"]
    return args


def read_moves(text):
    """The moves as a list of tokens: comments dropped, @file replaced by what the file holds."""
    tokens = []
    for line in text.splitlines():
        for token in line.split("#")[0].split():
            tokens += read_moves(Path(token[1:]).read_text()) if token.startswith("@") else [token]
    return tokens


def contact_sheet(pngs, sheet, columns):
    from PIL import Image, ImageDraw
    tiles = [Image.open(p) for p in pngs]
    w, h = tiles[0].size
    rows = -(-len(tiles) // columns)
    image = Image.new("RGB", (w * columns, h * rows))
    for i, tile in enumerate(tiles):
        image.paste(tile.convert("RGB"), (i % columns * w, i // columns * h))
        ImageDraw.Draw(image).text((i % columns * w + 4, i // columns * h + 4), pngs[i].stem.split("_")[-1], fill=(255, 255, 0))
    image.save(sheet)


def to_png(ppm, png, width):
    from PIL import Image  # pip install pillow
    image = Image.open(ppm)
    if image.width > width:
        image = image.resize((width, round(image.height * width / image.width)), Image.LANCZOS)
    image.save(png)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter, epilog="More options for ps2check go after --.")
    ap.add_argument("runner", type=Path)
    ap.add_argument("--disc", type=Path, required=True)
    ap.add_argument("--work", type=Path, required=True)
    ap.add_argument("--from", dest="source", type=Path, help="the state to go on from (default: the power-on)")
    ap.add_argument("--frames", type=int, required=True, help="the stretch's length")
    ap.add_argument("--moves", default="")
    ap.add_argument("--shots", type=int, default=6, help="pictures, spread over the stretch (6)")
    ap.add_argument("--width", type=int, default=320, help="a picture's width (320)")
    ap.add_argument("--cols", type=int, default=3, help="pictures in a row of the sheet (3)")
    ap.add_argument("--memcard", type=Path, help="the memory card's file (<work>/card.ps2)")
    ap.add_argument("--note", default="", help="a line for the log")
    ap.add_argument("extra", nargs="*")
    a = ap.parse_args()
    work = a.work.resolve()
    pictures = work / "ppm"
    pictures.mkdir(parents=True, exist_ok=True)
    for old in pictures.glob("*.ppm"):
        old.unlink()
    start = 0
    if a.source:
        m = re.search(r"f(\d+)", a.source.stem)
        if not m:
            sys.exit("the state's name must hold f<frame>, as the ones written here do")
        start = int(m.group(1))
    every = max(1, a.frames // max(1, a.shots))
    end = -(-(start + a.frames) // every) * every  # the last picture is of the last frame
    save = work / f"f{end:06d}.state"
    save.unlink(missing_ok=True)
    moves = " ".join(read_moves(a.moves))
    cmd = [a.runner, "--disc", a.disc, "--memcard", a.memcard or work / "card.ps2", "--frames", end + 1, "--frames-dir", pictures,
           "--frame-every", every, "--save-state", f"{end}:{save}"]
    if a.source:
        cmd += ["--load-state", a.source]
    cmd += parse_moves(moves, start) + a.extra
    log = work / "last-run.log"
    t0 = time.time()
    with open(log, "wb") as out:
        code = subprocess.run([str(c) for c in cmd], stdout=out, stderr=subprocess.STDOUT).returncode
    seconds = time.time() - t0
    seen, summary = set(), []
    for line in log.read_text(errors="replace").splitlines():
        key = re.sub(r"\d+", "#", line)  # the same complaint over and over is shown once
        if INTERESTING.search(line) and key not in seen:
            seen.add(key)
            summary.append(line)
    print("\n".join(summary[:40]))
    if len(summary) > 40:
        print(f"... {len(summary) - 40} more different lines in {log}")
    shots = []
    for ppm in sorted(pictures.glob("frame_*.ppm")):
        png = work / f"{ppm.stem[len('frame_'):]}.png"
        to_png(ppm, png, a.width)
        ppm.unlink()
        shots.append(png)
    verdict = "ok" if code == 0 and save.exists() else f"EXIT {code}, state {'written' if save.exists() else 'NOT written'}"
    print(f"frames {start} -> {end} in {seconds:.0f} s: {verdict}\nstate: {save}")
    if shots:
        contact_sheet(shots, work / "sheet.png", a.cols)
        print(f"pictures, their frames on them: {work / 'sheet.png'}")
    with open(work / "log.txt", "a", encoding="utf-8") as f:
        f.write(f"{time.strftime('%Y-%m-%d %H:%M')} frames {start}->{end} {verdict} from={a.source.name if a.source else 'power-on'} moves=[{moves[:200]}] {a.note}\n")
    return 0 if verdict == "ok" else 1


if __name__ == "__main__":
    sys.exit(main())
