#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Where the host's time goes while Dolphin runs the program: a sampling profile of Dolphin's own threads.

Dolphin's emulated clock says what the console would take; what decides the speed on a PC is what Dolphin's host
code takes, and the two differ by kind of instruction (a single-precision operation, a store into the FIFO, a
move out of the condition register: wii/host/hostcost_wii.S) and by what Dolphin does beside the translated code.
This samples the instruction pointer of Dolphin's busiest threads from outside (Windows: SuspendThread and
GetThreadContext, a few thousand times a second) and names each sample: a block of translated code by the
program's function (Dolphin writes the blocks' host addresses when Core.PerfMapDir is set), Dolphin's own routines
and modules by name and page.

  dolphin_hostprof.py dir                      the folder (as Windows names it) to pass as Core.PerfMapDir, emptied
  dolphin_hostprof.py sample --name NAME [--delay S] [--seconds S]
                                               sample the Dolphin that dolphin_run.py --name NAME started
  dolphin_hostprof.py report --elf ELF [--ms MS] [--top N] [--all]
                                               the profile; --ms: a frame's host time, to print milliseconds;
                                               --blocks NAME: the hottest blocks of the functions named so

A run:
  dolphin_run.py prog.dol --name prof --config "Dolphin.Core.PerfMapDir=$(dolphin_hostprof.py dir)" ... &
  dolphin_hostprof.py sample --name prof --delay 14 --seconds 16
  dolphin_hostprof.py report --elf prog.elf --ms 25.7
"""
import argparse
import bisect
import collections
import glob
import os
import re
import subprocess
import sys
from pathlib import Path

POWERSHELL = "/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe"

SAMPLER_PS1 = r"""
param([string]$Pattern, [int]$Delay = 14, [int]$Seconds = 16, [string]$Out)
$source = @"
using System; using System.Diagnostics; using System.IO; using System.Runtime.InteropServices; using System.Collections.Generic; using System.Threading;
public static class Sampler {
  [DllImport("kernel32.dll")] static extern IntPtr OpenThread(uint access, bool inherit, uint tid);
  [DllImport("kernel32.dll")] static extern uint SuspendThread(IntPtr h);
  [DllImport("kernel32.dll")] static extern uint ResumeThread(IntPtr h);
  [DllImport("kernel32.dll")] static extern bool GetThreadContext(IntPtr h, IntPtr ctx);
  [DllImport("kernel32.dll")] static extern bool ReadProcessMemory(IntPtr process, IntPtr address, byte[] buffer, IntPtr size, out IntPtr read);
  public static string Run(int pid, int seconds, string outPath) {
    Process p = Process.GetProcessById(pid);
    // the threads that are busy: their processor time over a second
    var before = new Dictionary<int, TimeSpan>();
    foreach (ProcessThread t in p.Threads) { try { before[t.Id] = t.TotalProcessorTime; } catch (Exception) {} }
    Thread.Sleep(1000);
    p.Refresh();
    var busy = new List<KeyValuePair<int, double>>();
    foreach (ProcessThread t in p.Threads) { TimeSpan b; try { if (before.TryGetValue(t.Id, out b)) busy.Add(new KeyValuePair<int, double>(t.Id, (t.TotalProcessorTime - b).TotalMilliseconds)); } catch (Exception) {} }
    busy.Sort((a, b) => b.Value.CompareTo(a.Value));
    int n = Math.Min(4, busy.Count);
    IntPtr raw = Marshal.AllocHGlobal(0x4D0 + 32);
    IntPtr ctx = new IntPtr((raw.ToInt64() + 15) & ~15L);  // (a CONTEXT is aligned to 16)
    var sb = new System.Text.StringBuilder();
    var lows = new List<long>(); var highs = new List<long>();
    foreach (ProcessModule m in p.Modules) { sb.AppendFormat("module {0:x} {1:x} {2}\n", m.BaseAddress.ToInt64(), m.ModuleMemorySize, m.ModuleName); lows.Add(m.BaseAddress.ToInt64()); highs.Add(m.BaseAddress.ToInt64() + m.ModuleMemorySize); }
    byte[] deep = new byte[768];
    IntPtr[] h = new IntPtr[n];
    for (int i = 0; i < n; i++) { sb.AppendFormat("thread {0} {1} {2}\n", i, busy[i].Key, busy[i].Value); h[i] = OpenThread(0x0002 | 0x0008 | 0x0040, false, (uint)busy[i].Key); }
    IntPtr process = p.Handle;
    byte[] word = new byte[8];
    var sw = Stopwatch.StartNew();
    long count = 0;
    while (sw.ElapsedMilliseconds < seconds * 1000L) {
      for (int i = 0; i < n; i++) {
        Marshal.WriteInt32(ctx, 0x30, 0x00100001);  // ContextFlags: CONTEXT_CONTROL (Rip, Rsp)
        if (SuspendThread(h[i]) == 0xFFFFFFFF) continue;
        bool ok = GetThreadContext(h[i], ctx);
        ResumeThread(h[i]);
        if (ok) {
          // Rip, and the word at Rsp: the return address when the thread is in a routine that has pushed nothing
          long rsp = Marshal.ReadInt64(ctx, 0x98), top = 0;
          IntPtr got;
          if (ReadProcessMemory(process, new IntPtr(rsp), word, new IntPtr(8), out got)) top = BitConverter.ToInt64(word, 0);
          long rip = Marshal.ReadInt64(ctx, 0xF8);
          sb.Append("s ").Append(i).Append(' ').Append(rip.ToString("x")).Append(' ').Append(top.ToString("x"));
          // in Dolphin's own code (not what its JIT made): the stack's words above, where the block that called it is found
          bool own = false;
          for (int m = 0; m < lows.Count && !own; m++) own = rip >= lows[m] && rip < highs[m];
          if (own && i == 0 && ReadProcessMemory(process, new IntPtr(rsp), deep, new IntPtr(deep.Length), out got))
            for (int k = 8; k + 8 <= got.ToInt64(); k += 8) { long v = BitConverter.ToInt64(deep, k); if (v > 0x10000 && v < 0x7FFFFFFFFFFFL) sb.Append(' ').Append(v.ToString("x")); }
          sb.Append('\n');
          count++;
        }
      }
      Thread.SpinWait(30000);
    }
    File.WriteAllText(outPath, sb.ToString());
    return count + " samples of " + n + " threads in " + sw.ElapsedMilliseconds + " ms";
  }
}
"@
Add-Type -TypeDefinition $source
$id = 0
for ($i = 0; $i -lt 600 -and -not $id; $i++) {
  $p = @(Get-CimInstance Win32_Process -Filter "Name='Dolphin.exe'" | Where-Object { $_.CommandLine -like "*$Pattern*" })
  if ($p.Count -gt 0) { $id = $p[0].ProcessId } else { Start-Sleep -Milliseconds 200 }
}
if (-not $id) { Write-Output "no Dolphin whose command line has $Pattern"; exit 1 }
Start-Sleep -Seconds $Delay
Write-Output ([Sampler]::Run($id, $Seconds, $Out))
"""

# the program's functions by what they are part of (this runtime's names)
GROUPS = [(r"^gen::a_|^gen::unit", "EE generated code"), (r"^gen::vu\d_", "VU programs (compiled)"),
          (r"ps2::native::|ps2wii::title::", "the title's own code"),
          (r"ps2::vif", "VIF"), (r"ps2::gs::|ps2::gif|wl_gx|GX_|__GX|wl_tev", "GS and GX"),
          (r"ps2::iop|spu2|ps2::sif|cdvd", "IOP, SPU2, SIF"), (r"ps2::vu", "VU runtime"), (r"ps2::dmac", "DMAC"),
          (r"ps2::Memory|ps2::far_|ps2::mem", "EE memory"), (r"wl_mem|^mem(cpy|set|move)|wl_memfast", "memory moves")]


def windows_dir() -> tuple[Path, str]:
    """The work folder: as this side names it and as Windows does."""
    temp = subprocess.run([POWERSHELL, "-NoProfile", "-Command", "[IO.Path]::GetTempPath()"], capture_output=True, text=True).stdout.strip()
    win = temp.rstrip("\\") + "\\wl-hostprof"
    here = subprocess.run(["wslpath", "-u", win], capture_output=True, text=True).stdout.strip()
    Path(here).mkdir(parents=True, exist_ok=True)
    return Path(here), win


def sample(args) -> int:
    here, win = windows_dir()
    (here / "samples.txt").unlink(missing_ok=True)
    (here / "sampler.ps1").write_text(SAMPLER_PS1)
    done = subprocess.run([POWERSHELL, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", win + "\\sampler.ps1", "-Pattern", args.name,
                           "-Delay", str(args.delay), "-Seconds", str(args.seconds), "-Out", win + "\\samples.txt"], capture_output=True, text=True)
    print(done.stdout.strip() or done.stderr.strip())
    return done.returncode


def report(args) -> int:
    here, _ = windows_dir()
    maps = sorted(glob.glob(str(here / "perf-*.map")), key=os.path.getmtime)
    if not maps or not (here / "samples.txt").exists():
        print("no samples or no map of the blocks: see --help", file=sys.stderr)
        return 1
    blocks = []
    for line in open(maps[-1], errors="replace"):
        p = line.split(None, 2)
        if len(p) == 3:
            try:
                blocks.append((int(p[0], 16), int(p[1], 16), p[2].strip()))
            except ValueError:
                pass
    blocks.sort()
    starts = [b[0] for b in blocks]
    nm = os.environ.get("NM", "/opt/devkitpro/devkitPPC/bin/powerpc-eabi-nm")
    syms = []
    for line in subprocess.run([nm, "-n", "-C", args.elf], capture_output=True, text=True).stdout.splitlines():
        p = line.split(None, 2)
        if len(p) == 3 and p[1] in "tTwW":
            syms.append((int(p[0], 16), p[2]))
    syms.sort()
    sym_at = [s[0] for s in syms]

    def function(address):
        i = bisect.bisect_right(sym_at, address) - 1
        return syms[i][1] if i >= 0 else f"{address:08x}"

    def group(name):
        if args.title and re.search(args.title, name):
            return "the title's own code"
        for rule, g in GROUPS:
            if re.search(rule, name):
                return g
        return "other program code"

    modules, threads, samples = [], {}, collections.defaultdict(list)
    for line in open(here / "samples.txt"):
        p = line.split()
        if p[0] == "module":
            modules.append((int(p[1], 16), int(p[2], 16), p[3]))
        elif p[0] == "thread":
            threads[int(p[1])] = (p[2], float(p[3]))
        elif p[0] == "s":
            samples[int(p[1])].append((int(p[2], 16), int(p[3], 16) if len(p) > 3 else 0, [int(x, 16) for x in p[4:]]))
    for t in sorted(samples):
        rips = samples[t]
        n = len(rips)
        print(f"--- thread {threads[t][0]} ({threads[t][1]:.0f} ms of a second busy), {n} samples")
        if t != 0 and not args.all:
            continue
        groups, by, callers, inside = collections.Counter(), collections.Counter(), collections.Counter(), collections.Counter()
        own = collections.Counter()
        for rip, top, deep in rips:
            i = bisect.bisect_right(starts, rip) - 1
            if i >= 0 and rip < blocks[i][0] + blocks[i][1]:
                m = re.match(r"JIT_PPC_([0-9a-f]{8})", blocks[i][2])
                if m:
                    f = function(int(m.group(1), 16) | 0x80000000)  # (the block's name has the physical address)
                    by[f] += 1
                    if args.blocks and args.blocks in f:
                        inside[int(m.group(1), 16) | 0x80000000] += 1
                    groups[group(f)] += 1
                else:
                    by["[" + blocks[i][2] + "]"] += 1
                    groups["Dolphin: routines of its JIT"] += 1
                    # (who called the routine: the block the word on top of the stack returns into)
                    k = bisect.bisect_right(starts, top) - 1
                    if k >= 0 and top < blocks[k][0] + blocks[k][1]:
                        c = re.match(r"JIT_PPC_([0-9a-f]{8})", blocks[k][2])
                        if c:
                            callers[f"[{blocks[i][2]}] from {function(int(c.group(1), 16) | 0x80000000)}"] += 1
                continue
            for base, size, mod in modules:
                if base <= rip < base + size:
                    groups["Dolphin: " + mod] += 1
                    by[f"[{mod}+{(rip - base) & ~0xFFF:x}]"] += 1
                    # (whose call it is: the first word up the stack that points into a block)
                    for v in [top] + deep:
                        k = bisect.bisect_right(starts, v) - 1
                        if k >= 0 and v < blocks[k][0] + blocks[k][1]:
                            c = re.match(r"JIT_PPC_([0-9a-f]{8})", blocks[k][2])
                            own[function(int(c.group(1), 16) | 0x80000000) if c else "[" + blocks[k][2] + "]"] += 1
                            break
                    else:
                        own["(no block on the stack)"] += 1
                    break
            else:
                groups["Dolphin: code outside its modules"] += 1
                by[f"[{rip >> 16:x}....]"] += 1
        share = (lambda c: f"{c / n * args.ms:6.2f} ms") if args.ms else (lambda c: f"{100 * c / n:5.1f} %")
        for g, c in groups.most_common():
            if c * 2000 > n:
                print(f"  {share(c)}  {g}")
        print("functions:")
        for f, c in by.most_common(args.top):
            print(f"  {share(c)}  {f[:150]}")
        if inside:
            # (a block starts where a branch lands: its samples are the code from there to the next branch away)
            print(f"blocks of the functions named {args.blocks}:")
            for a, c in inside.most_common(args.top):
                print(f"  {share(c)}  {a:08x}")
        if own:
            print("Dolphin's own code, by the function it was called from:")
            for f, c in own.most_common(args.top):
                print(f"  {share(c)}  {f[:150]}")
        if callers:
            print("callers of the JIT's routines:")
            for f, c in callers.most_common(args.top):
                print(f"  {share(c)}  {f[:150]}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="what", required=True)
    sub.add_parser("dir")
    s = sub.add_parser("sample")
    s.add_argument("--name", required=True, help="dolphin_run.py's --name (a part of Dolphin's command line)")
    s.add_argument("--delay", type=int, default=14, help="seconds after Dolphin is found before sampling starts")
    s.add_argument("--seconds", type=int, default=16)
    r = sub.add_parser("report")
    r.add_argument("--elf", required=True)
    r.add_argument("--ms", type=float, default=0, help="the host time of a frame, to print milliseconds instead of shares")
    r.add_argument("--top", type=int, default=45)
    r.add_argument("--all", action="store_true", help="the other sampled threads' profiles too")
    r.add_argument("--title", metavar="REGEX", help="names of the title's own functions that are in no namespace of its own (its assembly, its file-local functions): counted with the title's own code")
    r.add_argument("--blocks", metavar="NAME", help="also the hottest translated blocks (by address, for addr2line) of the functions whose name has NAME")
    args = parser.parse_args()
    if args.what == "dir":
        # (asked for before a run: the maps and samples of earlier runs go)
        here, win = windows_dir()
        for old in list(here.glob("perf-*.map")) + [here / "samples.txt"]:
            old.unlink(missing_ok=True)
        print(win)
        return 0
    return sample(args) if args.what == "sample" else report(args)


if __name__ == "__main__":
    sys.exit(main())
