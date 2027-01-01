#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Runs a title on a real Wii over Wi-Fi: no SD card moved, no button pressed.

The Wii sits in the Homebrew Channel. For each run this sends the loader (wii/loader, its boot.dol) with
wiiload (WIILOAD=tcp:<wii>) and the run's options as its arguments, pushes the program to the loader over
the network (the loader's --program=net:<port>: "PROGRAM <size>\\n", the bytes, "OK\\n" back), takes the
program's log and the files it writes over one more TCP connection (the runner's --net listen:<port>,
WiiLibs' wl/platform/net_stream.h), saves them under an output folder, ends the run on its END, a failure
line or a silence (QUIT: the program leaves), and waits for the console to answer again before the next run.
The loader is also sent its own DOL and the run's arguments (push_extras): it keeps a way back to itself, so the
program's exit, a crash or the watchdog starts it again, waiting on its port, and the next run goes straight to it,
with no wiiload and no Homebrew Channel, whose network start can fail for good (wii/README.md). Every connection is
made from this side, so WSL2's NAT is no obstacle.
The disc stays on the card (sd:/ps2/<title>/). --file <local>[:<name>] brings smaller files there before the run, a save state
or a list of patches, as sd:/ps2/<name>: what the card has already (by its checksum) is not sent again.

With the receiver on the card (wii/receiver, xi-on-anything's) the same goes on for as many runs as wanted: it takes the
loader where the Homebrew Channel would, on the same port, and every run's end, a crash too, comes back to it. --wait-receiver
only waits until it is there. tools/replay.py plays whole suites this way.

  wii/tools/wii_net_run.py --wii 192.168.1.50 --name fight -- --run 6300 --census --press 400:start ...
  wii/tools/wii_net_run.py --wii 192.168.1.50 --runs card.txt --title tekken5 --out ~/wii-runs

A runs file has one run a line: `name option option ...` (shell quoting, `#` starts a comment), the
options the runner's (wii/host/main_wii.cpp: --run, --shot, --profile, --press, ...). This tool adds
--program=net:<port>, --net listen:<port> and --name <name>.

Output, per run, in <out>/<name>/: log.txt (every line of the program's log), files/<name> (what the run
wrote in the title's folder: profile-<N>.txt, shot-<N>.bmp, ...), result.json (status, reason, seconds).
The exit status is 0 when every run ended "ok". (After WiiLibs' tools/wii_net_run.py.)
"""
import argparse
import json
import os
import re
import shlex
import socket
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
BUILD = os.path.join(REPO, "build", "wii")  # --title <name>: ps2wii_<name>.dol and ps2wii_loader_<name>.dol there
DEFAULT_FAIL = r"terminate:|\[E\]\[exit\]|GUEST CRASH|\*\*\* CRASH"
HBC_PORT = 4299  # the Homebrew Channel's wiiload port


class Stream:
    """The protocol of net_stream.h on a connected socket: log lines, FILE records, END."""

    def __init__(self):
        self.buf = bytearray()
        self.need = 0
        self.file = None
        self.file_name = None

    def feed(self, data, on_line, on_file, on_end, on_hello):
        self.buf += data
        while True:
            if self.file is not None:
                take = min(self.need, len(self.buf))
                if take:
                    self.file.write(self.buf[:take])
                    del self.buf[:take]
                    self.need -= take
                if self.need:
                    return
                self.file.close()
                on_file(self.file_name)
                self.file = None
                continue
            nl = self.buf.find(b"\n")
            if nl < 0:
                if len(self.buf) > 4096:
                    on_line(self.buf.decode("utf-8", "replace"))
                    self.buf.clear()
                return
            line = bytes(self.buf[:nl]).decode("utf-8", "replace").rstrip("\r")
            del self.buf[: nl + 1]
            if line.startswith("FILE "):
                parts = line.split(" ")
                if len(parts) == 3 and parts[2].isdigit():
                    self.file_name, self.need = parts[1], int(parts[2])
                    self.file = on_file(None, self.file_name)
                    continue
            if line.startswith("HELLO WLNET1"):
                on_hello(line)
            elif line == "END":
                on_end()
            else:
                on_line(line)


def gx565_to_bmp(src, dst, w, h):
    """A console picture as GX's RGB565 tiles (4x4 pixels, 32 bytes, big-endian; the runner's --shot on a network
    run) into a 24-bit BMP."""
    data = open(src, "rb").read()
    if w % 4 or h % 4 or len(data) < w * h * 2:
        raise ValueError("%d bytes for %dx%d" % (len(data), w, h))
    pitch = (w * 3 + 3) & ~3
    out = bytearray(b"BM" + struct.pack("<IHHI", 54 + pitch * h, 0, 0, 54) + struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, pitch * h, 0, 0, 0, 0))
    tiles_across = w // 4
    for y in range(h - 1, -1, -1):
        row = bytearray(pitch)
        base = (y // 4) * tiles_across * 32 + (y % 4) * 8
        for x in range(w):
            at = base + (x // 4) * 32 + (x % 4) * 2
            v = data[at] << 8 | data[at + 1]
            r, g, b = v >> 11 & 31, v >> 5 & 63, v & 31
            row[x * 3:x * 3 + 3] = bytes((b << 3 | b >> 2, g << 2 | g >> 4, r << 3 | r >> 2))
        out += row
    with open(dst, "wb") as f:
        f.write(out)


def yuyv_to_bmp(src, dst, w, h):
    """A console picture as its XFB's 4:2:2 YCbCr (Y0 Cb Y1 Cr each two pixels; the runner's --shot on a network
    run) into a 24-bit BMP, by BT.601's inverse as WiiLibs' wl_xfb_decode_line."""
    data = open(src, "rb").read()
    if w % 2 or len(data) < w * h * 2:
        raise ValueError("%d bytes for %dx%d" % (len(data), w, h))
    pitch = (w * 3 + 3) & ~3
    out = bytearray(b"BM" + struct.pack("<IHHI", 54 + pitch * h, 0, 0, 54) + struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, pitch * h, 0, 0, 0, 0))
    clamp = lambda v: 0 if v < 0 else 255 if v > 255 else v
    for y in range(h - 1, -1, -1):
        row = bytearray(pitch)
        line = data[y * w * 2:(y + 1) * w * 2]
        for x in range(w):
            q = (x & ~1) * 2
            c, d, e = 298 * (line[q + (x & 1) * 2] - 16), line[q + 1] - 128, line[q + 3] - 128
            row[x * 3:x * 3 + 3] = bytes((clamp((c + 516 * d + 128) >> 8), clamp((c - 100 * d - 208 * e + 128) >> 8), clamp((c + 409 * e + 128) >> 8)))
        out += row
    with open(dst, "wb") as f:
        f.write(out)


def safe_relative(name):
    parts = [p for p in name.replace("\\", "/").split("/") if p not in ("", ".", "..")]
    return os.path.join(*parts) if parts else "unnamed"


def port_open(host, port, timeout=3):
    """True when something takes a connection on host:port now (closed again at once)."""
    try:
        socket.create_connection((host, port), timeout=timeout).close()
        return True
    except OSError:
        return False


def wait_either(host, ports, seconds):
    """The first of `ports` that answers within `seconds` (polled in turn), or None."""
    end = time.time() + seconds
    while time.time() < end:
        for port in ports:
            if port_open(host, port, 2):
                return port
        time.sleep(1)
    return None


def wait_port(host, port, seconds):
    """True once something answers on host:port."""
    end = time.time() + seconds
    while time.time() < end:
        try:
            socket.create_connection((host, port), timeout=2).close()
            return True
        except OSError:
            time.sleep(1)
    return False


def wait_receiver(host, seconds):
    """How many programs the receiver on the card (wii/receiver) has started, once it waits there and is paired with this PC, or None."""
    end = time.time() + seconds
    while True:
        try:
            with socket.create_connection((host, HBC_PORT), timeout=3) as sock:
                sock.sendall(b"XI-RECEIVER-INFO")
                line = bytearray()
                while len(line) < 64 and not line.endswith(b"\n"):
                    part = sock.recv(64 - len(line))
                    if not part:
                        break
                    line += part
            m = re.fullmatch(rb"XI-READY (\d+) 1\n", bytes(line))
            if m:
                return int(m[1])
        except OSError:
            pass
        if time.time() >= end:
            return None
        time.sleep(1)


def push_file(sock, name, path, log):
    """A file for the card, sd:/ps2/<name>; what the loader answered when it did not take it, or None."""
    with open(path, "rb") as f:
        data = f.read()
    crc = zlib.crc32(data) & 0xFFFFFFFF
    t0 = time.time()
    sock.sendall(b"FILE %d %08x %s\n" % (len(data), crc, name.encode()))
    answer = sock.recv(64)
    if answer.startswith(b"HAVE"):
        return None
    if answer.startswith(b"SEND"):
        sock.sendall(data)
        answer = sock.recv(64)
        if answer.startswith(b"OK"):
            log("%s sent: %d KB in %.1f s" % (name, len(data) >> 10, time.time() - t0))
            return None
    return answer.decode("ascii", "replace").strip() or "nothing"


def push_extras(sock, loader, run_args, log, files=()):
    """After the program, what a loader with a way back takes (wii/loader, wl/platform/return_area.h): its own DOL
    ("LOADER <size> <crc>"), kept in MEM2 for the way back, the run's arguments ("ARGS <size>", each ended by a 0) and
    "GO". A loader that knows none of them has closed the connection: nothing more is sent, nothing fails. But a run that needs
    `files` ((name, path) ...) on the card is none without them."""
    try:
        for name, path in files:
            why = push_file(sock, name, path, log)
            if why is not None:
                log("the card did not take %s: %s" % (name, why))
                return False
        data = Path(loader).read_bytes()
        crc = zlib.crc32(data) & 0xFFFFFFFF
        sock.sendall(b"LOADER %d %08x\n" % (len(data), crc))
        answer = sock.recv(64)
        if answer.startswith(b"SEND"):
            sock.sendall(data)
            answer = sock.recv(64)
        if not (answer.startswith(b"OK") or answer.startswith(b"HAVE")):
            log("the loader did not keep itself: %r" % answer)
        line = b"".join(a.encode() + b"\0" for a in run_args)
        sock.sendall(b"ARGS %d\n" % len(line) + line)
        answer = sock.recv(64)
        if not answer.startswith(b"OK"):
            log("the loader did not take the arguments: %r" % answer)
            return False
        sock.sendall(b"GO\n")
        sock.recv(64)
        return True
    except OSError as e:
        log("the loader's extras did not get through (%s): an older loader" % e)
        return not files


def push_program(host, port, program, seconds, log, loader=None, run_args=None, files=()):
    """The program to the loader: "PROGRAM <size>\\n" and its bytes, then push_extras; True when it said OK."""
    data = Path(program).read_bytes()
    end = time.time() + seconds
    sock = None
    while sock is None and time.time() < end:
        try:
            sock = socket.create_connection((host, port), timeout=3)
        except OSError:
            time.sleep(0.5)
    if sock is None:
        log("the loader did not listen on port %d in %d s" % (port, seconds))
        return False
    t0 = time.time()
    crc = zlib.crc32(data) & 0xFFFFFFFF
    try:
        sock.settimeout(120)
        sock.sendall(b"PROGRAM %d %08x\n" % (len(data), crc))
        answer = sock.recv(64)
        if answer.startswith(b"HAVE"):
            log("the card has this program (%d KB, CRC %08x)" % (len(data) >> 10, crc))
            return push_extras(sock, loader, run_args or [], log, files) or not files if loader else True
        if not answer.startswith(b"SEND"):
            log("the loader said %r" % answer)
            return False
        sock.sendall(data)
        answer = sock.recv(64)
        if answer.startswith(b"OK") and loader and not push_extras(sock, loader, run_args or [], log, files) and files:
            return False
    except OSError as e:
        log("the program's bytes did not get through: %s" % e)
        return False
    finally:
        sock.close()
    if not answer.startswith(b"OK"):
        log("the loader said %r" % answer)
        return False
    log("program sent: %d KB in %.1f s (kept on the card for the next run)" % (len(data) >> 10, time.time() - t0))
    return True


def sock_send(sock, data):
    try:
        sock.sendall(data)
    except OSError:
        pass


def run_one(args, name, options, log, files=()):
    out_dir = os.path.join(args.out, name)
    files_dir = os.path.join(out_dir, "files")
    os.makedirs(files_dir, exist_ok=True)
    fail_re = re.compile(args.fail) if args.fail else None
    argv = ["--program=net:%d" % args.program_port, "--net", "listen:%d" % args.port, "--name", name] + options
    t0 = time.time()
    result = {"name": name, "args": argv, "status": "error", "reason": "", "seconds": 0.0, "lines": 0, "files": []}

    def finish():
        result["seconds"] = round(time.time() - t0, 1)
        with open(os.path.join(out_dir, "result.json"), "w") as f:
            json.dump(result, f, indent=2)
        return result

    # (our loader may be waiting already: started again by its own stub after the run before; else the Homebrew
    # Channel starts it, from wiiload)
    if port_open(args.wii, args.program_port):
        log("%s: the loader is waiting on port %d (no Homebrew Channel needed)" % (name, args.program_port))
    else:
        env = dict(os.environ, WIILOAD="tcp:" + args.wii)
        log("%s: wiiload %s %s" % (name, os.path.basename(args.loader), " ".join(shlex.quote(a) for a in argv)))
        load = subprocess.run([args.wiiload, args.loader] + argv, env=env, capture_output=True, text=True)
        if load.returncode != 0:
            result["reason"] = "wiiload failed: " + (load.stderr or load.stdout).strip()[:300]
            return finish()
    if not push_program(args.wii, args.program_port, args.program, args.connect_timeout, log, args.loader, argv[1:], files):
        result["reason"] = "the program did not reach the loader"
        return finish()

    sock = None
    deadline = time.time() + args.connect_timeout
    while sock is None and time.time() < deadline:
        try:
            sock = socket.create_connection((args.wii, args.port), timeout=2)
        except OSError:
            time.sleep(0.5)
    if sock is None:
        result["reason"] = "no log stream from the program in %d s" % args.connect_timeout
        return finish()
    sock.settimeout(1.0)
    log_file = open(os.path.join(out_dir, "log.txt"), "w", encoding="utf-8", errors="replace")
    state = {"end": False, "fail_at": None, "reason": "", "quit_at": None, "last": time.time()}
    start = time.time()

    def on_line(line):
        result["lines"] += 1
        log_file.write(line + "\n")
        # (the run before's crash report, which this run logs as it starts: its own file, not this run's failure)
        if "the previous run crashed" in line:
            state["previous"] = open(os.path.join(out_dir, "previous-crash.txt"), "w")
            result["previous_crashed"] = True
            log("%s: the run before this one crashed: its report in %s" % (name, os.path.join(out_dir, "previous-crash.txt")))
            return
        if state.get("previous") is not None:
            if line.startswith("[E][ps2wii]   "):
                state["previous"].write(line[len("[E][ps2wii]   "):] + "\n")
                return
            state["previous"].close()
            state["previous"] = None
        if args.echo or (args.echo_pattern and re.search(args.echo_pattern, line)):
            print("  " + line, flush=True)
        if closing_re.search(line):
            state["closing"] = True  # (the program's own close of the stream: the run is over even without END)
        if fail_re is not None and state["fail_at"] is None and fail_re.search(line):
            state["fail_at"] = time.time()
            state["reason"] = "failure line: " + line[:200]

    def on_file(done, file_name=None):
        if done is not None:
            result["files"].append(done)
            m = re.match(r"(.*)-(\d+)x(\d+)\.(gx565|yuyv)$", done)
            if m:
                src = os.path.join(files_dir, safe_relative(done))
                try:
                    (gx565_to_bmp if m.group(4) == "gx565" else yuyv_to_bmp)(src, os.path.join(files_dir, safe_relative(m.group(1) + ".bmp")), int(m.group(2)), int(m.group(3)))
                    os.remove(src)
                except (OSError, ValueError) as e:
                    log("%s: %s not made a picture: %s" % (name, done, e))
            return None
        path = os.path.join(files_dir, safe_relative(file_name))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        return open(path, "wb")

    def on_end():
        state["end"] = True

    closing_re = re.compile(r"\[wlnet\] closing:")

    stream = Stream()
    status = None
    while True:
        now = time.time()
        if state["end"]:
            status = "failed" if state["fail_at"] is not None else "ok"
            break
        if state["fail_at"] is not None and state["quit_at"] is None and now - state["fail_at"] >= args.fail_grace:
            sock_send(sock, b"QUIT\n")
            state["quit_at"] = now
        if state["quit_at"] is None and now - state["last"] > args.idle:
            state["reason"] = state["reason"] or "nothing for %d s (a crash: its report comes with the next run)" % args.idle
            sock_send(sock, b"QUIT\n")
            state["quit_at"] = now
        if state["quit_at"] is None and args.seconds and now - start > args.seconds:
            state["reason"] = "time limit %d s" % args.seconds
            sock_send(sock, b"QUIT\n")
            state["quit_at"] = now
        if state["quit_at"] is not None and now - state["quit_at"] > args.quit_wait:
            status = "failed" if state["fail_at"] is not None else "lost"
            break
        try:
            data = sock.recv(65536)
        except socket.timeout:
            continue
        except OSError:
            data = b""
        if not data:
            if state["fail_at"] is not None:
                status = "failed"
            elif state.get("closing"):
                status = "ok"
            else:
                status = "lost"
                state["reason"] = state["reason"] or "the connection closed with no END"
            break
        state["last"] = time.time()
        stream.feed(data, on_line, on_file, on_end, lambda hello: log_file.write("# " + hello + "\n"))
    log_file.close()
    if state.get("previous") is not None:
        state["previous"].close()
    if stream.file is not None:
        stream.file.close()
        result["files"].append(stream.file_name + " (cut)")
    try:
        sock.close()
    except OSError:
        pass
    result["status"] = status
    result["reason"] = state["reason"]
    return finish()


def card_files(specs, title):
    """--file's LOCAL[:NAME] as (name below sd:/ps2, path)."""
    found = []
    for spec in specs:
        path, colon, name = spec.partition(":")
        found.append((name if colon else "%s/%s" % (title or "title", os.path.basename(path)), path))
    return found


def parse_runs(path):
    runs = []
    with open(path) as f:
        for line in f:
            parts = shlex.split(line, comments=True)
            if parts:
                runs.append((parts[0], parts[1:]))
    return runs


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--wii", required=True, help="the Wii's IP address")
    ap.add_argument("--out", default=os.path.join(REPO, "build", "net"), help="output folder")
    ap.add_argument("--name", help="a single run's name (its options after --)")
    ap.add_argument("--runs", help="a file of runs: name option ...")
    ap.add_argument("--title", default="", help="a title of wii/games: its programs in build/wii (none: the generic runner's)")
    ap.add_argument("--loader", help="the loader's DOL (default: --title's in build/wii)")
    ap.add_argument("--program", help="the runner's DOL (default: --title's in build/wii)")
    ap.add_argument("--port", type=int, default=7777, help="the program's log stream")
    ap.add_argument("--program-port", type=int, default=7778, help="the loader's port for the program")
    ap.add_argument("--wiiload", default=os.environ.get("WIILOAD_BIN", "/opt/devkitpro/tools/bin/wiiload"))
    ap.add_argument("--fail", default=DEFAULT_FAIL, help="regex of a log line that fails the run ('' for none)")
    ap.add_argument("--fail-grace", type=float, default=10.0)
    ap.add_argument("--idle", type=float, default=60.0, help="seconds without a byte before QUIT")
    ap.add_argument("--seconds", type=float, default=0.0, help="time limit of a run (0: none)")
    ap.add_argument("--connect-timeout", type=float, default=90.0)
    ap.add_argument("--quit-wait", type=float, default=20.0)
    ap.add_argument("--back-timeout", type=float, default=120.0, help="seconds for the Homebrew Channel to be back")
    ap.add_argument("--echo", action="store_true", help="print the whole log as it comes")
    ap.add_argument("--echo-pattern", default=r"vblank \d+ \(frame|crash|terminate|\[E\]|previous run", help="print lines that match")
    ap.add_argument("--file", action="append", default=[], metavar="LOCAL[:NAME]", help="a file for the card, sd:/ps2/<NAME> (<title>/<its name>)")
    ap.add_argument("--wait-receiver", action="store_true", help="only wait for the receiver, --back-timeout seconds at most")
    ap.add_argument("options", nargs="*", help="a single run's options (after --)")
    args = ap.parse_args(argv)
    suffix = "_" + args.title if args.title else ""
    args.loader = args.loader or os.path.join(BUILD, "ps2wii_loader%s.dol" % suffix)
    args.program = args.program or os.path.join(BUILD, "ps2wii%s.dol" % suffix)
    if args.wait_receiver:
        count = wait_receiver(args.wii, args.back_timeout)
        print("no receiver paired with this PC answers at %s" % args.wii if count is None else "the receiver waits at %s, after %d runs" % (args.wii, count))
        return 2 if count is None else 0
    if bool(args.name) == bool(args.runs):
        ap.error("give --name (and the options after --) or --runs")
    runs = parse_runs(args.runs) if args.runs else [(args.name, args.options)]
    files = card_files(args.file, args.title)
    for path in (args.loader, args.program, *(path for _, path in files)):
        if not os.path.exists(path):
            sys.exit("%s does not exist" % path)
    os.makedirs(args.out, exist_ok=True)

    def log(text):
        print(time.strftime("%H:%M:%S ") + text, flush=True)

    worst = 0
    for name, options in runs:
        if wait_either(args.wii, (args.program_port, HBC_PORT), args.back_timeout) is None:
            log("neither the loader (%d) nor the Homebrew Channel (%d) answers at %s: stopping"
                % (args.program_port, HBC_PORT, args.wii))
            return 2
        res = run_one(args, name, options, log, files)
        log("%s: %s in %.0f s, %d lines, %d files%s" % (name, res["status"], res["seconds"], res["lines"],
                                                         len(res["files"]),
                                                         (" (" + res["reason"] + ")") if res["reason"] else ""))
        if res["status"] != "ok":
            worst = 1
    return worst


if __name__ == "__main__":
    sys.exit(main())
