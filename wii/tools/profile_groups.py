#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A Wii profile (wl_profile.py's samples) summed by part of the machine: where a frame's time goes.

  profile_groups.py <program.elf> <profile.txt> <vblanks sampled> [--top N] [--hot-units FILE [--cover PERCENT]]

Prints each part's share and its milliseconds a vblank (the console's clock), then the top functions.
--hot-units: writes the names of the game's units that hold PERCENT (90) of the samples in generated code, the busiest
first: the list wii/CMakeLists.txt takes as PS2_HOT_UNITS.
"""
import collections
import re
import subprocess
import sys
from pathlib import Path


def classify(n):
    if n.startswith('_ZN3gen') and re.search(r'vu[01]_', n):
        return 'VU programs (compiled)'
    if n.startswith('_ZN3gen'):
        return 'EE generated code'
    if 'ps23vif' in n:
        return 'VIF'
    if n in ('emit',) or re.search(r'ps23gif|ps22gs|^wl_gx|^GX_|wl_tev|gx_|tlut|wl_gpu|PPCDCache|DCInvalidate|DCFlush', n):
        return 'GIF/GS/GX'
    if re.search(r'ps22fp|macro_flags|ps22vu\d+(madd|msub|mul|add|sub|opm|ftoi|itof|max|mini|div|sqrt|rsqrt|clip|move|mr32|abs|apply)', n):
        return 'VU0 macro + FPU helpers'
    if 'ps22vu' in n:
        return 'VU interpreter/dispatch'
    if re.search(r'ps23iop|spu2|ps23sif', n):
        return 'IOP/SPU2/SIF'
    if re.search(r'ps2\d+(ld|st)\d+E|slow_|load_fast|store_fast', n):
        return 'EE memory access'
    if re.search(r'memfast|memcpy|memset|memmove', n):
        return 'memcpy/memset'
    if 'dmac' in n:
        return 'DMAC'
    if re.search(r'kernel|ps22hw|dispatch|module_entry|ps23runEv|ps24call', n):
        return 'kernel/hw/dispatch'
    return 'other'


def main():
    elf, profile, vblanks = sys.argv[1], sys.argv[2], int(sys.argv[3])
    top = int(sys.argv[sys.argv.index('--top') + 1]) if '--top' in sys.argv else 12
    tool = Path(__file__).with_name('wl_profile.py')
    text = subprocess.run([sys.executable, str(tool), elf, profile, '--top', '2000'], capture_output=True, text=True).stdout
    seconds = float(re.search(r'samples \d+, ([\d.]+) s', text).group(1))
    part = text.split('top functions by their own samples (self)')[1].split('top functions by samples anywhere')[0]
    groups, names, total = collections.Counter(), [], 0
    for line in part.splitlines():
        m = re.match(r'\s+(\d+)\s+[\d.]+%\s+(\S+)', line)
        if not m:
            continue
        n, name = int(m.group(1)), m.group(2)
        total += n
        groups[classify(name) if not name.startswith('(') else 'other'] += n
        names.append((n, name))
    if '--hot-units' in sys.argv:
        cover = float(sys.argv[sys.argv.index('--cover') + 1]) if '--cover' in sys.argv else 90.0
        units = collections.Counter()
        for n, name in names:
            m = re.match(r'_ZN3gen\d+(.*unit_[0-9A-F]{4})E', name)
            if m:
                units[m.group(1)] += n
        want, have, chosen = sum(units.values()) * cover / 100.0, 0, []
        for unit, n in units.most_common():
            if have >= want:
                break
            chosen.append(unit)
            have += n
        Path(sys.argv[sys.argv.index('--hot-units') + 1]).write_text(''.join(u + '\n' for u in chosen))
        print(f'{len(chosen)} of {len(units)} sampled units hold {cover:.0f} % of the generated code\'s samples')
    ms = seconds * 1000.0 / vblanks
    print(f'{ms:.1f} ms a vblank ({1000.0 / ms:.2f} a second), {total} samples')
    for k, v in groups.most_common():
        print(f'{100.0 * v / total:5.1f}% {v / total * ms:6.1f} ms  {k}')
    print('top functions:')
    for n, name in names[:top]:
        print(f'{100.0 * n / total:5.1f}% {n / total * ms:6.1f} ms  {name[:90]}')


if __name__ == '__main__':
    main()
