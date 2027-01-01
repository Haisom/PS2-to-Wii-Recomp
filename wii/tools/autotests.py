#!/usr/bin/env python3
"""autotests.py - ps2autotests through this runtime: small programs whose right output was printed by a real PS2.

    autotests.py --work <folder>                      fetch what is missing, run every test, write <folder>/summary.md
    autotests.py --work <folder> cpu-ee-alu 'dma-*'   the tests of these names (a glob, or a part of a name)
    autotests.py --work <folder> --list               the tests, and which are fetched

Each goes the way a game does: a disc is made of it, explore.py translates and runs it in ps2check, and what it prints is
compared with what the console printed. PASS: the same text. DIFF: other text (<test>/test.diff). HANG: it did not get to its
end. FAIL: it was not translated or built. The exit code is 1 when one is not as KNOWN says.

The programs are unknownbrackets' ps2autotests (ISC), fetched from GitHub at one commit into <folder>/programs and kept out of
this repository. The console's arithmetic is built in full (PS2_FAST_FP=OFF), as the tests look at last bits. After
ps2-native-recomp's autotests.py. Needs what explore.py needs.
"""
import argparse
import concurrent.futures
import difflib
import fnmatch
import json
import os
import queue
import re
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO, COMMIT = 'unknownbrackets/ps2autotests', '97469ffbed8631277b94e28d01dabd702aa97ef3'
RAW = f'https://raw.githubusercontent.com/{REPO}/{COMMIT}/'
TREE = f'https://api.github.com/repos/{REPO}/git/trees/{COMMIT}?recursive=1'
# what a test that does not pass does instead
# (vu-lower-efu: the last bit of some of the elementary function unit's results, whose rule on a console is not known)
KNOWN = {'vu-lower-efu': 'DIFF'}
# the runtime's own lines in the log: "[part] ..."
OWN = re.compile(r'^(\[[a-z0-9 _-]+\]|ps2check:|DECI2)')


def get(url):
    for attempt in range(3):
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers={'User-Agent': 'autotests.py'}), timeout=60) as answer:
                return answer.read()
        except OSError as error:
            if attempt == 2:
                raise SystemExit(f'cannot fetch {url}: {error}')
            time.sleep(1 + attempt)


def listing(programs):
    """Every test with a program and the console's output: {name: path in the repository}."""
    cache = programs / f'tree-{COMMIT[:7]}.json'
    if not cache.exists():
        files = {e['path'] for e in json.loads(get(TREE))['tree'] if e['type'] == 'blob'}
        programs.mkdir(parents=True, exist_ok=True)
        cache.write_text(json.dumps(sorted(f[6:-4] for f in files if f.startswith('tests/') and f.endswith('.elf') and f[:-4] + '.expected' in files)))
    return {path.replace('/', '-'): path for path in json.loads(cache.read_text())}


def fetch(programs, name, path):
    folder = programs / name
    if (folder / 'TEST.ELF').exists():
        return
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'expected').write_bytes(get(f'{RAW}tests/{path}.expected'))
    program = get(f'{RAW}tests/{path}.elf')
    (folder / 'TEST.part').write_bytes(program)
    os.replace(folder / 'TEST.part', folder / 'TEST.ELF')


def text_of(log):
    """What the program printed, from -- TEST BEGIN to -- TEST END: (its lines, whether it got to the end)."""
    lines = log.read_bytes().decode('latin-1').replace('\r\n', '\n').split('\n') if log.exists() else []
    begin = next((i for i, line in enumerate(lines) if line.startswith('-- TEST BEGIN')), None)
    if begin is None:
        return [], False
    end = next((i for i in range(begin, len(lines)) if lines[i].startswith('-- TEST END')), None)
    return trimmed(line for line in lines[begin:len(lines) if end is None else end + 1] if not OWN.match(line)), end is not None


def trimmed(lines):
    lines = [line.rstrip() for line in lines]
    while lines and not lines[-1]:
        lines.pop()
    return lines


def judge(expected, got, ended):
    if not ended:
        return 'HANG', f'stops after {len(got)} of {len(expected)} lines' if got else 'printed nothing'
    if got == expected:
        return 'PASS', f'{len(expected)} lines'
    blocks = [b for b in difflib.SequenceMatcher(None, expected, got, autojunk=False).get_opcodes() if b[0] != 'equal']
    _, i1, i2, j1, j2 = blocks[0]
    want, have = (expected[i1] if i1 < i2 else '(nothing)'), (got[j1] if j1 < j2 else '(nothing)')
    count = sum(max(b[2] - b[1], b[4] - b[3]) for b in blocks)
    return 'DIFF', f'{count} of {len(expected)} lines; line {i1 + 1}: `{want.strip()[:60]}` came out `{have.strip()[:60]}`'


def run(a, name, build):
    program, out = a.work / 'programs' / name, a.work / 'runs' / name
    out.mkdir(parents=True, exist_ok=True)
    for old in ('explore.log', 'test.out', 'test.diff'):
        (out / old).unlink(missing_ok=True)
    subprocess.run([sys.executable, HERE / 'mkiso.py', out / 'test.iso', program / 'TEST.ELF'], check=True, capture_output=True)
    command = [sys.executable, HERE / 'explore.py', program / 'TEST.ELF', '--disc', out / 'test.iso', '--work', out, '--build', build, '--frames', a.frames,
               '--cmake=-DPS2_FAST_FP=OFF', '--eerecomp', a.eerecomp, '--vurecomp', a.vurecomp, '--emulator', a.emulator, *(f'--cmake={x}' for x in a.cmake)]
    try:
        done = subprocess.run([str(c) for c in command], capture_output=True, text=True, timeout=a.timeout)
        (out / 'rounds.txt').write_text(done.stdout + done.stderr)
        problem = '' if (out / 'explore.log').exists() else (done.stderr.strip().splitlines() or ['no run'])[0]
    except subprocess.TimeoutExpired:
        problem = ''
    if problem:
        return 'FAIL', problem[:160]
    expected = trimmed((program / 'expected').read_bytes().decode('latin-1').replace('\r\n', '\n').split('\n'))
    got, ended = text_of(out / 'explore.log')
    (out / 'test.out').write_text('\n'.join(got) + '\n', encoding='latin-1')
    status, note = judge(expected, got, ended)
    if status == 'DIFF':
        (out / 'test.diff').write_text('\n'.join(difflib.unified_diff(expected, got, 'console', 'here', lineterm='', n=2)) + '\n', encoding='latin-1')
    if status == 'HANG' and (halted := re.search(r'^\[ee\] halted: (?!frame limit)(.*)$', (out / 'explore.log').read_text(errors='replace'), re.M)):
        note += f'; {halted.group(1)}'
    return status, note


def chosen(tests, patterns):
    return [n for n in tests if not patterns or any(fnmatch.fnmatch(n, p) or p.replace('/', '-') in n for p in patterns)]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('tests', nargs='*')
    ap.add_argument('--work', type=Path, required=True)
    ap.add_argument('--frames', type=int, default=600)
    ap.add_argument('--timeout', type=int, default=600, help='seconds for one test')
    ap.add_argument('--at-once', type=int, default=4, help='tests at the same time, each with a build of its own')
    ap.add_argument('--cmake', action='append', default=[], help='one more option for the builds, such as --cmake=-DCMAKE_TOOLCHAIN_FILE=...')
    ap.add_argument('--emulator', default='', help='what runs ps2check, for a build for another machine (qemu-ppc)')
    ap.add_argument('--eerecomp', default=os.environ.get('EERECOMP', 'eerecomp'))
    ap.add_argument('--vurecomp', default=os.environ.get('VURECOMP', 'vurecomp'))
    ap.add_argument('--list', action='store_true')
    a = ap.parse_args()
    a.work = a.work.resolve()
    programs = a.work / 'programs'
    tests = listing(programs)
    names = chosen(tests, a.tests)
    if not names:
        raise SystemExit('no test of that name')
    if a.list:
        for name in names:
            print(name, 'fetched' if (programs / name / 'TEST.ELF').exists() else '')
        return 0
    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        list(pool.map(lambda n: fetch(programs, n, tests[n]), names))
    builds = queue.Queue()
    for i in range(a.at_once):
        builds.put(a.work / f'build-{i}')
    results = {}

    def job(name):
        build = builds.get()
        try:
            results[name] = run(a, name, build)
        finally:
            builds.put(build)
        print(f'[{len(results)}/{len(names)}] {results[name][0]} {name}: {results[name][1]}', flush=True)

    with concurrent.futures.ThreadPoolExecutor(a.at_once) as pool:
        list(pool.map(job, names))
    counts = ', '.join(f'{sum(r[0] == s for r in results.values())} {s}' for s in ('PASS', 'DIFF', 'HANG', 'FAIL'))
    rows = [f'| `{n}` | {s} | {note.replace("|", chr(92) + "|")} |' for n, (s, note) in sorted(results.items())]
    (a.work / 'summary.md').write_text(f'# ps2autotests at {COMMIT[:7]}: {counts}\n\n| Test | Result | Note |\n|---|---|---|\n' + '\n'.join(rows) + '\n')
    other = [f'{n} {s}' for n, (s, _) in sorted(results.items()) if s != KNOWN.get(n, 'PASS')]
    print(counts + (f'\nnot as known: {", ".join(other)}' if other else ''))
    return 1 if other else 0


if __name__ == '__main__':
    sys.exit(main())
