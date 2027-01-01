#!/usr/bin/env python3
"""Reads a step census (wl/platform/stepcensus.h) against the program's ELF.

    step_census.py program.elf stepcensus-5000-code.bin [stepcensus-5000-data.bin] [options]

Code: the instructions a frame ran, the 32-byte lines they lie in (what the instruction cache must hold),
how many of a touched line's eight instructions ran (its density), by function and by group. Memory: the
lines the loads read and the stores wrote, by region.

  --group 'regex=name'   functions whose name matches go to the group (first match wins; repeatable)
  --groups file          the same, a line each
  --region 'name=start:bytes'   a named range of memory (hex; repeatable), e.g. the guest's RAM
  --top N                rows in the tables (40)
  --lines file           write "address mask" of every touched line (for a layout tool)
Several code files are summed as one stretch (a line counts once; instructions add up).
"""
import argparse, bisect, collections, re, struct, subprocess, sys

NM = "/opt/devkitpro/devkitPPC/bin/powerpc-eabi-nm"
READELF = "/opt/devkitpro/devkitPPC/bin/powerpc-eabi-readelf"


def symbols(elf):
    code, data = [], []
    out = subprocess.run([NM, "-S", "-n", elf], capture_output=True, text=True).stdout
    for line in out.splitlines():
        p = line.split()
        if len(p) < 4:
            continue
        row = (int(p[0], 16), int(p[1], 16), p[3])
        (code if p[2] in "tTwW" else data).append(row)
    return code, data


def sections(elf):
    rows = []
    out = subprocess.run([READELF, "-S", "-W", elf], capture_output=True, text=True).stdout
    for line in out.splitlines():
        m = re.match(r"\s*\[\s*\d+\]\s+(\S+)\s+\S+\s+([0-9a-f]{8})\s+[0-9a-f]+\s+([0-9a-f]+)", line)
        if m and int(m.group(2), 16) >= 0x80000000:
            rows.append((int(m.group(2), 16), int(m.group(3), 16), m.group(1)))
    return sorted(rows)


class Finder:
    def __init__(self, rows):
        self.rows = sorted(rows)
        self.starts = [r[0] for r in self.rows]

    def at(self, address):
        i = bisect.bisect_right(self.starts, address) - 1
        if i >= 0:
            start, size, name = self.rows[i]
            if address < start + max(size, 1):
                return name
        return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("elf")
    ap.add_argument("files", nargs="+")
    ap.add_argument("--group", action="append", default=[])
    ap.add_argument("--groups")
    ap.add_argument("--region", action="append", default=[])
    ap.add_argument("--top", type=int, default=40)
    ap.add_argument("--lines")
    args = ap.parse_args()

    groups = list(args.group)
    if args.groups:
        groups += [l.strip() for l in open(args.groups) if l.strip() and not l.startswith("#")]
    groups = [(re.compile(g.rsplit("=", 1)[0]), g.rsplit("=", 1)[1]) for g in groups]

    def group_of(name):
        for rx, g in groups:
            if rx.search(name):
                return g
        return "other"

    code_syms, data_syms = symbols(args.elf)
    code_at = Finder(code_syms)
    secs = sections(args.elf)

    mask = collections.Counter()  # line address -> bits
    count = collections.Counter()  # 256-byte part's address -> instructions run
    first1, first2 = collections.Counter(), collections.Counter()  # -> lines of MEM1 / MEM2 first touched from it
    read, wrote = set(), set()
    frames = 0
    for path in args.files:
        blob = open(path, "rb").read()
        if path.endswith("-data.bin") or (len(blob) % 264 != 0 and len(blob) % 40 == 0):
            for off in range(0, len(blob), 40):
                page, _ = struct.unpack_from(">II", blob, off)
                for k in range(128):
                    if blob[off + 8 + (k >> 3)] >> (k & 7) & 1:
                        read.add((page << 12) + k * 32)
                    if blob[off + 24 + (k >> 3)] >> (k & 7) & 1:
                        wrote.add((page << 12) + k * 32)
        else:
            frames += 1
            for off in range(0, len(blob), 264):
                page, _ = struct.unpack_from(">II", blob, off)
                for k in range(128):
                    if blob[off + 8 + k]:
                        mask[(page << 12) + k * 32] |= blob[off + 8 + k]
                for k, n in enumerate(struct.unpack_from(">16I", blob, off + 136)):
                    if n:
                        count[(page << 12) + k * 256] += n
                for k, n in enumerate(struct.unpack_from(">32H", blob, off + 200)):
                    if n:
                        (first1 if k < 16 else first2)[(page << 12) + (k & 15) * 256] += n

    # by function: lines (a line shared by two functions counts for each a fraction), distinct instructions, runs
    f_lines, f_distinct, f_runs = collections.Counter(), collections.Counter(), collections.Counter()
    f_first1, f_first2 = collections.Counter(), collections.Counter()
    chunk_parts = collections.defaultdict(collections.Counter)
    for line, bits in mask.items():
        names = collections.Counter()
        for k in range(8):
            if bits >> k & 1:
                names[code_at.at(line + 4 * k) or "(no symbol)"] += 1
        for name, n in names.items():
            f_lines[name] += n / sum(names.values())
            f_distinct[name] += n
            chunk_parts[line & ~255][name] += n
    for counts, into in ((count, f_runs), (first1, f_first1), (first2, f_first2)):
        for chunk, n in counts.items():
            parts = chunk_parts.get(chunk)
            if not parts:
                into["(no symbol)"] += n
                continue
            total = sum(parts.values())
            for name, k in parts.items():
                into[name] += n * k / total
    lines = len(mask)
    distinct = sum(bin(b).count("1") for b in mask.values())
    runs = sum(count.values())
    if lines:
        print("code: %d frames, %.0f instructions run a frame; %d lines touched (%.0f KB), %d instructions of theirs ran (%.0f%% of the lines' room)"
              % (frames, runs / max(frames, 1), lines, lines * 32 / 1024, distinct, 100.0 * distinct / (lines * 8)))
        by_sec = collections.Counter()
        sec_at = Finder(secs)
        for line in mask:
            by_sec[sec_at.at(line) or "?"] += 1
        print("  by section: " + ", ".join("%s %d lines" % kv for kv in by_sec.most_common(6)))
        g_lines, g_distinct, g_runs = collections.Counter(), collections.Counter(), collections.Counter()
        g_first1, g_first2 = collections.Counter(), collections.Counter()
        for name in f_lines:
            g = group_of(name)
            g_lines[g] += f_lines[name]
            g_distinct[g] += f_distinct[name]
            g_runs[g] += f_runs[name]
            g_first1[g] += f_first1[name]
            g_first2[g] += f_first2[name]
        fr = max(frames, 1)
        print("\n  (memory first touched: lines of MEM1 / MEM2 a frame that this code was the first to load or store)")
        print("  %-28s %9s %7s %8s %12s %6s %9s %9s" % ("group", "lines", "KB", "density", "instr/frame", "share", "MEM1 1st", "MEM2 1st"))
        for g, n in g_lines.most_common():
            print("  %-28s %9.0f %7.0f %7.0f%% %12.0f %5.1f%% %9.0f %9.0f" % (g, n, n * 32 / 1024, 100.0 * g_distinct[g] / (n * 8), g_runs[g] / fr, 100.0 * g_runs[g] / max(runs, 1), g_first1[g] / fr, g_first2[g] / fr))
        print("\n  top functions by lines of MEM2 first touched a frame (then MEM1)")
        for name, n in f_first2.most_common(args.top):
            print("  %9.0f %9.0f %12.0f instr  %s" % (n / fr, f_first1[name] / fr, f_runs[name] / fr, name[:110]))
        print("\n  top functions by lines touched")
        print("  %9s %8s %12s  %s" % ("lines", "density", "instr/frame", "function"))
        for name, n in f_lines.most_common(args.top):
            print("  %9.0f %7.0f%% %12.0f  %s" % (n, 100.0 * f_distinct[name] / (n * 8), f_runs[name] / max(frames, 1), name[:110]))
        print("\n  top functions by instructions run")
        for name, n in f_runs.most_common(args.top):
            print("  %12.0f %5.1f%% %7.0f lines  %s" % (n / max(frames, 1), 100.0 * n / max(runs, 1), f_lines[name], name[:110]))
        if args.lines:
            with open(args.lines, "w") as out:
                for line in sorted(mask):
                    out.write("%08x %02x\n" % (line, mask[line]))

    if read or wrote:
        regions = []
        for r in args.region:
            name, span = r.split("=")
            start, size = span.split(":")
            regions.append((int(start, 16), int(size, 16), name))
        region_at = Finder(regions)
        data_at = Finder([s for s in data_syms if s[1] >= 4096])
        sec_at = Finder(secs)

        def where(a):
            r = region_at.at(a)
            if r:
                return r
            s = data_at.at(a)
            if s:
                return "object " + s[:60]
            s = sec_at.at(a)
            if s:
                return "section " + s
            return "%s %08x+1M" % ("MEM1" if a < 0x90000000 else "MEM2", a & ~0xFFFFF)

        both = read | wrote
        only_w = wrote - read
        print("\nmemory: %d lines touched (%.0f KB): %d read, %d written, %d written and never read; MEM1 %d lines, MEM2 %d"
              % (len(both), len(both) * 32 / 1024, len(read), len(wrote), len(only_w), sum(1 for a in both if a < 0x90000000), sum(1 for a in both if a >= 0x90000000)))
        by = collections.Counter(); by_r = collections.Counter(); by_w = collections.Counter()
        for a in both:
            w = where(a)
            by[w] += 1
            if a in read: by_r[w] += 1
            if a in only_w: by_w[w] += 1
        print("  %8s %7s %8s %10s  %s" % ("lines", "KB", "read", "write-only", "where"))
        for w, n in by.most_common(args.top):
            print("  %8d %7.0f %8d %10d  %s" % (n, n * 32 / 1024, by_r[w], by_w[w], w))


if __name__ == "__main__":
    main()
