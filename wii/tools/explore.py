#!/usr/bin/env python3
"""explore.py - translate a game's code by running it: what a run finds missing goes into the next translation.

    explore.py <boot program> --disc <game.iso> --work <folder> [--rounds 12] [--frames 3600]
               [--pnach <patch file> [--pnach-section <name>]] [--cmake=-DNAME=VALUE ...] [-- <more for ps2check: --press 400:start ...>]

Each round builds ps2check with the code translated so far and runs the game for the frames asked for. Kept in the
folder, and taken into the next round:

    entries.txt   addresses the game called that the translator had not found (addresses, or <image>:<offset>)
    overlays/     images of memory the game unpacks or loads code into (windows.py)
    vu0/, vu1/    vector programs it sent that had no translation
    vu1_unseen/   vector programs found in its memory that no run has sent (vu_static.py): translated too, as another scene may
                  send them, and kept apart from the busy code on the Wii
    busy_4k.txt   how often the runs were seen in each unit of the translation
    explore.log   the last run's output

With --pnach the program is translated with a PCSX2 patch file's changes in it (pnach.py), and patches.txt beside entries.txt is
what the runner's --patches takes.

It ends when a run needs nothing new, or after --rounds, and then tunes the translation for the Wii (--no-tune leaves it out):

  * The units the runs were busiest in go to generated/hot_units.txt. The Wii's build makes those for speed and puts them in MEM1.
    The others that ran at all (warm_units.txt) are made for speed too and lie in MEM2. What never ran is made small.
  * A run is recorded (cover.txt): loads and stores of code that ran and never left main memory there go without the test of their
    address on the Wii, which serves one that leaves it after all from the fault it makes.
  * The I/O processor's blocks the runs went through (iop.txt) become C++, with --iopblocks (tools/iopblocks). Others are interpreted.
  * Status flags of the vector sums are worked out only where the game's main code reads them (eerecomp --vu0-flags-readers),
    which a fast form of those sums needs. Only when no recorded VU0 program reads flags.
  * Vector programs that only move and light a strip's vertices leave that to GX (vu_strips.py), in generated/vu1_strips.cpp.
    One that bends vertices by joints' matrices is done in the Wii's paired singles: GX has no sums of matrices.
    Only the ways the runs were seen to go (strips.txt) are kept. Every strip is held against the packet the program itself
    makes, and the pictures GX makes are compared with and without; strips_left.txt names the programs that stay as they are.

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
import concurrent.futures
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WINDOWS = Path(__file__).resolve().with_name('windows.py')
FINDER = Path(__file__).resolve().with_name('vu_static.py')
STRIPS = Path(__file__).resolve().with_name('vu_strips.py')
PNACH = Path(__file__).resolve().with_name('pnach.py')
UNIT_KIB = '4'  # (of the game's code a unit: a call enters a whole unit, and the busy ones are picked by the unit)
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


def merge_blocks(kept, more):
    """Adds the I/O processor's blocks of a run (PS2_IOP_BLOCK_DUMP: place, size, how often entered, words) to those kept."""
    counts = collections.Counter()
    for path in (kept, more):
        for line in path.read_text().splitlines() if path.exists() else []:
            at, size, runs, *words = line.split()
            if len(words) == int(size):  # (a run that was stopped may have left half a line)
                counts[at, size, *words] += int(runs)
    kept.write_text(''.join(f'{at} {size} {n} {" ".join(words)}\n' for (at, size, *words), n in sorted(counts.items())))


def find_unseen(work, log):
    """Keeps the vector programs that lie in the memory the last run left and that no run has sent (vu_static.py). How many are new."""
    dump, found, kept = work / 'last' / 'ram.bin', work / 'found', work / 'vu1_unseen'
    shutil.rmtree(found, ignore_errors=True)
    if not dump.exists():
        return 0
    call([sys.executable, FINDER, f'{dump}@0', '-o', found], log)
    have = {f.name.split('_')[0] for folder in ('vu1', 'vu1_unseen') for f in (work / folder).glob('*.bin')}
    new = [f for f in sorted((found / 'vu1').glob('*.bin')) if f.name.split('_')[0] not in have]
    for f in new:
        shutil.copyfile(f, kept / f.name)
    shutil.rmtree(found, ignore_errors=True)
    return len(new)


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


def translate(a, work, log, hot=(), flags_by_readers=False, iop=False, warm=()):
    generated = work / 'generated'
    lists = {generated / 'hot_units.txt': hot, generated / 'warm_units.txt': warm}
    tuned = []
    if flags_by_readers:
        tuned.append('--vu0-flags-readers')
    if hot and (work / 'cover.txt').exists():
        tuned += ['--far', work / 'cover.txt']
    if hot:
        (work / 'held.txt').write_text(''.join(u + '\n' for u in (*hot, *warm)))
        tuned += ['--held-units', work / 'held.txt']
    call([a.eerecomp, a.program, '--ee-unit-kib', UNIT_KIB, '--entries', work / 'entries.txt', '--overlays', work / 'overlays', *a.toggles, *tuned, '--out', generated], log)
    call([a.vurecomp, work / 'vu1', generated, '--vu0-dir', work / 'vu0', '--vu1-unseen', work / 'vu1_unseen', *([] if a.exact else ['--fast'])], log)
    (generated / 'vu1_strips.cpp').unlink(missing_ok=True)  # (strips() makes it, at the end)
    (generated / 'iop_blocks.cpp').unlink(missing_ok=True)
    if iop and a.iopblocks and (work / 'iop.txt').exists():
        try:
            call([a.iopblocks, work / 'iop.txt', '--out', generated], log)
        except SystemExit:  # (none of them could be translated)
            (generated / 'iop_blocks.cpp').unlink(missing_ok=True)
    for listed, units in lists.items():
        if units:
            listed.write_text(''.join(u + '\n' for u in units))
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
    """The busy units of all runs on this folder so far, this last one's among them: those that hold a.busy percent of the samples,
    and those that hold nearly all of the rest."""
    kept, counts = work / f'busy_{UNIT_KIB}k.txt', collections.Counter()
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
    hot = busiest(counts, a.busy)
    return hot, [u for u in busiest(counts, 99.5) if u not in hot]


def merge_cover(kept, more):
    """Adds what a run of a -DPS2_COVER build began (runtime/src/cover.cpp: an image and an address a line, ' F' behind it when a
    load or store of that stretch went beyond main memory) to what the runs before it did."""
    lines = {line for path in (kept, more) if path.exists() for line in path.read_text().splitlines() if re.fullmatch(r'\S+ [0-9a-f]{8}( F)?', line)}
    kept.write_text(''.join(line + '\n' for line in sorted(lines)))


def units_that_ran(generated, cover):
    """The units of a translation with a stretch of code that a run began."""
    began = collections.defaultdict(set)
    for line in cover.read_text().splitlines():
        image, at = line.split()[:2]
        began['' if image == 'main' else image].add(int(at, 16))
    return [f.stem for f in sorted(generated.glob('*unit_*.cpp'))
            if unit_of(f'_ZN3gen{len(f.stem)}{f.stem}E') and not began[f.stem[:-len('unit_0000')]].isdisjoint(
                int(x, 16) for x in re.findall(r'PS2_(?:COLD_)?AT\(0x([0-9A-Fa-f]+)u\)', f.read_text()))]


def record(a, work, log):
    """A run of a build that keeps which stretches of code it began and which of them left main memory. Whether there is a cover."""
    runner = build(a, work, log, work / 'cover_build', '-DCMAKE_CXX_FLAGS=-DPS2_COVER')
    folder, new = work / 'cover_run', work / 'cover_run.txt'
    new.unlink(missing_ok=True)
    play(a, work, runner, folder, PS2_COVER_OUT=str(new))
    merge_cover(work / 'cover.txt', new)
    shutil.rmtree(folder, ignore_errors=True)
    new.unlink(missing_ok=True)
    return (work / 'cover.txt').stat().st_size > 0


def same_run(one, other):
    """Whether two runs left the same memory and the same pictures."""
    if not (one / 'ram.bin').exists() or not (other / 'ram.bin').exists():
        return False
    names = sorted(f.name for f in (one / 'frames').iterdir())
    return (names == sorted(f.name for f in (other / 'frames').iterdir())
            and all((one / n).read_bytes() == (other / n).read_bytes() for n in ('ram.bin', *(f'frames/{n}' for n in names))))


def tune(a, work, runner, log):
    """The translation made for the Wii's speed, if the run is the same with it. Prints what was done."""
    hot, warm = busy_units(a, work, runner)
    if hot and record(a, work, log):
        warm = [u for u in units_that_ran(work / 'generated', work / 'cover.txt') if u not in hot]
    readers = [p.name for p in sorted((work / 'vu0').glob('*.bin')) if reads_flags(p.read_bytes())]
    ways = [(hot, True)] if not readers else []
    ways += [(hot, False)] if hot else []
    before, after = work / 'before', work / 'after'
    shutil.rmtree(before, ignore_errors=True)
    (work / 'last').rename(before)
    try:
        for units, flags in ways:
            translate(a, work, log, units, flags, iop=True, warm=warm)
            ended, new, captured = run(a, work, build(a, work, log))
            shutil.rmtree(after, ignore_errors=True)
            (work / 'last').rename(after)
            if ended == 'ran to the end' and not new and not captured and same_run(before, after):
                blocks = (work / 'generated' / 'iop_blocks.cpp').exists()
                print(f'tuned: {len(units)} busy units, {"the sound processor translated, " if blocks else ""}vector flags {"only where they are read" if flags else "everywhere"}'
                      + (f' ({len(readers)} VU0 programs may read them)' if readers else '') + '; the run is the same', flush=True)
                break
            print(f'tuning taken back ({len(units)} busy units, vector flags {"only where they are read" if flags else "everywhere"}): the run differs', flush=True)
        else:
            if ways:
                translate(a, work, log)
            print('not tuned', flush=True)
        if not a.exact:
            strips(a, work, log, before)
        build(a, work, log)
    finally:
        for folder in (before, after):
            shutil.rmtree(folder, ignore_errors=True)


def found_by_check(path):
    """What a run with PS2_VU_STRIP_CHECK wrote (wii/gs/vu_strips.hpp): the ways it went, and the programs with wrong strips. Of
    the colours one vertex in a hundred may be clearly off: GX lights with normals of unit length, a skinned model's are not all.
    (Of a program that bends vertices the normals stand there, and none may be.)"""
    ways, wrong = set(), set()
    for line in path.read_text().splitlines() if path.exists() else []:
        m = re.fullmatch(r'([0-9A-F]{16}) ([tf]+|-|bend) (\d+) (\d+) wrong: ([\d ]+); \d+; \S+ \S+', line)
        if m and int(m.group(3)):
            ways.add(f'{m.group(1)} {m.group(2)}')
            place, depth, colour, texture, cut = map(int, m.group(5).split())
            if place or depth or texture or cut or colour * (1 << 30 if m.group(2) == 'bend' else 100) > int(m.group(4)):
                wrong.add(m.group(1))
    return ways, wrong


def far_apart(one, other, most=24):
    """The largest share of a picture's pixels that two runs draw clearly differently (more than 32 of 255), over at most `most`
    of their pictures; 1 when the runs did not draw the same ones."""
    names = sorted(f.name for f in (one / 'frames').iterdir())
    if names != sorted(f.name for f in (other / 'frames').iterdir()):
        return 1.0
    share = 0.0
    for name in names[::max(1, -(-len(names) // most))]:
        x, y = (one / 'frames' / name).read_bytes(), (other / 'frames' / name).read_bytes()
        if x == y:
            continue
        if len(x) != len(y) or b'255\n' not in x[:30]:
            return 1.0
        start = x.index(b'255\n') + 4
        off = bytearray((len(x) - start) // 3)
        for c in range(3):
            for i, (p, q) in enumerate(zip(x[start + c::3], y[start + c::3])):
                if p - q > 32 or q - p > 32:
                    off[i] = 1
        share = max(share, sum(off) / len(off))
    return share


def strips(a, work, log, before):
    """Strips GX can move itself (vu_strips.py), if the run is the same with them. Prints what was done."""
    made, seen, left = work / 'generated' / 'vu1_strips.cpp', work / 'strips.txt', work / 'strips_left.txt'
    ways, leave = set(seen.read_text().splitlines()) if seen.exists() else set(), set(left.read_text().split()) if left.exists() else set()

    def write(*more):
        left.write_text(''.join(k + '\n' for k in sorted(leave)))
        call([sys.executable, STRIPS, work / 'vu1', made, '--leave', left, *more], log)
        return build(a, work, log) if made.exists() else None

    def checked(runner, name, only=()):
        folder, report = work / name, work / f'{name}.txt'
        report.unlink(missing_ok=True)
        ended = play(a, work, runner, folder, PS2_VU_STRIP_CHECK=str(report), **({'PS2_VU_STRIP_ONLY': ','.join(only)} if only else {}))
        answer = ended and same_run(before, folder), *found_by_check(report)
        shutil.rmtree(folder, ignore_errors=True)
        report.unlink(missing_ok=True)
        return answer

    runner = write()
    if runner is None:
        print('no strips for GX: no vector program only moves and lights one', flush=True)
        return
    for _ in range(3):
        same, went, wrong = checked(runner, 'strips')
        if same and not wrong:
            break
        if not same:  # (each program alone, to find the ones the run changes with)
            keys = sorted({w.split()[0] for w in went} - wrong)
            with concurrent.futures.ThreadPoolExecutor(min(4, a.jobs or 4)) as pool:
                wrong |= {k for k, (alone, _, _) in zip(keys, pool.map(lambda k: checked(runner, f'strips_{k}', (k,)), keys)) if not alone}
            wrong = wrong or set(keys)
        leave |= wrong
        runner = write()
        if runner is None:
            break
    else:
        same = False
    ways = {w for w in ways | went if w.split()[0] not in leave} if runner and same else set()
    seen.write_text(''.join(w + '\n' for w in sorted(ways)))
    runner = write('--keep', seen) if ways else None
    if runner:
        with concurrent.futures.ThreadPoolExecutor(2) as pool:
            plain, moved = work / 'gx', work / 'gx_strips'
            ended = list(pool.map(lambda way: play(a, work, runner, way[0], PS2_GS='gpu', **way[1]), ((plain, {'PS2_NO_VU_STRIPS': '1'}), (moved, {}))))
        share = far_apart(plain, moved) if all(ended) and (plain / 'ram.bin').read_bytes() == (moved / 'ram.bin').read_bytes() else 1.0
        for folder in (plain, moved):
            shutil.rmtree(folder, ignore_errors=True)
        if share <= 0.02:
            bend = sum(w.endswith(' bend') for w in ways)
            print(f'strips for GX: {len({w.split()[0] for w in ways}) - bend} vector programs leave their vertices to it'
                  + (f', {bend} bend vertices in paired singles' if bend else '')
                  + (f', {len(leave)} do not fit' if leave else '') + f'; the run is the same, at most {100 * share:.2f}% of a picture is drawn differently', flush=True)
            return
        print('strips for GX taken back: ' + ('the run differs' if share == 1.0 else f'{100 * share:.1f}% of a picture is drawn differently'), flush=True)
    else:
        print(f'no strips for GX: {"the run went through none" if same and not leave else "the run differs with them"}', flush=True)
    made.unlink(missing_ok=True)


def build(a, work, log, folder=None, *more):
    folder = folder or (a.build.resolve() if a.build else work / 'build')
    call(['cmake', '-S', ROOT / 'wii', '-B', folder, '-G', 'Ninja', f'-DPS2_GENERATED={work / "generated"}', *a.cmake, *more], log)
    call(['cmake', '--build', folder, '--target', 'ps2check', *(['-j', a.jobs] if a.jobs else [])], log)
    return folder / 'ps2check'


def play(a, work, runner, folder, log=None, misses=None, **more):
    """One run into a folder: its memory and its pictures. Whether it ran to the end."""
    shutil.rmtree(folder, ignore_errors=True)
    (folder / 'frames').mkdir(parents=True)
    log = log or folder / 'log'
    with open(log, 'w') as out:
        code = subprocess.run([*a.emulator.split(), str(runner), '--disc', str(a.disc), '--frames', str(a.frames), *(['--misses', str(misses)] if misses else []), '--clock', CLOCK,
                               '--frames-dir', str(folder / 'frames'), '--frame-every', '30', *a.more], env=dict(os.environ, PS2_DUMP=str(folder / 'ram.bin'), **more),
                              stdout=out, stderr=subprocess.STDOUT).returncode
    return not code and (folder / 'ram.bin').exists()


def run(a, work, runner):
    """One run: (how it ended, new entries, new images, vector programs)."""
    last = work / 'last'  # (what two runs are compared by)
    misses, dump, samples, log = work / 'misses.txt', last / 'ram.bin', work / 'samples.txt', work / 'explore.log'
    for old in (misses, samples):
        old.unlink(missing_ok=True)
    code = 0 if play(a, work, runner, last, log, misses, PS2_PC_SAMPLES=str(samples), PS2_VU_RECORD=str(work / 'vu1'), PS2_VU0_RECORD=str(work / 'vu0'),
                         **({'PS2_IOP_BLOCK_DUMP': str(last / 'iop.txt')} if a.iopblocks else {})) else 1
    if a.iopblocks and (last / 'iop.txt').exists():
        merge_blocks(work / 'iop.txt', last / 'iop.txt')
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
    ended = halted.group(1) if halted and halted.group(1) != 'frame limit reached' else 'ran to the end' if not code else f'did not end as it should: see {log}'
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
    ap.add_argument('--iopblocks', default=os.environ.get('IOPBLOCKS') or shutil.which('iopblocks'),
                    help="the translator of the I/O processor's blocks (tools/iopblocks); without it they are interpreted")
    ap.add_argument('--pnach', type=Path, action='append', default=[], help='a PCSX2 patch file')
    ap.add_argument('--pnach-section', action='append', default=[], help='one of its sections, by name')
    ap.add_argument('--cmake', action='append', default=[], help='one more option for the build, such as --cmake=-DPS2_FAST_FP=OFF')
    ap.add_argument('--build', type=Path, help='the folder to build in (<work>/build): one for several programs in turn compiles the runtime once')
    ap.add_argument('--emulator', default='', help='what runs ps2check, for a build for another machine (qemu-ppc)')
    ap.add_argument('--jobs', type=int)
    ap.add_argument('--no-tune', action='store_true', help='leave the translation as the rounds made it')
    ap.add_argument('--busy', type=float, default=97, help="the percent of the samples the units in MEM1 hold (97); fewer make room there")
    ap.add_argument('--exact', action='store_true', help="vector programs with the console's exact arithmetic (vurecomp without --fast), which is too slow for a Wii")
    a = ap.parse_args(argv)
    a.more, a.toggles = more, []
    if not a.eerecomp or not a.vurecomp:
        raise SystemExit('explore.py: where are the translators? (--eerecomp and --vurecomp, or EERECOMP and VURECOMP)')
    work = a.work.resolve()
    for name in ('overlays', 'vu0', 'vu1', 'vu1_unseen'):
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
            unseen = find_unseen(work, log)
            if unseen:
                print(f'{unseen} more vector programs lie in memory, which no run has sent', flush=True)
            if ended != 'ran to the end':
                return 1
            if unseen:  # (they change nothing of this run)
                translate(a, work, log)
                runner = build(a, work, log)
            if not a.no_tune:
                tune(a, work, runner, log)
            shutil.rmtree(work / 'last', ignore_errors=True)
            return 0
        translate(a, work, log)
    print(f'explore.py: still finding code after {a.rounds} rounds: run it again to go on')
    return 2


if __name__ == '__main__':
    sys.exit(main())
