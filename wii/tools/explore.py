#!/usr/bin/env python3
"""explore.py - translate a game's code by running it: what a run finds missing goes into the next translation.

    explore.py <boot program> --disc <game.iso> --work <folder> [--rounds 12] [--frames 3600]
               [--pnach <patch file> [--pnach-section <name>]] [--cmake=-DNAME=VALUE ...] [-- <more for ps2check: --press 400:start ...>]

Each round builds ps2check with the code translated so far and runs the game for the frames asked for. Kept in the
folder, and taken into the next round:

    entries.txt   addresses the game called that the translator had not found (addresses, or <image>:<offset>)
    overlays/     images of memory the game unpacks or loads code into (windows.py)
    vu0/, vu1/    vector programs it sent that had no translation
    explore.log   the last run's output

With --pnach the program is translated with a PCSX2 patch file's changes in it (pnach.py), and patches.txt beside entries.txt is
what the runner's --patches takes.

It ends when a run needs nothing new, or after --rounds. generated/ is then what -DPS2_GENERATED takes. What a run does not
reach stays unknown: play further in (--press, --load-state) and run it again on the same folder.

It needs the translators (--eerecomp, --vurecomp; built with CMake from tools/), CMake, Ninja and a C++ compiler. The folder
holds the game's code: keep it outside Git. The loop is port.sh's of ps2-native-recomp.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WINDOWS = Path(__file__).resolve().with_name('windows.py')
PNACH = Path(__file__).resolve().with_name('pnach.py')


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


def translate(a, work, log):
    generated = work / 'generated'
    call([a.eerecomp, a.program, '--entries', work / 'entries.txt', '--overlays', work / 'overlays', *a.toggles, '--out', generated], log)
    call([a.vurecomp, work / 'vu1', generated, '--vu0-dir', work / 'vu0'], log)


def build(a, work, log):
    folder = a.build.resolve() if a.build else work / 'build'
    call(['cmake', '-S', ROOT / 'wii', '-B', folder, '-G', 'Ninja', f'-DPS2_GENERATED={work / "generated"}', *a.cmake], log)
    call(['cmake', '--build', folder, '--target', 'ps2check', *(['-j', a.jobs] if a.jobs else [])], log)
    return folder / 'ps2check'


def run(a, work, runner):
    """One run: (how it ended, new entries, new images, vector programs)."""
    misses, dump, log = work / 'misses.txt', work / 'ram.bin', work / 'explore.log'
    for old in (misses, dump):
        old.unlink(missing_ok=True)
    env = dict(os.environ, PS2_DUMP=str(dump), PS2_VU_RECORD=str(work / 'vu1'), PS2_VU0_RECORD=str(work / 'vu0'))
    with open(log, 'w') as out:
        code = subprocess.run([*a.emulator.split(), str(runner), '--disc', str(a.disc), '--frames', str(a.frames), '--misses', str(misses), *a.more], env=env,
                              stdout=out, stderr=subprocess.STDOUT).returncode
    captured = 0
    if dump.exists():
        r = subprocess.run([sys.executable, str(WINDOWS), 'capture', str(a.program), str(dump), str(work / 'overlays'), str(misses)],
                           check=True, capture_output=True, text=True)
        captured = sum(line.startswith('captured') for line in r.stdout.splitlines())
        dump.unlink()
    known = set(tokens(work / 'entries.txt'))
    new = sorted(set(tokens(misses)) - known)
    with open(work / 'entries.txt', 'a', newline='\n') as out:
        out.writelines(t + '\n' for t in new)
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
        ended, new, captured = run(a, work, build(a, work, log))
        sent = programs() - before
        print(f'round {n}: {ended}; {len(new)} new entries, {captured} new images, {sent} new vector programs', flush=True)
        if not new and not captured and not sent:
            return 0 if ended == 'ran to the end' else 1
        translate(a, work, log)
    print(f'explore.py: still finding code after {a.rounds} rounds: run it again to go on')
    return 2


if __name__ == '__main__':
    sys.exit(main())
