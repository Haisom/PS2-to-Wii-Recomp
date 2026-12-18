"""Prepare a disposable Wii diagnostic card. Run as python -m tools.wii_probe."""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import zlib

from ps2wii import IsoImage, boot_executable, boot_path, overlay_layout_hash
from tools.input_profile import BUTTONS, compile_profile


# Fixed 4 GiB FAT32 superfloppy. Clusters 2..4 hold /, /apps and /apps/ps2wii.
SECTOR = 512
SECTORS = 8388608
SPC = 16
CLUSTER = SECTOR * SPC
RESERVED = 32
FAT_SECTORS = 4092
DATA = RESERVED + 2 * FAT_SECTORS
LIMIT = (SECTORS - DATA) // SPC + 2
ISO_CLUSTER = 5
EOC = 0x0FFFFFFF
STAMP = b"PS2Wii probe v1\0"


def position(cluster: int) -> int:
    if not 2 <= cluster < LIMIT:
        raise ValueError("Invalid cluster or insufficient space on the 4 GiB diagnostic card")
    return (DATA + (cluster - 2) * SPC) * SECTOR


def transfer(source, count, target=None):
    digest = hashlib.sha256()
    while count:
        block = source.read(min(2 << 20, count))
        if not block:
            raise ValueError("Short read while staging the diagnostic card")
        if target is not None:
            target.write(block)
        digest.update(block)
        count -= len(block)
    return digest.hexdigest()


def initialize(folder: Path, iso_path: Path):
    with IsoImage(iso_path) as iso:
        _, entry, _ = boot_executable(iso)
        elf = iso.read_entry(entry, limit=32 << 20)
        argument = (boot_path(iso) + "\n").encode("ascii")
        size = iso.file_size
    if size > (LIMIT - ISO_CLUSTER) * CLUSTER:
        raise ValueError("Disc exceeds available space on the 4 GiB diagnostic card")
    folder.mkdir(parents=True, exist_ok=False)
    nonce = os.urandom(16)
    # This reserved sector ties subsequent writes to our own scratch file.
    with (folder / "sd.raw").open("x+b") as card, iso_path.open("rb") as source:
        card.truncate(SECTORS * SECTOR)
        card.seek(2 * SECTOR)
        card.write(STAMP + nonce)
        card.seek(position(ISO_CLUSTER))
        digest = transfer(source, size, card)
        card.seek(position(ISO_CLUSTER))
        if digest != transfer(card, size):
            raise ValueError("Disc copy failed SHA-256 readback")
    (folder / "game.elf").write_bytes(elf)
    (folder / "boot.txt").write_bytes(argument)
    info = {"nonce": nonce.hex(), "size": size, "sha256": digest,
            "elf_sha256": hashlib.sha256(elf).hexdigest(), "boot_sha256": hashlib.sha256(argument).hexdigest()}
    (folder / "disc.json").write_text(json.dumps(info, indent=2) + "\n", encoding="utf-8")
    print(f"Verified disc copy ({size} bytes, SHA-256 {digest}). Stage a strict Wii build next.")


def short_entry(alias, cluster, size=None):
    row = bytearray(32)
    struct.pack_into("<11sB", row, 0, alias.encode("ascii"), 16 if size is None else 32)
    struct.pack_into("<H", row, 20, cluster >> 16)
    struct.pack_into("<HI", row, 26, cluster & 65535, size or 0)
    return bytes(row)


def long_name(name, alias):
    checksum = 0
    for value in alias.encode("ascii"):
        checksum = (((checksum & 1) << 7) + (checksum >> 1) + value) & 255
    chars = name.encode("utf-16le") + b"\0\0"
    count = (len(chars) + 25) // 26
    rows = bytearray()
    for i in range(count, 0, -1):
        part = chars[26 * (i - 1):26 * i].ljust(26, b"\xff")
        rows += struct.pack("<B10sBBB12sH4s", i | (64 if i == count else 0),
                            part[:10], 15, 0, checksum, part[10:22], 0, part[22:])
    return rows


def write_volume(card, fat, first_free):
    boot = bytearray(SECTOR)
    struct.pack_into("<3s8sHBHB", boot, 0, b"\xeb\x58\x90", b"MSWIN4.1", SECTOR, SPC, RESERVED, 2)
    boot[21] = 0xf8
    struct.pack_into("<HHIII", boot, 24, 63, 255, 0, SECTORS, FAT_SECTORS)
    struct.pack_into("<IHH", boot, 44, 2, 1, 6)
    struct.pack_into("<BBB I 11s8s", boot, 64, 128, 0, 41, 0x50535749, b"PS2WII     ", b"FAT32   ")
    boot[510:] = b"\x55\xaa"
    info = bytearray(SECTOR)
    struct.pack_into("<I", info, 0, 0x41615252)
    struct.pack_into("<III", info, 484, 0x61417272, LIMIT - first_free, first_free)
    info[510:] = b"\x55\xaa"
    for sector in (0, 6):
        card.seek(sector * SECTOR)
        card.write(boot + info)
    card.seek(RESERVED * SECTOR)
    card.write(fat)
    card.write(fat)


def overlay_files(build):
    package = build / "ps2wii-overlays"
    index = (package / "overlays.idx").read_bytes()
    if len(index) < 24:
        raise ValueError("Truncated Wii overlay index")
    magic, version, base, capacity, count, units = struct.unpack_from(">4s5I", index)
    record_bytes = 176 if version == 1 else 180
    if (magic != b"P2WI" or version not in (1, 2) or not 0 < count <= 4096
            or base != 0x922E0000 or capacity != 17 << 20
            or not 0 < units <= 65536 or len(index) != 24 + record_bytes * count + 76 * units):
        raise ValueError("Invalid Wii overlay index")
    files = {}
    aliases = set()
    for number in range(count):
        start = 24 + number * record_bytes
        _, _, size, memory, crc, raw = struct.unpack_from(">64s4I96s", index, start)
        offset = 0 if version == 1 else struct.unpack_from(">I", index, start + 176)[0]
        if offset % 32 or offset + memory > capacity:
            raise ValueError("Overlay outside the reserved Wii memory range")
        name = raw.split(b"\0", 1)[0].decode("ascii")
        if not re.fullmatch(r"overlays/[A-Za-z0-9_.-]+\.bin", name) or name.lower() in aliases:
            raise ValueError("Invalid or duplicate overlay path")
        aliases.add(name.lower())
        path = package / name
        if not 0 < size <= memory or path.stat().st_size != size or zlib.crc32(path.read_bytes()) != crc:
            raise ValueError(f"Overlay does not match its index: {name}")
        files[name] = path
    index_layout(index)  # Also check every callable entry before staging.
    return package / "overlays.idx", files


def snapshot_request(frames):
    if (not 1 <= len(frames) <= 4 or len(set(frames)) != len(frames)
            or any(not 0 < n <= 999999 or n % 16 for n in frames)):
        raise ValueError("Choose up to four different positive multiples of 16 below 1000000")
    return struct.pack(">4I", *sorted(frames), *([0] * (4 - len(frames))))


def snapshot_info(data, frame):
    if len(data) < 16:
        raise ValueError("Truncated EE snapshot header")
    magic, at, count, size = struct.unpack_from(">4s3I", data)
    if (magic != b"EES1" or at != frame or not 0 < count <= 4096 or size != 32 << 20
            or len(data) != 16 + count * 160 + size):
        raise ValueError("Invalid or incomplete EE snapshot")
    threads = []
    for i in range(count):
        words = struct.unpack_from(">40I", data, 16 + 160 * i)
        threads.append({"id": words[0], "entry": hex(words[1]), "pc": hex(words[2]),
                        "status": words[3], "wait": words[4], "object": words[5],
                        "entry_base": hex(words[6]), "ra_base": hex(words[7]),
                        "registers": [hex(n) for n in words[8:]]})
    return {"sha256": hashlib.sha256(data).hexdigest(), "ram_offset": 16 + count * 160,
            "threads": threads}


def button_request(presses, boot: str) -> bytes:
    """Pack isolated, title-bound button pulses. Leave a neutral interval between presses."""
    if not 1 <= len(presses) <= 8 or not boot.isascii() or not 1 <= len(boot) <= 255:
        raise ValueError("Use 1 to 8 button pulses and a valid boot argument")
    data = bytearray(b"P2B1") + bytes([len(presses)])
    end = 0
    for start, name, duration in presses:
        start, duration = int(start), int(duration)
        if not end < start < 1_000_000 or not 1 <= duration <= 60:
            raise ValueError("Start at VBlank 1..999999, hold for 1..60 and leave a gap between presses")
        if name not in BUTTONS:
            raise ValueError(f"Unknown normalized button {name!r}. Choose from {', '.join(BUTTONS)}")
        data.extend(struct.pack(">IBB", start, duration, BUTTONS.index(name)))
        end = start + duration
    return bytes(data) + boot.encode("ascii")


def stage(folder: Path, build: Path, verify_disc=False, input_profile: Path | None = None,
          ee_frames=(), picture_interval=None, presses=()):
    """Reset a disposable card's filesystem, preserving only the verified disc extent."""
    info = json.loads((folder / "disc.json").read_text(encoding="utf-8"))
    size = info["size"]
    nonce = bytes.fromhex(info["nonce"])
    stamp = (build / "wii-runner-overlay-aot" / ".ps2wii-build-config").read_text().splitlines()
    if not {"STRICT_AOT=1", "CODE_OVERLAYS=1", "BOOT_DIAGNOSTICS=1"}.issubset(stamp):
        raise ValueError("The probe requires a strict AOT diagnostic build with overlays")
    settings = dict(row.split("=", 1) for row in stamp if "=" in row)
    report = Path(settings["PS2WII_GENERATED"]).parent / "translation.json"
    if json.loads(report.read_text(encoding="utf-8"))["source_sha256"] != info["elf_sha256"]:
        raise ValueError("The translated program does not match the disc's boot ELF")
    dol = build / "ps2wii-overlay-aot-probe.dol"
    index, overlays = overlay_files(build)
    files = {"GAME.ELF": folder / "game.elf", "BOOT.TXT": folder / "boot.txt",
             "BOOT.DOL": dol, "OVERLAYS.IDX": index, **overlays}
    if ee_frames:
        if b"eeframes.bin" not in dol.read_bytes():
            raise ValueError("Rebuild the diagnostic with EE snapshot support")
        files["EEFRAMES.BIN"] = snapshot_request(ee_frames)
    if picture_interval is not None:
        if not 1 <= picture_interval <= 255:
            raise ValueError("Picture interval must be between 1 and 255 framebuffer copies")
        if b"pictures.bin" not in dol.read_bytes():
            raise ValueError("Rebuild the diagnostic with picture sampling support")
        files["PICTURES.BIN"] = bytes([picture_interval])
    for name, field in (("GAME.ELF", "elf_sha256"), ("BOOT.TXT", "boot_sha256")):
        if hashlib.sha256(files[name].read_bytes()).hexdigest() != info[field]:
            raise ValueError(f"{name} changed since initialization")
    if input_profile is not None or presses:
        boot = files["BOOT.TXT"].read_text(encoding="ascii").strip()
        if ":" not in boot:
            boot = "cdrom0:\\" + boot
    if presses:
        if b"buttons.bin" not in dol.read_bytes():
            raise ValueError("Rebuild the Wii diagnostic with button probe support")
        files["BUTTONS.BIN"] = button_request(presses, boot)
    if input_profile is not None:
        if b"input_profile_v1 loaded=" not in dol.read_bytes():
            raise ValueError("This diagnostic does not advertise controller profile support. Rebuild the Wii runner.")
        files["CONTROLS.BIN"] = compile_profile(input_profile, boot)
    image = folder / "sd.raw"
    if image.is_symlink() or image.stat().st_nlink != 1 or image.stat().st_size != SECTORS * SECTOR:
        raise ValueError("Expected a private 4 GiB scratch image")
    if len(nonce) != 16 or not 0 < size < SECTORS * SECTOR:
        raise ValueError("Invalid scratch image metadata")
    fat = bytearray(FAT_SECTORS * SECTOR)
    struct.pack_into("<5I", fat, 0, 0x0ffffff8, 0xffffffff, EOC, EOC, EOC)
    cursor = ISO_CLUSTER

    def allocate(length):
        nonlocal cursor
        start = cursor
        cursor += (length + CLUSTER - 1) // CLUSTER
        if length <= 0 or cursor >= LIMIT:
            raise ValueError("Empty file or insufficient space on the diagnostic card")
        for c in range(start, cursor):
            struct.pack_into("<I", fat, c * 4, c + 1 if c + 1 < cursor else EOC)
        return start

    app = short_entry(".          ", 4) + short_entry("..         ", 3)
    app += short_entry("GAME    ISO", allocate(size), size)
    extents = {}
    banks = bytearray()
    for number, (name, path) in enumerate(files.items()):
        length = len(path) if isinstance(path, bytes) else path.stat().st_size
        first = allocate(length)
        extents[name] = first, length
        if name in overlays:
            alias = f"OVL{number:05d}BIN"
            banks += long_name(path.name, alias) + short_entry(alias, first, length)
        else:
            stem, ext = name.split(".")
            app += short_entry(f"{stem:8}{ext:3}", first, length)
    bank_dir = allocate(96 + len(banks))
    if ee_frames or picture_interval:
        required = len(ee_frames) * 33 + (17 if picture_interval else 1) * 13 + 8
        if (LIMIT - cursor) * CLUSTER < required << 20:
            raise ValueError("Insufficient scratch space for diagnostic captures")
    banks = short_entry(".          ", bank_dir) + short_entry("..         ", 4) + banks
    app += short_entry("OVERLAYS   ", bank_dir)
    dirs = {2: short_entry("APPS       ", 3),
            3: short_entry(".          ", 3) + short_entry("..         ", 0) + short_entry("PS2WII     ", 4),
            4: app, bank_dir: banks}
    hashes = {"GAME.ISO": info["sha256"]}
    with image.open("r+b") as card:
        card.seek(2 * SECTOR)
        if card.read(len(STAMP) + 16) != STAMP + nonce:
            raise ValueError("Image does not belong to this probe directory")
        if verify_disc:
            card.seek(position(ISO_CLUSTER))
            if transfer(card, size) != info["sha256"]:
                raise ValueError("Cached disc has changed")
        # A failed restage must not leave a manifest authorizing a partial package.
        (folder / "staged.json").unlink(missing_ok=True)
        for name, (cluster, length) in extents.items():
            card.seek(position(cluster))
            item = files[name]
            with (io.BytesIO(item) if isinstance(item, bytes) else item.open("rb")) as source:
                hashes[name] = transfer(source, length, card)
            card.seek(position(cluster))
            if transfer(card, length) != hashes[name]:
                raise ValueError(f"SHA-256 readback failed for {name}")
        for cluster, payload in dirs.items():
            card.seek(position(cluster))
            card.write(payload.ljust((len(payload) // CLUSTER + 1) * CLUSTER, b"\0"))
        write_volume(card, fat, cursor)
    (folder / "staged.json").write_text(json.dumps(hashes, indent=2) + "\n", encoding="utf-8")
    print(f"Read back {len(files)} files and {'verified' if verify_disc else 'reused'} the disc copy.")
    print("DOL SHA-256", hashes["BOOT.DOL"])


def run(folder: Path, build: Path, dolphin: Path, seconds: int):
    """Boot only the staged Wii executable, with an isolated, temporary profile."""
    if not 1 <= seconds <= 3600:
        raise ValueError("Choose a run duration between 1 and 3600 seconds")
    image = (folder / "sd.raw").resolve(strict=True)
    dol = (build / "ps2wii-overlay-aot-probe.dol").resolve(strict=True)
    manifest = json.loads((folder / "staged.json").read_text(encoding="utf-8"))
    if hashlib.sha256(dol.read_bytes()).hexdigest() != manifest["BOOT.DOL"]:
        raise ValueError("Build changed after staging. Stage the new DOL and overlays together")
    info = json.loads((folder / "disc.json").read_text(encoding="utf-8"))
    with image.open("rb") as card:
        card.seek(2 * SECTOR)
        if card.read(len(STAMP) + 16) != STAMP + bytes.fromhex(info["nonce"]):
            raise ValueError("Image does not belong to this probe directory")
        card.seek(position(4))
        directory = card.read(CLUSTER).upper()
        if b"RUNTRACELOG" in directory or b"RUNTRACEBAK" in directory:
            raise ValueError("Existing run trace. Inspect it and stage a fresh run first")
    with tempfile.TemporaryDirectory(dir=folder, prefix="wii-profile-") as profile:
        config = Path(profile) / "Config"
        config.mkdir()
        (config / "Dolphin.ini").write_text(
            f"[General]\nISOPaths = 0\nWiiSDCardPath = {image}\n"
            "[Interface]\nConfirmStop = False\n[Core]\nWiiSDCard = True\n"
            "WiiSDCardEnableFolderSync = False\n[Analytics]\nEnabled = False\nPermissionAsked = True\n",
            encoding="utf-8")
        args = [str(dolphin.resolve(strict=True)), "-b", "-e", str(dol), "-u", str(Path(profile).resolve()),
                "-C", "Dolphin.Core.WiiSDCard=True", "-C", f"Dolphin.General.WiiSDCardPath={image}",
                "-C", "Dolphin.Core.WiiSDCardEnableFolderSync=False", "-C", "Dolphin.Interface.ConfirmStop=False"]
        startup = None
        if os.name == "nt":
            startup = subprocess.STARTUPINFO()
            startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
            startup.wShowWindow = subprocess.SW_HIDE
        process = subprocess.Popen(args, startupinfo=startup)
        try:
            print(f"Testing Wii DOL in isolated Dolphin process {process.pid}", flush=True)
            try:
                status = process.wait(timeout=seconds)
                if status:
                    raise ValueError(f"Dolphin exited early with status {status}")
            except subprocess.TimeoutExpired:
                print("Reached the diagnostic time limit")
        finally:
            if process.poll() is None:
                process.kill()
            process.wait()
            print(f"Closed Dolphin process {process.pid}", flush=True)


def index_layout(index: bytes):
    return index_dimensions(index)[0]


def index_dimensions(index: bytes):
    """Return the layout fingerprint and linked sizes in the same index order."""
    if len(index) < 24:
        raise ValueError("Truncated overlay layout")
    magic, version, _, _, chunks, units = struct.unpack_from(">4s5I", index)
    stride = 176 if version == 1 else 180
    if (magic != b"P2WI" or version not in (1, 2) or not 0 < chunks <= 4096 or not 0 < units <= 65536
            or len(index) != 24 + chunks * stride + units * 76):
        raise ValueError("Invalid overlay layout")
    layout, payloads, seen, memory_bytes = {}, {}, set(), []
    for i in range(chunks):
        name, chunk, size, memory = struct.unpack_from(">64sIII", index, 24 + i * stride)
        key = name.split(b"\0", 1)[0].decode("ascii"), chunk
        if not key[0] or b"\0" not in name:
            raise ValueError("Invalid overlay module name")
        if key in layout:
            raise ValueError("Duplicate overlay chunk")
        layout[key] = []
        payloads[key] = size
        memory_bytes.append(memory)
    for i in range(units):
        name, unit, chunk, offset = struct.unpack_from(">64sIII", index, 24 + chunks * stride + i * 76)
        key = name.split(b"\0", 1)[0].decode("ascii"), chunk
        if key not in layout:
            raise ValueError("Overlay unit references an unknown chunk")
        if offset % 4 or offset + 4 > payloads[key]:
            raise ValueError("Overlay entry is unaligned or outside the code payload")
        identity = (key[0], unit)
        if identity in seen:
            raise ValueError("Duplicate overlay unit")
        seen.add(identity)
        layout[key].append(unit)
    return overlay_layout_hash(layout), memory_bytes


def execution_windows(lines):
    """Pair only complete execution and wait records from the rolling trace."""
    sample = re.compile(
        r"ee_sample dispatch=(\d+) frame=(\d+) pc=([0-9A-F]{8}) module=(.{1,24}) "
        r"offset=([0-9A-F]{8}) ra=([0-9A-F]{8}) thread=(-?\d+) reason=(\w+) "
        r"budget=(-?\d+) time=(\d+) next=(-?\d+) due_in=(\d+)")
    waits = re.compile(
        r"ee_waits dispatch=(\d+) switches=(\d+) waits=(\d+) blocked=(\d+) signals=(\d+) "
        r"wakes=(\d+) polls=(\d+) misses=(\d+) last_block=(-?\d+)/(-?\d+)/([0-9A-F]{8}) "
        r"last_wake=(-?\d+)/(-?\d+)/([0-9A-F]{8})")
    pending = None
    for line in lines:
        if line.startswith("ee_sample "):
            pending = sample.fullmatch(line)
        elif pending and (w := waits.fullmatch(line)) and w[1] == pending[1]:
            m, pending = pending, None
            yield {
                "dispatches": int(m[1]), "guest_vblanks": int(m[2]), "pc": "0x" + m[3],
                "module": m[4], "offset": "0x" + m[5], "ra": "0x" + m[6],
                "thread": int(m[7]), "reason": m[8], "budget": int(m[9]), "cycles": int(m[10]),
                "next_event": None if m[11] == "-1" else {"id": int(m[11]), "due_in": int(m[12])},
                "switches": int(w[2]), "waits": int(w[3]), "blocked": int(w[4]),
                "signals": int(w[5]), "wakes": int(w[6]), "polls": int(w[7]), "misses": int(w[8]),
                "last_block": None if int(w[4]) == 0 else {
                    "thread": int(w[9]), "semaphore": int(w[10]), "ra": "0x" + w[11]},
                "last_wake": None if int(w[6]) == 0 else {
                    "thread": int(w[12]), "semaphore": int(w[13]), "ra": "0x" + w[14]},
            }


def draw_samples(lines):
    pattern = re.compile(
        r"gs_sample copy=(\d+) draws=(\d+) textured=(\d+) last_type=(\d+) target=(\d+) "
        r"target_psm=(\d+) mask=([0-9A-F]{8}) circuit=([12]) display=(\d+) display_psm=(\d+)")
    for line in lines:
        if m := pattern.fullmatch(line):
            yield {
                "copy": int(m[1]), "draws": int(m[2]), "textured": int(m[3]),
                "last_draw": None if int(m[2]) == 0 else {
                    "type": int(m[4]), "page": int(m[5]), "format": int(m[6]), "mask": "0x" + m[7]},
                "display": {"circuit": int(m[8]), "page": int(m[9]), "format": int(m[10])},
            }


def activity_samples(lines):
    """Keep cumulative I/O independent of dispatch frequency and any older, discarded records."""
    io = re.compile(
        r"activity frame=(\d+) dispatch=(\d+) loads=(\d+) code_bytes=(\d+) reads=(\d+) "
        r"disc_bytes=(\d+) short=(\d+) last_offset=(\d+)")
    thread = re.compile(
        r"ee_thread frame=(\d+) id=(\d+) entries=(\d+) pc=([0-9A-F]{8}) status=(\d+) "
        r"wait=(\d+) object=(-?\d+)(?: entry=([0-9A-F]{8}) ra=([0-9A-F]{8}) pending=(-?\d+) "
        r"calls=(\d+) last=([0-9A-F]{8}) last_ra=([0-9A-F]{8}))?")
    sleep = re.compile(
        r"ee_sleep frame=(\d+) at=(\d+) cycles=(\d+) syscall=([0-9A-F]{2}) caller=(-?\d+) "
        r"target=(-?\d+) ra=([0-9A-F]{8}) handler=([0-9A-F]{8}) "
        r"action=(blocked|consumed|woke|queued|rejected|cleared|released|ignored) "
        r"result=(-?\d+) pending=(-?\d+) count=(\d+)")
    sema = re.compile(
        r"ee_sema frame=(\d+) id=(\d+) tokens=(-?\d+) queued=(\d+) waits=(\d+) blocks=(\d+) "
        r"signals=(\d+) wakes=(\d+) polls=(\d+) misses=(\d+) waiter=(\d+)/([0-9A-F]{8}) "
        r"signaler=(\d+)/([0-9A-F]{8})")
    service = re.compile(r"service frame=(\d+) kind=(iop|sif) (.+)")
    states = {1: "running", 2: "ready", 4: "waiting", 8: "suspended", 12: "waiting_suspended", 16: "dormant"}
    waits = {0: None, 1: "sleep", 2: "semaphore", 3: "pacing"}
    sample = None
    for line in lines:
        if m := io.fullmatch(line):
            if sample is not None:
                yield sample
            sample = dict(zip(("guest_vblanks", "dispatches", "overlay_loads", "overlay_bytes",
                               "disc_reads", "disc_bytes", "short_reads", "last_offset"), map(int, m.groups())))
            if sample["disc_reads"] == 0:
                sample["last_offset"] = None
            sample["threads"] = []
        elif sample is not None and (m := thread.fullmatch(line)) and int(m[1]) == sample["guest_vblanks"]:
            details = {
                "id": int(m[2]), "entries": int(m[3]), "pc": "0x" + m[4],
                "state": states.get(int(m[5]), "unknown"), "wait": waits.get(int(m[6]), "unknown"),
                "object": int(m[7]) if int(m[6]) in (2, 3) else None,
            }
            if m[8] is not None:
                calls = int(m[11])
                details.update(entry="0x" + m[8], ra="0x" + m[9], pending_wakes=int(m[10]), syscalls=calls,
                               last_syscall=int(m[12], 16) if calls else None,
                               last_syscall_ra="0x" + m[13] if calls else None)
            sample["threads"].append(details)
        elif sample is not None and (m := sleep.fullmatch(line)) and int(m[1]) == sample["guest_vblanks"]:
            sample.setdefault("sleep_events", []).append({
                "at_frame": int(m[2]), "cycles": int(m[3]), "syscall": int(m[4], 16),
                "caller": int(m[5]), "target": int(m[6]), "ra": "0x" + m[7],
                "handler": "0x" + m[8] if int(m[8], 16) else None, "action": m[9],
                "result": int(m[10]), "pending_wakes": int(m[11]), "count": int(m[12]),
            })
        elif sample is not None and (m := sema.fullmatch(line)) and int(m[1]) == sample["guest_vblanks"]:
            fields = ("id", "tokens", "queued", "waits", "blocks", "signals", "wakes", "polls", "misses")
            record = dict(zip(fields, map(int, m.groups()[1:10])))
            for field, index in (("waits", 11), ("signals", 13)):
                record["last_" + field[:-1]] = (
                    {"thread": int(m[index]), "ra": "0x" + m[index + 1]} if record[field] else None)
            sample.setdefault("semaphores", []).append(record)
        elif sample is not None and (m := service.fullmatch(line)) and int(m[1]) == sample["guest_vblanks"]:
            sample.setdefault("services", {}).setdefault(m[2], []).append(m[3].strip())
    if sample is not None:
        yield sample


def input_observation(lines):
    for line in reversed(lines):
        match = re.fullmatch(r"input_profile_v1 loaded=([01]) primary=([012]) aim=([012]) "
                             r"trigger=(\d{1,2}) board=([01]) seen=([0-9A-F]{2})", line)
        if match and int(match[4]) <= len(BUTTONS):
            devices = ("remote", "gamecube", "ir", "motion_plus", "balance_board", "zapper_trigger")
            return {"loaded": match[1] == "1", "primary": ("auto", "remote", "gamecube")[int(match[2])],
                    "aim": ("stick", "ir", "motion_plus")[int(match[3])],
                    "zapper_trigger": (BUTTONS + ("off",))[int(match[4])],
                    "balance_board": "left_stick" if match[5] == "1" else "off",
                    "signals_seen": [name for bit, name in enumerate(devices) if int(match[6], 16) & (1 << bit)]}
    return None


def trace_summary(trace: bytes):
    """Report observations in the retained ring only. Never infer playability."""
    lines = trace.decode("utf-8", "replace").splitlines()
    samples = [re.fullmatch(r"guest_(?:progress|watch|no_progress) frame=(\d+) pc=([0-9A-Fa-f]{8}) dispatch=(\d+) rendered=(\d+)", line)
               for line in lines]
    last = next((match for match in reversed(samples) if match), None)
    totals = next((m for line in reversed(lines)
                   if (m := re.fullmatch(r"overlay_totals references=(\d+) reads=(\d+)", line))), None)
    display = next((m for line in reversed(lines)
                    if (m := re.fullmatch(r"display_sample copy=(\d+) primitives=(\d+) rgb=([0-9A-F]{6})", line))), None)
    return {
        "activity_samples": list(activity_samples(lines)),
        "input_profile": input_observation(lines),
        "button_pulses": [{"guest_vblanks": int(m[1]), "copy": int(m[2]),
                           "requested_mask": int(m[3], 16), "connected": m[4] == "1",
                           "pad_mask": int(m[5], 16)} for line in lines
                          if (m := re.fullmatch(r"button_pulse frame=(\d+) copy=(\d+) mask=([0-9A-F]{4}) "
                                               r"connected=([01]) pad=([0-9A-F]{4})", line))],
        "execution_windows": list(execution_windows(lines)),
        "draw_samples": list(draw_samples(lines)),
        "finish_samples": [{"copy": int(m[1]), "writes": int(m[2])} for line in lines
                           if (m := re.fullmatch(r"gs_finish copy=(\d+) writes=(\d+)", line))],
        "runner_boot_observed": "boot_complete" in lines,
        "vector_call_masks_passed": "vector_call_masks_passed" in lines,
        "static_dispatch_observed": any(line.startswith("ee_static_dispatch_pc_") for line in lines),
        "overlay_return_observed": any(line.startswith("overlay_return ") for line in lines),
        "overlay_reuse_observed": "overlay_resident_reuse" in lines,
        "overlay_caller_restored": "overlay_caller_restored" in lines,
        "overlay_profile_truncated": "overlay_profile_truncated" in lines,
        "overlay_profile_disabled": "overlay_profile_disabled" in lines,
        "overlay_references": int(totals[1]) if totals else None,
        "overlay_reads": int(totals[2]) if totals else None,
        "overlay_reuse_pairs": [list(map(int, m.groups())) for line in lines
                                if (m := re.fullmatch(r"overlay_pair (\d+) (\d+) (\d+)", line))],
        "display_request_consumed": "first_display_request_consumed" in lines,
        "display_sample": None if display is None else {
            "copy": int(display[1]), "primitives": int(display[2]), "first_rgb": display[3]},
        "framebuffer_copy_observed": any(line.startswith("first_framebuffer_copy ") for line in lines)
                                     or (last is not None and int(last[4]) > 0),
        "overlay_load_samples": [int(match[1]) for line in lines
                                 if (match := re.match(r"overlay_load n=\d+ index=(\d+) ", line))],
        "overlay_evictions": [[int(match[1]), int(match[2])] for line in lines
                              if (match := re.fullmatch(r"overlay_load n=\d+ index=(\d+) .* evicted=(\d+)", line))],
        "last_sample": None if last is None else {
            "guest_vblanks": int(last[1]), "guest_pc": "0x" + last[2],
            "dispatches": int(last[3]), "presentations": int(last[4]),
        },
        "stop_reports": [line for line in lines if line.startswith(("guest_stop ", "fatal_error:", "iop_fault "))],
        "trace_sha256": hashlib.sha256(trace).hexdigest(),
    }


def picture_info(data: bytes):
    if len(data) < 54 or not data.startswith(b"BM"):
        raise ValueError("Invalid diagnostic bitmap")
    size, offset, header, width, height, planes, depth, compression = struct.unpack_from("<I4xIIIIHHI", data, 2)
    stride = (width * 3 + 3) & ~3
    if (offset != 54 or header != 40 or planes != 1 or depth != 24 or compression
            or not 0 < width <= 2048 or not 0 < height <= 2048
            or size != len(data) or size != offset + height * stride):
        raise ValueError("Invalid diagnostic bitmap dimensions or encoding")
    solid = data[offset:offset + 3] * width
    varied = any(data[pos:pos + width * 3] != solid for pos in range(offset, size, stride))
    return {"width": width, "height": height, "nonuniform": varied, "sha256": hashlib.sha256(data).hexdigest()}


def followup_pictures(entries, read, observations, output):
    names = sorted(name for name in entries if re.fullmatch(r"fr[0-9]{6}\.bmp", name))
    if len(names) > 16:
        raise ValueError("Too many follow-up pictures")
    for name in names:
        try:
            data = read(*entries[name][:2], limit=(12 << 20) + 54)
            info = picture_info(data)
        except ValueError as exc:
            observations.setdefault("picture_errors", {})[name] = str(exc)
            continue
        observations.setdefault("followup_pictures", []).append(
            dict(info, file=name, copy=int(name[2:8])))
        if output:
            (output / name).write_bytes(data)


def latest_trace(entries, read):
    """Pick a finished write. A legacy card has only the unframed log."""
    choices = []
    for name in ("runtrace.log", "runtrace.bak"):
        if name not in entries:
            continue
        try:
            data = read(*entries[name][:2])
        except (ValueError, struct.error):
            continue
        match = re.match(rb"checkpoint_begin ([0-9]{1,10})\n", data)
        if match and data.endswith(b"\ncheckpoint_end " + match[1] + b"\n"):
            choices.append((int(match[1]), name, data))
        elif (name == "runtrace.log" and "runtrace.bak" not in entries and data
              and not data.startswith(b"checkpoint_") and not b"checkpoint_begin ".startswith(data)):
            choices.append((0, name, data))
    if not choices:
        raise ValueError("No completed run trace on the selected card")
    return max(choices)


def compare_loads(before: Path, after: Path):
    """Compare cumulative overlay traffic only at matching guest checkpoints."""
    def load(folder):
        staged = json.loads((folder / "staged.json").read_text(encoding="utf-8"))
        observations = json.loads((folder / "observations.json").read_text(encoding="utf-8"))
        trace = (folder / "runtrace.log").read_bytes()
        if not isinstance(observations, dict) or observations.get("trace_sha256") != hashlib.sha256(trace).hexdigest():
            raise ValueError(f"Trace does not match exported observations in {folder}")
        if not isinstance(staged, dict):
            raise ValueError(f"Invalid staged manifest in {folder}")
        hashes = [staged.get(k) for k in ("GAME.ISO", "GAME.ELF", "BOOT.TXT", "BOOT.DOL", "OVERLAYS.IDX")]
        hashes.insert(4, observations.get("overlay_layout"))
        for name in ("CONTROLS.BIN", "EEFRAMES.BIN", "PICTURES.BIN", "BUTTONS.BIN"):
            if name in staged:
                hashes.insert(4, staged[name])
        if any(not isinstance(h, str) or not re.fullmatch("[0-9a-f]{64}", h) for h in hashes):
            raise ValueError(f"Missing or invalid build identity in {folder}")
        by_frame = {}
        for point in activity_samples(trace.decode("utf-8", "replace").splitlines()):
            frame = point["guest_vblanks"]
            if frame in by_frame:
                raise ValueError(f"Repeated activity checkpoint in {folder}")
            by_frame[frame] = point
        return hashes, by_frame

    a, left = load(before)
    b, right = load(after)
    if a[:-1] != b[:-1]:
        raise ValueError("Comparison requires matching disc, boot inputs, Wii executable and unit grouping")
    if a[-1] == b[-1]:
        raise ValueError("Both exports use the same overlay index")
    fields = ("dispatches", "disc_reads", "disc_bytes", "short_reads", "last_offset")
    matches = []
    shared = sorted(left.keys() & right.keys())
    if not shared:
        raise ValueError("No shared vertical blank in the retained activity checkpoints")
    for frame in shared:
        x, y = left[frame], right[frame]
        if any(x[k] != y[k] for k in fields) or x["short_reads"]:
            continue
        matches.append({
            "guest_vblanks": frame, "dispatches": x["dispatches"], "disc_bytes": x["disc_bytes"],
            "before_loads": x["overlay_loads"], "after_loads": y["overlay_loads"],
            "before_bytes": x["overlay_bytes"], "after_bytes": y["overlay_bytes"],
        })
    if not matches:
        frame = shared[-1]
        x, y = left[frame], right[frame]
        differences = [f"{key} {x[key]} vs {y[key]}" for key in fields if x[key] != y[key]]
        if not differences:
            differences.append(f"short reads in both runs ({x['short_reads']})")
        raise ValueError(f"No matching activity checkpoint. Last shared vertical blank {frame}, "
                         + ", ".join(differences))
    return {"before_index": a[-1], "after_index": b[-1], "checkpoints": matches}


def inspect(folder: Path, output: Path | None, summary_only=False):
    """Follow FAT chains, including logs and snapshots spanning multiple clusters."""
    with (folder / "sd.raw").open("rb") as card:
        card.seek(RESERVED * SECTOR)
        fat = card.read(FAT_SECTORS * SECTOR)

        def read(first, size=None, limit=4 << 20):
            if size == 0:
                return b""
            data = bytearray()
            seen = set()
            while first < 0x0ffffff8:
                if first in seen or len(data) >= limit:
                    raise ValueError("Invalid or oversized probe recording chain")
                seen.add(first)
                card.seek(position(first))
                data += card.read(CLUSTER)
                first = struct.unpack_from("<I", fat, first * 4)[0] & 0x0fffffff
            if size is not None and len(data) < size:
                raise ValueError("Truncated probe recording")
            return bytes(data[:size])

        def directory(first):
            data = read(first)
            entries = {}
            name = b""
            for i in range(0, len(data), 32):
                row = data[i:i + 32]
                if row[0] == 0:
                    break
                if row[0] in (0xe5, 46):
                    name = b""
                    continue
                if row[11] == 15:
                    name = row[1:11] + row[14:26] + row[28:32] + name
                    continue
                stem, ext = row[:8].rstrip(), row[8:11].rstrip()
                alias = (stem + (b"." + ext if ext else b"")).decode("ascii", "replace")
                label = name.decode("utf-16le", "replace").split("\0")[0] if name else alias
                name = b""
                cluster, size = struct.unpack_from("<HI", row, 26)
                cluster |= struct.unpack_from("<H", row, 20)[0] << 16
                entries[label.lower()] = (cluster, size, bool(row[11] & 16))
            return entries

        entries = directory(2)
        for part in ("apps", "ps2wii"):
            entries = directory(entries[part][0])
        generation, source, trace = latest_trace(entries, read)
        observations = trace_summary(trace)
        observations["trace_source"] = source
        observations["trace_generation"] = generation
        picture = None
        if "first.bmp" in entries:
            try:
                data = read(*entries["first.bmp"][:2], limit=(12 << 20) + 54)
                observations["source_picture"] = picture_info(data)
                picture = data
            except ValueError as exc:
                # An interrupted capture must not obscure the independent trace.
                observations["picture_error"] = str(exc)
        if "overlays.idx" in entries:
            index = read(*entries["overlays.idx"][:2])
            manifest = json.loads((folder / "staged.json").read_text(encoding="utf-8"))
            if hashlib.sha256(index).hexdigest() != manifest["OVERLAYS.IDX"]:
                raise ValueError("Overlay index differs from the staged package")
            observations["overlay_layout"], observations["overlay_memory_bytes"] = index_dimensions(index)
            if "BUTTONS.BIN" in manifest or "buttons.bin" in entries:
                if ("buttons.bin" not in entries or
                        hashlib.sha256(read(*entries["buttons.bin"][:2])).hexdigest() != manifest.get("BUTTONS.BIN")):
                    raise ValueError("Button request differs from the staged package")
                observations["synthetic_buttons_requested"] = True
            if "CONTROLS.BIN" in manifest:
                if ("controls.bin" not in entries or
                        hashlib.sha256(read(*entries["controls.bin"][:2])).hexdigest() != manifest["CONTROLS.BIN"]):
                    raise ValueError("Controller profile differs from the staged package")
                if not (observations["input_profile"] or {}).get("loaded"):
                    observations["input_error"] = "Wii runner did not confirm loading the staged profile"
        if output:
            output.mkdir(parents=True, exist_ok=False)
        if "pictures.bin" in entries:
            request = read(*entries["pictures.bin"][:2])
            staged = json.loads((folder / "staged.json").read_text(encoding="utf-8"))
            if len(request) != 1 or not request[0] or hashlib.sha256(request).hexdigest() != staged.get("PICTURES.BIN"):
                raise ValueError("Picture sample request differs from staged settings")
            followup_pictures(entries, read, observations, output)
        if "eeframes.bin" in entries:
            request = read(*entries["eeframes.bin"][:2])
            staged = json.loads((folder / "staged.json").read_text(encoding="utf-8"))
            if hashlib.sha256(request).hexdigest() != staged.get("EEFRAMES.BIN"):
                raise ValueError("EE snapshot request differs from staged settings")
            for frame in filter(None, struct.unpack(">4I", request)):
                name = f"ee{frame:06d}.bin"
                if name not in entries:
                    observations.setdefault("missing_snapshots", []).append(frame)
                    continue
                try:
                    data = read(*entries[name][:2], limit=33 << 20)
                    info = snapshot_info(data, frame)
                except ValueError as exc:
                    observations.setdefault("snapshot_errors", {})[name] = str(exc)
                    continue
                observations.setdefault("ee_snapshots", {})[name] = info
                if output:
                    (output / name).write_bytes(data)
        summary = json.dumps(observations, indent=2)
        if output:
            (output / "runtrace.log").write_bytes(trace)
            (output / "staged.json").write_bytes((folder / "staged.json").read_bytes())
            (output / "observations.json").write_text(summary + "\n", encoding="utf-8")
            if picture:
                (output / "first.bmp").write_bytes(picture)
        print(summary if summary_only else trace.decode("utf-8", "replace"))
        recordings = {}
        if "iop-recordings" in entries:
            recordings["iop-recordings"] = entries["iop-recordings"][0]
        if "vu-recordings" in entries:
            for unit, (cluster, _, is_dir) in directory(entries["vu-recordings"][0]).items():
                if is_dir and unit in ("vu0-recordings", "vu1-recordings"):
                    recordings[f"vu-recordings/{unit}"] = cluster
        for name, cluster in recordings.items():
            for filename, (start, size, nested) in directory(cluster).items():
                if nested or not filename.endswith(".bin"):
                    continue
                data = read(start, size)
                if name == "iop-recordings":
                    if not re.fullmatch(r"iop-[0-9a-f]{8}-[0-9a-f]{16}\.bin", filename):
                        raise ValueError("Unexpected IOP recording name")
                    if not data.startswith(b"PS2WIOP1") or len(data) != 20 + (2 << 20):
                        raise ValueError("Invalid IOP snapshot")
                    version, pc, memory = struct.unpack_from("<III", data, 8)
                    if version != 1 or memory != 2 << 20 or pc != int(filename[4:12], 16):
                        raise ValueError("IOP snapshot header does not match its name or size")
                    print(f"Untranslated IOP instruction at 0x{pc:08X}")
                elif (not re.fullmatch(r"[0-9a-f]{16}_[0-9a-f]{4}\.bin", filename)
                      or len(data) != (4096 if "vu0" in name else 16384)):
                    raise ValueError("Invalid VU recording")
                print(name, filename, len(data), hashlib.sha256(data).hexdigest())
                if output:
                    target = output / name
                    target.mkdir(parents=True, exist_ok=True)
                    (target / filename).write_bytes(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    init = commands.add_parser("init", help="create a private scratch card with a verified PS2 disc copy")
    init.add_argument("folder", type=Path)
    init.add_argument("iso", type=Path)
    prepare = commands.add_parser("stage", help="reset the scratch card, discarding previous run output")
    prepare.add_argument("folder", type=Path)
    prepare.add_argument("build", type=Path)
    prepare.add_argument("--verify-disc", action="store_true", help="rehash the cached disc extent")
    prepare.add_argument("--input-profile", type=Path, help="title-specific controller JSON for this test")
    prepare.add_argument("--ee-frames", type=int, nargs="+", default=(),
                         help="private EE memory snapshots at up to four guest vertical blanks divisible by 16")
    prepare.add_argument("--picture-interval", type=int,
                         help="minimum copies between up to 16 extra nonuniform pictures (1 to 255)")
    prepare.add_argument("--press", action="append", nargs=3, metavar=("VBLANK", "BUTTON", "DURATION"),
                         help="add a synthetic primary button before mapping for 1..60 VBlanks, up to 8 times")
    test = commands.add_parser("run", help="run a freshly staged Wii DOL with a temporary Dolphin profile")
    test.add_argument("folder", type=Path)
    test.add_argument("build", type=Path)
    test.add_argument("--dolphin", type=Path, required=True)
    test.add_argument("--seconds", type=int, default=90)
    show = commands.add_parser("inspect", help="print the trace and optionally export recordings")
    show.add_argument("folder", type=Path)
    show.add_argument("--output", type=Path)
    show.add_argument("--summary", action="store_true", help="summarize the retained trace instead of printing it in full")
    compare = commands.add_parser("compare-loads", help="compare overlay reads in two private probe exports")
    compare.add_argument("folder", type=Path, help="earlier export")
    compare.add_argument("after", type=Path, help="later export")
    args = parser.parse_args()
    repo = Path(__file__).resolve().parents[1]
    try:
        if any(p and p.resolve().is_relative_to(repo) for p in
               (args.folder, getattr(args, "output", None), getattr(args, "after", None))):
            raise ValueError("Keep probe directories and recordings outside the source checkout")
        if args.command == "init":
            initialize(args.folder, args.iso)
        elif args.command == "compare-loads":
            print(json.dumps(compare_loads(args.folder, args.after), indent=2))
        else:
            lock = args.folder / ".probe-in-use"
            lock.touch(exist_ok=False)
            try:
                if args.command == "stage":
                    stage(args.folder, args.build, args.verify_disc, args.input_profile, args.ee_frames,
                          args.picture_interval, args.press)
                elif args.command == "run":
                    run(args.folder, args.build, args.dolphin, args.seconds)
                else:
                    inspect(args.folder, args.output, args.summary)
            finally:
                lock.unlink()
    except (OSError, ValueError, KeyError, struct.error) as exc:
        parser.exit(2, f"wii_probe: {exc}\n")


if __name__ == "__main__":
    main()
