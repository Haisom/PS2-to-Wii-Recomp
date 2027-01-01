#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A PS2 disc image for the Wii's SD card (FAT32: no file of 4 GB or more).

  split <iso> <outdir> [--piece 1G] [--name disc]
      <outdir>/<name>.000, .001, ...: pieces of one size (the last shorter), checked against the
      image by SHA-1 once written. ps2/host/disc (wl_ps2_disc_open) reads them by the prefix.
  pack <iso> <trace> <out>
      a subset pack: only the sector ranges a read trace lists (PS2_DISC_TRACE's "<first> <count>"
      lines, any order, overlapping or not), with an index; it answers for the whole disc's size and
      a read outside it fails naming the sector. Checked against the image once written.
  info <path or prefix> [--ranges]
      what a file or a set of pieces holds: an ISO (its size, its volume name) or a pack (ranges, sectors).

The pack's layout is wl_ps2_disc.h's (little-endian, version 1): a 64-byte header ("WLPS2PAK", u32
version, u32 sector size, u64 disc bytes, u32 ranges, u32 0, u64 index offset, u64 data offset), the
index (per range u32 first sector, u32 sectors, u64 data offset), then the data from a sector boundary.
Everything read from a file is bounded: counts are checked against the file's size before anything is
allocated from them.
"""
import argparse
import hashlib
import os
import struct
import sys

SECTOR = 2048
MAGIC = b"WLPS2PAK"
VERSION = 1
HEADER = 64
ENTRY = 16
FAT32_MAX = (1 << 32) - 1
MAX_PIECES = 1000
CHUNK = 8 << 20
MAX_TRACE_LINE = 200


class DiscError(Exception):
    pass


def parse_size(text):
    units = {"K": 1 << 10, "M": 1 << 20, "G": 1 << 30}
    t = text.strip().upper().rstrip("B")
    mult = 1
    if t and t[-1] in units:
        mult = units[t[-1]]
        t = t[:-1]
    try:
        value = int(t) * mult
    except ValueError:
        raise DiscError(f"not a size: {text}")
    if value <= 0:
        raise DiscError(f"not a size: {text}")
    return value


class Stored:
    """Bytes in one file or in pieces <prefix>.000, ...: equal sizes, the last no larger, none empty."""

    def __init__(self, path):
        if os.path.isfile(path):
            self.paths = [path]
        else:
            self.paths = []
            while len(self.paths) < MAX_PIECES and os.path.isfile(f"{path}.{len(self.paths):03d}"):
                self.paths.append(f"{path}.{len(self.paths):03d}")
            if not self.paths:
                raise DiscError(f"{path}: neither a file nor {path}.000")
            if len(self.paths) == MAX_PIECES and os.path.exists(f"{path}.{MAX_PIECES:03d}"):
                raise DiscError(f"{path}: more than {MAX_PIECES} pieces")
        self.sizes = [os.path.getsize(p) for p in self.paths]
        first = self.sizes[0]
        for i, s in enumerate(self.sizes):
            if s == 0:
                raise DiscError(f"{self.paths[i]}: empty")
            if i > 0 and (self.sizes[i - 1] != first or s > first):
                raise DiscError(f"{self.paths[i]}: pieces of unequal size")
        self.piece = first
        self.size = sum(self.sizes)
        self.files = {}

    def read(self, offset, size):
        if offset < 0 or size < 0 or offset + size > self.size:
            raise DiscError(f"read of {size} bytes at {offset} past the end ({self.size})")
        out = bytearray()
        while size > 0:
            i = min(offset // self.piece, len(self.paths) - 1)
            within = offset - i * self.piece
            n = min(size, self.sizes[i] - within)
            f = self.files.get(i)
            if f is None:
                f = self.files[i] = open(self.paths[i], "rb")
            f.seek(within)
            data = f.read(n)
            if len(data) != n:
                raise DiscError(f"{self.paths[i]}: short read")
            out += data
            offset += n
            size -= n
        return bytes(out)

    def close(self):
        for f in self.files.values():
            f.close()
        self.files = {}


def read_pack_index(st):
    """The pack's header and ranges [(first, count, data)], checked as wl_ps2_disc.c checks them."""
    h = st.read(0, HEADER)
    if h[:8] != MAGIC:
        return None
    version, sector, disc, count, _, index, data = struct.unpack_from("<IIQIIQQ", h, 8)
    if version != VERSION:
        raise DiscError(f"pack version {version}, not {VERSION}")
    if (sector != SECTOR or disc == 0 or disc % SECTOR or disc // SECTOR > 0xFFFFFFFF or index < HEADER
            or index > st.size or count > (st.size - index) // ENTRY or data > st.size):
        raise DiscError("bad pack header")
    raw = st.read(index, count * ENTRY)
    ranges = []
    nxt = 0
    for i in range(count):
        first, n, at = struct.unpack_from("<IIQ", raw, i * ENTRY)
        if n == 0 or first < nxt or first + n > disc // SECTOR or at < data or at + n * SECTOR > st.size:
            raise DiscError(f"bad pack range {i} (sector {first}, {n} sectors)")
        nxt = first + n
        ranges.append((first, n, at))
    return disc, ranges


def read_trace(path, disc_sectors):
    """A trace's ranges, sorted and merged. Lines "<first> <count>"; '#' starts a comment."""
    runs = []
    with open(path, "r", encoding="ascii", errors="replace") as f:
        for number, line in enumerate(f, 1):
            if len(line) > MAX_TRACE_LINE:
                raise DiscError(f"{path}:{number}: line too long")
            line = line.split("#", 1)[0].split()
            if not line:
                continue
            if len(line) != 2:
                raise DiscError(f"{path}:{number}: not '<first> <count>'")
            try:
                first, count = int(line[0], 0), int(line[1], 0)
            except ValueError:
                raise DiscError(f"{path}:{number}: not numbers")
            if first < 0 or count <= 0 or first + count > disc_sectors:
                raise DiscError(f"{path}:{number}: sectors {first}+{count} outside the disc ({disc_sectors})")
            runs.append((first, first + count))
    runs.sort()
    merged = []
    for a, b in runs:
        if merged and a <= merged[-1][1]:
            merged[-1][1] = max(merged[-1][1], b)
        else:
            merged.append([a, b])
    return [(a, b - a) for a, b in merged]


def cmd_split(args):
    piece = parse_size(args.piece)
    if piece > FAT32_MAX:
        raise DiscError("a piece of 4 GB or more does not fit FAT32")
    src = Stored(args.iso)
    if len(src.paths) != 1:
        raise DiscError(f"{args.iso}: not one file")
    count = (src.size + piece - 1) // piece
    if count > MAX_PIECES:
        raise DiscError(f"{count} pieces: more than {MAX_PIECES}")
    name = args.name or os.path.splitext(os.path.basename(args.iso))[0]
    os.makedirs(args.outdir, exist_ok=True)
    prefix = os.path.join(args.outdir, name)
    whole = hashlib.sha1()
    for i in range(count):
        start = i * piece
        end = min(src.size, start + piece)
        with open(f"{prefix}.{i:03d}", "wb") as out:
            at = start
            while at < end:
                data = src.read(at, min(CHUNK, end - at))
                whole.update(data)
                out.write(data)
                at += len(data)
    src.close()
    # the check: the pieces read back as one, against the image's hash
    back = Stored(prefix)
    if back.size != src.size or len(back.paths) != count:
        raise DiscError("the pieces' sizes do not add up to the image")
    again = hashlib.sha1()
    at = 0
    while at < back.size:
        n = min(CHUNK, back.size - at)
        again.update(back.read(at, n))
        at += n
    back.close()
    if again.hexdigest() != whole.hexdigest():
        raise DiscError("the pieces differ from the image")
    print(f"{prefix}.000..{count - 1:03d}: {count} pieces of {piece} bytes, {src.size} bytes, sha1 {whole.hexdigest()}")
    return 0


def cmd_pack(args):
    src = Stored(args.iso)
    if read_pack_index(src) is not None:
        raise DiscError(f"{args.iso} is a pack already")
    if src.size % SECTOR:
        raise DiscError(f"{args.iso}: {src.size} bytes is not whole sectors")
    ranges = read_trace(args.trace, src.size // SECTOR)
    index = HEADER
    data = (index + len(ranges) * ENTRY + SECTOR - 1) // SECTOR * SECTOR
    entries = []
    at = data
    for first, count in ranges:
        entries.append((first, count, at))
        at += count * SECTOR
    if at > FAT32_MAX:
        print(f"warning: the pack is {at} bytes: over FAT32's limit, split it", file=sys.stderr)
    header = MAGIC + struct.pack("<IIQIIQQ", VERSION, SECTOR, src.size, len(ranges), 0, index, data)
    header += bytes(HEADER - len(header))
    want = hashlib.sha1()
    with open(args.out, "wb") as out:
        out.write(header)
        for e in entries:
            out.write(struct.pack("<IIQ", *e))
        out.write(bytes(data - index - len(entries) * ENTRY))
        for first, count, _ in entries:
            pos = first * SECTOR
            end = pos + count * SECTOR
            while pos < end:
                chunk = src.read(pos, min(CHUNK, end - pos))
                want.update(chunk)
                out.write(chunk)
                pos += len(chunk)
    # the check: the pack read back through its own index, against the image's sectors
    back = Stored(args.out)
    disc, got_ranges = read_pack_index(back)
    got = hashlib.sha1()
    for first, count, off in got_ranges:
        pos = 0
        while pos < count * SECTOR:
            n = min(CHUNK, count * SECTOR - pos)
            got.update(back.read(off + pos, n))
            pos += n
    back.close()
    src.close()
    if disc != src.size or [r[:2] for r in got_ranges] != ranges or got.hexdigest() != want.hexdigest():
        raise DiscError("the pack differs from the image")
    sectors = sum(c for _, c in ranges)
    print(f"{args.out}: {len(ranges)} ranges, {sectors} of {src.size // SECTOR} sectors, {at} bytes")
    return 0


def cmd_info(args):
    st = Stored(args.path)
    try:
        pack = read_pack_index(st) if st.size >= HEADER else None
        where = f"{len(st.paths)} piece(s)" if len(st.paths) > 1 or st.paths[0] != args.path else "one file"
        if pack is not None:
            disc, ranges = pack
            sectors = sum(r[1] for r in ranges)
            print(f"pack: {where}, {st.size} bytes; disc {disc} bytes ({disc // SECTOR} sectors); "
                  f"{len(ranges)} ranges, {sectors} sectors held")
            if args.ranges:
                for first, count, at in ranges:
                    print(f"  {first} {count}  @ {at}")
        else:
            volume = ""
            if st.size >= 17 * SECTOR:
                pvd = st.read(16 * SECTOR, SECTOR)
                if pvd[:6] == b"\x01CD001":
                    volume = pvd[40:72].decode("ascii", "replace").strip()
            print(f"iso: {where}, {st.size} bytes ({st.size // SECTOR} sectors)"
                  + (f", volume '{volume}'" if volume else ""))
    finally:
        st.close()
    return 0


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("split")
    s.add_argument("iso")
    s.add_argument("outdir")
    s.add_argument("--piece", default="1G")
    s.add_argument("--name")
    s.set_defaults(fn=cmd_split)
    k = sub.add_parser("pack")
    k.add_argument("iso")
    k.add_argument("trace")
    k.add_argument("out")
    k.set_defaults(fn=cmd_pack)
    i = sub.add_parser("info")
    i.add_argument("path")
    i.add_argument("--ranges", action="store_true")
    i.set_defaults(fn=cmd_info)
    args = p.parse_args(argv)
    try:
        return args.fn(args)
    except (DiscError, OSError) as e:
        print(f"ps2_disc: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
