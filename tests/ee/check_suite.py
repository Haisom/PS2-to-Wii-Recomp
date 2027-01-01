#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Checks a run of the R5900 conformance program.

  check_suite.py --elf suite.elf --slots slots.json --dump ram.bin [--other other.bin]
                 [--expect-fail known.txt] [--runner ps2check [--emulator qemu-ppc]]

With --runner the program is run first, from a disc image made of it (PS2_DUMP=<dump>); afterwards only the results area
is kept, as <dump>.slots (--keep-dump keeps the whole dump). The dump's first 32 MB are
EE RAM (runtime/src/system.cpp writes RAM at exit). Each 16-byte result slot is
compared with the reference model (r5900_model.py); --other compares two dumps
(x86 against ppc-be) slot by slot. --expect-fail names slots known to fail (one per
line, '#' comments): they are reported but do not fail the check, and one that passes
is reported as fixed. Exit status 0 when every other slot matches.
"""
import argparse
import json
import os
import struct
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import r5900_model  # noqa: E402

MKISO = Path(__file__).resolve().parents[2] / 'wii/tools/mkiso.py'

RAM = 32 << 20


def slot_bytes(ram, base, n):
    return [bytes(ram[base + 16 + 16 * i: base + 32 + 16 * i]) for i in range(n)]


def read_dump(path, base, n):
    """EE RAM from a PS2_DUMP file, or a .slots file this script wrote (the results area only)."""
    data = Path(path).read_bytes()
    if len(data) >= RAM:
        return data[:RAM]
    if len(data) != 16 + 16 * n:
        raise SystemExit(f'{path}: {len(data)} bytes, neither EE RAM nor this suite\'s results')
    return bytes(base) + data


def hexs(b):
    return ' '.join(b[i:i + 8][::-1].hex() for i in (8, 0))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--elf', type=Path, required=True)
    ap.add_argument('--slots', type=Path, required=True)
    ap.add_argument('--dump', type=Path, required=True)
    ap.add_argument('--other', type=Path)
    ap.add_argument('--other-if-present', type=Path, help='--other, when that file exists')
    ap.add_argument('--expect-fail', type=Path)
    ap.add_argument('--groups', help='run these groups only (comma-separated): a copy of the ELF '
                    'with the group mask patched, next to the dump; none runs no group)')
    ap.add_argument('--runner')
    ap.add_argument('--emulator')
    ap.add_argument('--timeout', type=int, default=300)
    ap.add_argument('--quiet', action='store_true')
    ap.add_argument('--keep-dump', action='store_true', help='keep the whole dump (else <dump>.slots only)')
    args = ap.parse_args()
    if args.other_if_present:
        if args.other_if_present.exists():
            args.other = args.other_if_present
        else:
            print(f'no {args.other_if_present}: x86 and this run not compared')
    meta = json.loads(args.slots.read_text())
    names = meta['slots']
    base = meta['results'] & 0x1FFFFFFF
    if args.groups:
        want_groups = [g for g in args.groups.split(',') if g != 'none']
        mask = sum(1 << meta['groups'].index(g) for g in want_groups)
        data = bytearray(args.elf.read_bytes())
        entry, phoff = struct.unpack_from('<II', data, 24)
        for i in range(struct.unpack_from('<H', data, 44)[0]):
            _, off, vaddr = struct.unpack_from('<III', data, phoff + 32 * i)
            if vaddr == meta['pool']:
                struct.pack_into('<I', data, off, mask)
        args.elf = args.dump.with_name(args.dump.stem + '.elf')
        args.elf.write_bytes(data)
        print(f'groups {args.groups} only (mask {mask:#x})')

    if args.runner:
        iso = args.dump.with_suffix('.iso')
        subprocess.run([sys.executable, str(MKISO), str(iso), str(args.elf)], check=True, capture_output=True)
        cmd = ([args.emulator] if args.emulator else []) + [args.runner, '--disc', str(iso), '--frames', '30']
        env = dict(os.environ, PS2_DUMP=str(args.dump), PS2_ONE_THREAD='1')
        args.dump.unlink(missing_ok=True)
        try:
            r = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=args.timeout)
        except subprocess.TimeoutExpired:
            print(f'runner did not exit within {args.timeout} s (did the program start?)')
            return 1
        tail = (r.stderr or '').strip().splitlines()[-2:]
        print('runner:', ' | '.join(tail))
        if not args.dump.exists():
            print('no dump written')
            return 1

    model = r5900_model.run_elf(args.elf)
    want = slot_bytes(model.mem, base, len(names))
    ram = read_dump(args.dump, base, len(names))
    if len(Path(args.dump).read_bytes()) >= RAM and not args.keep_dump:
        # keep the results area only (a dump is 36 MB): <dump>.slots, comparable with --other
        args.dump.with_suffix('.slots').write_bytes(ram[base:base + 16 + 16 * len(names)])
        args.dump.unlink()
    got = slot_bytes(ram, base, len(names))
    known = set()
    if args.expect_fail and args.expect_fail.exists():
        for line in args.expect_fail.read_text().splitlines():
            line = line.split('#', 1)[0].strip()
            if line:
                known.add(line)

    progress = int.from_bytes(ram[base:base + 4], 'little')
    done = int.from_bytes(ram[base + 4:base + 8], 'little') == meta['done_magic']
    print(f'groups finished {progress}/{len(meta["groups"])}{"" if done else " (program did not finish)"}')

    bad, expected_bad, fixed = [], [], []
    for name, w, g in zip(names, want, got):
        if w != g:
            (expected_bad if name in known else bad).append((name, w, g))
        elif name in known:
            fixed.append(name)
    failed_ops = sorted({n.split('/', 1)[1].split('#', 1)[0] for n, _, _ in bad})
    for name, w, g in bad if not args.quiet else bad[:40]:
        print(f'FAIL {name}: want {hexs(w)} got {hexs(g)}')
    for name, w, g in expected_bad:
        print(f'known {name}: want {hexs(w)} got {hexs(g)}')
    for name in fixed:
        print(f'FIXED (listed as known) {name}')
    print(f'model: {len(names) - len(bad) - len(expected_bad)}/{len(names)} slots pass, '
          f'{len(bad)} fail, {len(expected_bad)} known; failing: {", ".join(failed_ops) or "none"}')
    status = 0 if not bad and done else 1

    if args.other:
        other = slot_bytes(read_dump(args.other, base, len(names)), base, len(names))
        diff = [(n, a, b) for n, a, b in zip(names, got, other) if a != b]
        for name, a, b in diff:
            print(f'DIFF {name}: {args.dump.name} {hexs(a)} {args.other.name} {hexs(b)}')
        print(f'dumps: {len(names) - len(diff)}/{len(names)} slots equal')
        status |= 1 if diff else 0
    return status


if __name__ == '__main__':
    sys.exit(main())
