#!/usr/bin/env python3
"""explore.py - translate a game's code by running it: what a run finds missing goes into the next translation.

    explore.py <boot program> --disc <game.iso> --work <folder> [--rounds 12] [--frames 3600]
               [--pnach <patch file> [--pnach-section <name>]] [--cmake=-DNAME=VALUE ...] [-- <more for ps2check: --press 400:start ...>]

Each round builds ps2check with the code translated so far and runs the game for the frames asked for. Kept in the
folder, and taken into the next round:

    entries.txt   addresses the game called that the translator had not found (addresses, or <image>:<offset>)
    overlays/     images of memory the game unpacks or loads code into (windows.py)
    vu0/, vu1/    vector programs it sent that had no translation
    busy.txt      how often the runs were seen in each unit of the translation
    explore.log   the last run's output

With --pnach the program is translated with a PCSX2 patch file's changes in it (pnach.py), and patches.txt beside entries.txt is
what the runner's --patches takes.

It ends when a run needs nothing new, or after --rounds, and then tunes the translation for the Wii (--no-tune leaves it out):

  * The units the runs were busiest in go to generated/hot_units.txt. The Wii's build makes those for speed, the others small.
  * Status flags of the vector sums are worked out only where the game's main code reads them (eerecomp --vu0-flags-readers),
    which a fast form of those sums needs. Only when no recorded VU0 program reads flags.

The run is then repeated, and has to leave the same pictures and the same memory: what changes them is taken back. Busy means busy
on this machine, in what was run: let the runs reach the scenes that matter.

generated/ is then what -DPS2_GENERATED takes. What a run does not
reach stays unknown: play further in (--press, --load-state) and run it again on the same folder.

It needs the translators (--eerecomp, --vurecomp; built with CMake from tools/), CMake, Ninja and a C++ compiler. The folder
holds the game's code: keep it outside Git. The loop is port.sh's of ps2-native-recomp.
--frames counts from the game's start, so with --load-state it has to lie behind the state's own frame.
"""
import argparse
import bisect
import collections
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WINDOWS = Path(__file__).resolve().with_name('windows.py')
PNACH = Path(__file__).resolve().with_name('pnach.py')
CLOCK = '1104537600'  # (the PS2's clock in every run, 1 January 2005: games keep the time in memory, and the runs are compared)


def token(text):
    """An entry as it is kept: <image>:<hex> or <hex>, without leading zeros."""
    image, colon, at = text.rpartition(':')
    return f'{image}{colon}{int(at, 16):x}'


def tokens(path):
    if not path.exists():
        return []
    lines = (line.split('#', 1)[0] for line in path.read_text().splitlines())
    return [token(t) for line in lines for t in line.split()]


def call(command, log, **more):
    with open(log, 'a') as out:
        done = subprocess.run([str(c) for c in command], stdout=out, stderr=subprocess.STDOUT, **more)
    if done.returncode:
        lines = Path(log).read_text(errors='replace').splitlines()
        tail = '\n'.join([line for line in lines if 'error' in line.lower()][:12] or lines[-12:])
        raise SystemExit(f'{tail}\nexplore.py: {Path(str(command[0])).name} failed (all of it in {log})')


def patch(a, work):
    """The program with the patch files' changes in it, the list for the runner, and what the translator switches by a variable."""
    patched, listed, toggles = work / 'patched.elf', work / 'patches.txt', work / 'toggles.txt'
    toggles.unlink(missing_ok=True)
    chosen = [x for name in a.pnach_section for x in ('--section', name)]
    done = subprocess.run([sys.executable, str(PNACH), 'apply', str(a.program), str(patched), str(listed), *chosen, *map(str, a.pnach)],
                          capture_output=True, text=True)
    if done.returncode:
        raise SystemExit(done.stderr.strip())
    print(done.stdout.strip())
    a.program = patched
    a.more = ['--patches', str(listed), *a.more]
    a.toggles = ['--toggles', toggles] if toggles.exists() else []


def translate(a, work, log, hot=(), flags_by_readers=False):
    generated = work / 'generated'
    listed = generated / 'hot_units.txt'
    tuned = []
    if flags_by_readers:
        tuned.append('--vu0-flags-readers')
    if hot:
        (work / 'held.txt').write_text(''.join(u + '\n' for u in hot))
        tuned += ['--held-units', work / 'held.txt']
    call([a.eerecomp, a.program, '--entries', work / 'entries.txt', '--overlays', work / 'overlays', *a.toggles, *tuned, '--out', generated], log)
    call([a.vurecomp, work / 'vu1', generated, '--vu0-dir', work / 'vu0', *([] if a.exact else ['--fast'])], log)
    if hot:
        listed.write_text(''.join(u + '\n' for u in hot))
    else:
        listed.unlink(missing_ok=True)


def reads_flags(program):
    """Whether a vector program (a unit's code memory) may look at the MAC or status flags: FSEQ, FSSET, FSAND, FSOR, FMEQ, FMAND,
    FMOR anywhere in it, run or not. An instruction pair is the lower word, then the upper one, whose top bit makes the lower a number."""
    return any(not upper >> 31 and lower >> 25 in (0x14, 0x15, 0x16, 0x17, 0x18, 0x1A, 0x1B)
               for lower, upper in struct.iter_unpack('<II', program[:len(program) & ~7]))


def unit_of(symbol):
    """The unit of a translation a function's (mangled) name belongs to, or None."""
    m = re.match(r'_ZN3gen\d+(\w*unit_[0-9A-F]{4})E', symbol)
    return m and m.group(1)


def count_units(symbols, samples):
    """How many samples (distances from main) lie in each unit: symbols is what nm -n prints."""
    at = [(int(m.group(1), 16), m.group(2)) for m in re.finditer(r'^([0-9a-f]+) [tTwW] (\S+)$', symbols, re.M)]
    main = next((address for address, name in at if name == 'main'), None)
    found = collections.Counter()
    if main is None:
        return found
    starts = [address for address, _ in at]
    for sample in samples:
        i = bisect.bisect_right(starts, main + sample) - 1
        unit = unit_of(at[i][1]) if i >= 0 else None
        if unit:
            found[unit] += 1
    return found


def busiest(counts, percent):
    """The units that hold percent of the samples, the busiest first."""
    want, have, chosen = sum(counts.values()) * percent / 100.0, 0, []
    for unit, n in sorted(counts.items(), key=lambda c: (-c[1], c[0])):
        if have >= want:
            break
        chosen.append(unit)
        have += n
    return chosen


def busy_units(a, work, runner):
    """The busy units of all runs on this folder so far, this last one's among them."""
    kept, counts = work / 'busy.txt', collections.Counter()
    if kept.exists():
        for line in kept.read_text().splitlines():
            n, unit = line.split()
            counts[unit] += int(n)
    nm = shutil.which('nm')
    samples = work / 'samples.txt'
    if samples.exists() and nm:
        symbols = subprocess.run([nm, '-n', str(runner)], capture_output=True, text=True).stdout
        counts += count_units(symbols, map(int, samples.read_text().split()))
    there = {f.stem for f in (work / 'generated').glob('*.cpp')}
    counts = collections.Counter({u: n for u, n in counts.items() if u in there})
    kept.write_text(''.join(f'{n} {u}\n' for u, n in counts.most_common()))
    return busiest(counts, a.busy)


def same_run(one, other):
    """Whether two runs left the same memory and the same pictures."""
    if not (one / 'ram.bin').exists() or not (other / 'ram.bin').exists():
        return False
    names = sorted(f.name for f in (one / 'frames').iterdir())
    return (names == sorted(f.name for f in (other / 'frames').iterdir())
            and all((one / n).read_bytes() == (other / n).read_bytes() for n in ('ram.bin', *(f'frames/{n}' for n in names))))


def tune(a, work, runner, log):
    """The translation made for the Wii's speed, if the run is the same with it. Prints what was done."""
    hot = busy_units(a, work, runner)
    readers = [p.name for p in sorted((work / 'vu0').glob('*.bin')) if reads_flags(p.read_bytes())]
    ways = [(hot, True)] if not readers else []
    ways += [(hot, False)] if hot else []
    before, after = work / 'before', work / 'after'
    shutil.rmtree(before, ignore_errors=True)
    (work / 'last').rename(before)
    try:
        for units, flags in ways:
            translate(a, work, log, units, flags)
            ended, new, captured = run(a, work, build(a, work, log))
            shutil.rmtree(after, ignore_errors=True)
            (work / 'last').rename(after)
            if ended == 'ran to the end' and not new and not captured and same_run(before, after):
                print(f'tuned: {len(units)} busy units, vector flags {"only where they are read" if flags else "everywhere"}'
                      + (f' ({len(readers)} VU0 programs may read them)' if readers else '') + '; the run is the same', flush=True)
                return
            print(f'tuning taken back ({len(units)} busy units, vector flags {"only where they are read" if flags else "everywhere"}): the run differs', flush=True)
        if ways:
            translate(a, work, log)
            build(a, work, log)
        print('not tuned', flush=True)
    finally:
        for folder in (before, after):
            shutil.rmtree(folder, ignore_errors=True)


def build(a, work, log):
    folder = a.build.resolve() if a.build else work / 'build'
    call(['cmake', '-S', ROOT / 'wii', '-B', folder, '-G', 'Ninja', f'-DPS2_GENERATED={work / "generated"}', *a.cmake], log)
    call(['cmake', '--build', folder, '--target', 'ps2check', *(['-j', a.jobs] if a.jobs else [])], log)
    return folder / 'ps2check'


def run(a, work, runner):
    """One run: (how it ended, new entries, new images, vector programs)."""
    last = work / 'last'  # (what two runs are compared by)
    shutil.rmtree(last, ignore_errors=True)
    (last / 'frames').mkdir(parents=True)
    misses, dump, samples, log = work / 'misses.txt', last / 'ram.bin', work / 'samples.txt', work / 'explore.log'
    for old in (misses, samples):
        old.unlink(missing_ok=True)
    env = dict(os.environ, PS2_DUMP=str(dump), PS2_PC_SAMPLES=str(samples), PS2_VU_RECORD=str(work / 'vu1'), PS2_VU0_RECORD=str(work / 'vu0'))
    with open(log, 'w') as out:
        code = subprocess.run([*a.emulator.split(), str(runner), '--disc', str(a.disc), '--frames', str(a.frames), '--misses', str(misses), '--clock', CLOCK,
                               '--frames-dir', str(last / 'frames'), '--frame-every', '30', *a.more], env=env,
                              stdout=out, stderr=subprocess.STDOUT).returncode
    captured = 0
    if dump.exists():
        r = subprocess.run([sys.executable, str(WINDOWS), 'capture', str(a.program), str(dump), str(work / 'overlays'), str(misses)],
                           check=True, capture_output=True, text=True)
        captured = sum(line.startswith('captured') for line in r.stdout.splitlines())
    known = set(tokens(work / 'entries.txt'))
    new = sorted(set(tokens(misses)) - known)
    with open(work / 'entries.txt', 'a', newline='\n') as out:
        out.writelines(t + '\n' for t in new)
    subprocess.run([sys.executable, str(WINDOWS), 'fold', str(work / 'overlays'), str(work / 'entries.txt')], check=True, capture_output=True)
    text = log.read_text(errors='replace')
    halted = re.search(r'^\[ee\] halted: (.*)$', text, re.M)
    ended = halted.group(1) if halted and halted.group(1) != 'frame limit reached' else 'ran to the end' if not code else f'ended with code {code}: see {log}'
    return ended, new, captured


def main():
    argv = sys.argv[1:]
    more = []
    if '--' in argv:
        more = argv[argv.index('--') + 1:]
        argv = argv[:argv.index('--')]
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('program', type=Path)
    ap.add_argument('--disc', type=Path, required=True)
    ap.add_argument('--work', type=Path, required=True)
    ap.add_argument('--rounds', type=int, default=12)
    ap.add_argument('--frames', type=int, default=3600)
    ap.add_argument('--eerecomp', default=os.environ.get('EERECOMP') or shutil.which('eerecomp'))
    ap.add_argument('--vurecomp', default=os.environ.get('VURECOMP') or shutil.which('vurecomp'))
    ap.add_argument('--pnach', type=Path, action='append', default=[], help='a PCSX2 patch file')
    ap.add_argument('--pnach-section', action='append', default=[], help='one of its sections, by name')
    ap.add_argument('--cmake', action='append', default=[], help='one more option for the build, such as --cmake=-DPS2_FAST_FP=OFF')
    ap.add_argument('--build', type=Path, help='the folder to build in (<work>/build): one for several programs in turn compiles the runtime once')
    ap.add_argument('--emulator', default='', help='what runs ps2check, for a build for another machine (qemu-ppc)')
    ap.add_argument('--jobs', type=int)
    ap.add_argument('--no-tune', action='store_true', help='leave the translation as the rounds made it')
    ap.add_argument('--busy', type=float, default=90, help="the percent of the samples the units built for speed hold (90); fewer make the Wii's program smaller")
    ap.add_argument('--exact', action='store_true', help="vector programs with the console's exact arithmetic (vurecomp without --fast), which is too slow for a Wii")
    a = ap.parse_args(argv)
    a.more, a.toggles = more, []
    if not a.eerecomp or not a.vurecomp:
        raise SystemExit('explore.py: where are the translators? (--eerecomp and --vurecomp, or EERECOMP and VURECOMP)')
    work = a.work.resolve()
    for name in ('overlays', 'vu0', 'vu1'):
        (work / name).mkdir(parents=True, exist_ok=True)
    (work / 'entries.txt').touch()
    log = work / 'build.log'
    log.write_text('')
    if a.pnach:
        patch(a, work)
    programs = lambda: sum(1 for k in ('vu0', 'vu1') for _ in (work / k).glob('*.bin'))
    translate(a, work, log)
    for n in range(1, a.rounds + 1):
        before = programs()
        runner = build(a, work, log)
        ended, new, captured = run(a, work, runner)
        sent = programs() - before
        print(f'round {n}: {ended}; {len(new)} new entries, {captured} new images, {sent} new vector programs', flush=True)
        if not new and not captured and not sent:
            if ended != 'ran to the end':
                return 1
            if not a.no_tune:
                tune(a, work, runner, log)
            shutil.rmtree(work / 'last', ignore_errors=True)
            return 0
        translate(a, work, log)
    print(f'explore.py: still finding code after {a.rounds} rounds: run it again to go on')
    return 2


if __name__ == '__main__':
    sys.exit(main())
