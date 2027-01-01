#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Runs a Wii DOL/ELF in Dolphin and reports what it did, for tests and for looking.

It gives Dolphin a user folder of its own (the person's settings stay as they are) with the
OSREPORT log written to a file, optionally a host folder synced in as the virtual SD card (sd:/)
and frame dumping, starts Dolphin on the program, waits until a line appears in the log (or a
time limit), captures the render window to a PNG, prints the program's OSREPORT lines and closes
Dolphin. Works from Linux (Dolphin.exe through WSL interop) and on Windows.

Exit status: 0 when --until was seen (or not asked for) and no --fail line appeared; 1 when a
--fail line appeared; 2 when --until never came; 3 when Dolphin could not be run.

  tools/dolphin_run.py build/wii/tests/wl_console_tests.dol --until "WLT DONE" --fail "^FAIL "

Dolphin.exe: --dolphin, else WL_DOLPHIN, else Documents/Emulators/Dolphin-x64/Dolphin.exe in a
Windows profile, else on Linux dolphin-emu-nogui, dolphin-emu, or the Flathub app (--dolphin flatpak).
Dolphin never shows a window: Dolphin.exe runs on a Windows desktop of its own, Linux's dolphin-emu on
a virtual X display (Xvfb), dolphin-emu-nogui on its headless platform; screenshots are taken from
there (not from dolphin-emu-nogui).

What the program wrote to the card (a log file, a save) is in the run's copy of the card, which Dolphin
writes back when the emulation stops; --sd-out DIR copies out of it what is new or changed since --sd.

--stamp REGEX prints, at the end, the wall-clock second (from Dolphin's start) at which each OSREPORT line
matching it first reached the log, and the seconds since the stamp before: the log is read four times a
second while --stamp is given, so a stamp is at most about a quarter second late. Beside it, the same
difference by Dolphin's own stamp on its log lines (the host's clock, to the millisecond, no poll in it):
the number to compare. A recompiled title's
clocks count emulated time (a capture bench's milliseconds are the same in every Dolphin setting), and a
whole run's wall clock swings by ten seconds with the boot and the card's copy, so an unthrottled run of a
fixed workload is timed by its own lines instead: the capture bench from its first frame to its summary,

  tools/dolphin_run.py halo.dol --mmu --unthrottled --sd SD --stamp 'run 1 frame 0:|summary: [0-9]' ...

(the bench's part: the summary's stamp less the first frame's), a play script by its step lines. A line
that first appeared after the run's end (written as Dolphin closed) is marked so.
"""

import argparse
import base64
import json
import os
import re
import shutil
import signal
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

ON_WINDOWS = os.name == "nt"
# a Linux Dolphin rather than Dolphin.exe through WSL; set by main()
NATIVE = False
FLATPAK_APP = "org.DolphinEmu.dolphin-emu"

# the program's OSREPORT lines, and what Dolphin says when the GPU's commands or the processor go
# wrong (printed as Dolphin's own lines, when they come)
LOGGER_INI = """[Logs]
OSREPORT = True
OSREPORT_HLE = True
BOOT = True
VIDEO = True
COMMANDPROCESSOR = True
GPFIFO = True
PIXELENGINE = True
POWERPC = True
MASTER = True
[Options]
Verbosity = 4
WriteToFile = True
WriteToConsole = False
WriteToWindow = False
"""

# Dolphin runs headless: this Windows build has no Qt platform but "windows" (no offscreen), and Qt
# brings a window it restores off the screens back onto them, so Dolphin is started on a desktop of
# its own (CreateDesktop; a process's windows live on the desktop it was started on and never show on
# the person's). "launch" starts it there, prints its id and waits for it, so the launcher's exit is
# Dolphin's; "close" posts WM_CLOSE to its windows there (closing it is how Dolphin writes the card back)
DESKTOP_PS1 = r"""
param([string]$Mode, [string]$UserFolder, [string]$Exe, [string]$Arguments)
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class Desk {
  public const string Name = "WiiLibsHeadless";
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] public struct STARTUPINFO {
    public int cb; public string lpReserved; public string lpDesktop; public string lpTitle;
    public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
    public short wShowWindow, cbReserved2; public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError; }
  [StructLayout(LayoutKind.Sequential)] public struct PROCESS_INFORMATION {
    public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }
  [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
  public static extern IntPtr CreateDesktop(string name, IntPtr device, IntPtr mode, int flags, uint access, IntPtr sa);
  [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
  public static extern IntPtr OpenDesktop(string name, int flags, bool inherit, uint access);
  public delegate bool Each(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumDesktopWindows(IntPtr desk, Each f, IntPtr l);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
  public static extern bool CreateProcess(string app, string cmd, IntPtr pa, IntPtr ta, bool inherit, uint flags,
    IntPtr env, string dir, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
  [DllImport("kernel32.dll")] public static extern uint WaitForSingleObject(IntPtr h, uint ms);
  [DllImport("kernel32.dll")] public static extern bool GetExitCodeProcess(IntPtr h, out uint code);
  public static int Launch(string exe, string args) {
    // (GENERIC_ALL; the desktop lasts while a handle or a thread on it does)
    IntPtr desk = CreateDesktop(Name, IntPtr.Zero, IntPtr.Zero, 0, 0x10000000, IntPtr.Zero);
    if (desk == IntPtr.Zero) throw new Exception("CreateDesktop failed: " + Marshal.GetLastWin32Error());
    STARTUPINFO si = new STARTUPINFO(); si.cb = Marshal.SizeOf(si); si.lpDesktop = Name;
    PROCESS_INFORMATION pi;
    if (!CreateProcess(null, "\"" + exe + "\" " + args, IntPtr.Zero, IntPtr.Zero, false, 0, IntPtr.Zero, null, ref si, out pi))
      throw new Exception("CreateProcess failed: " + Marshal.GetLastWin32Error());
    Console.WriteLine(pi.dwProcessId); Console.Out.Flush();
    WaitForSingleObject(pi.hProcess, 0xFFFFFFFF);
    uint code; GetExitCodeProcess(pi.hProcess, out code);
    return (int)code;
  }
  public static int Close(uint[] pids) {
    IntPtr desk = OpenDesktop(Name, 0, false, 0x10000000);
    if (desk == IntPtr.Zero) return 0;
    int posted = 0;
    EnumDesktopWindows(desk, (h, l) => {
      uint pid; GetWindowThreadProcessId(h, out pid);
      if (Array.IndexOf(pids, pid) >= 0) { PostMessage(h, 0x0010, IntPtr.Zero, IntPtr.Zero); posted++; }  // WM_CLOSE
      return true; }, IntPtr.Zero);
    return posted;
  }
}
"@
# (the arguments come base64-encoded: PowerShell takes a value that starts with '-' for one of its parameters)
if ($Mode -eq "launch") { exit [Desk]::Launch($Exe, [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($Arguments))) }
$pids = @(Get-CimInstance Win32_Process -Filter "Name='Dolphin.exe'" | Where-Object { $_.CommandLine -like "*$UserFolder*" } |
  ForEach-Object { [uint32]$_.ProcessId })
if ($pids.Count -gt 0) { [Desk]::Close([uint32[]]$pids) }
"""

# The screenshots' helper, on Dolphin's own desktop (a window is seen only from its own desktop) from Dolphin's
# start on: its types compiled and this run's Dolphin found once, it then waits for a request (a file
# shot-N.req in the work folder) and answers it within a poll of 50 ms: PrintWindow on Dolphin's render window
# (it need not be in front) to shot-N.png, "ok <the window's title>" or "error: ..." to shot-N.txt. A capture
# started only at the end (PowerShell's start, Add-Type, the process query: 3-6 s) came after a title's
# power-off had closed Dolphin (2026-10-18..20: "no window of Dolphin on this desktop" in most runs). It ends at
# shot-stop, when Dolphin has exited, or at the limit, saying which in shot-end.txt.
CAPTURE_PS1 = r"""
param([string]$Work, [string]$UserFolder, [int]$Limit)
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Text; using System.Runtime.InteropServices;
public static class Win {
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
  public delegate bool Each(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(Each f, IntPtr l);
  public struct RECT { public int Left, Top, Right, Bottom; }
  // the largest visible window of these processes on this desktop (the render window, not the game list)
  public static IntPtr Largest(uint[] pids) {
    IntPtr best = IntPtr.Zero; long area = 0;
    EnumWindows((h, l) => {
      uint pid; GetWindowThreadProcessId(h, out pid); RECT r;
      if (Array.IndexOf(pids, pid) >= 0 && IsWindowVisible(h) && GetClientRect(h, out r)
          && (long)r.Right * r.Bottom > area) { area = (long)r.Right * r.Bottom; best = h; }
      return true; }, IntPtr.Zero);
    return best;
  }
  public static string Title(IntPtr h) { StringBuilder s = new StringBuilder(256); GetWindowText(h, s, 256); return s.ToString(); }
}
"@
function Answer([string]$Path, [string]$Text) {
  # (written whole, then renamed: the runner reads it as soon as it is there)
  Set-Content -Path "$Path.tmp" -Value $Text
  Move-Item -Force -Path "$Path.tmp" -Destination $Path
}
function Capture([uint32[]]$Ids, [string]$Output) {
  if ($Ids.Count -eq 0) { throw "no Dolphin.exe with this run's user folder (not started, or exited)" }
  $handle = [Win]::Largest($Ids)
  if ($handle -eq [IntPtr]::Zero) { throw "no window of Dolphin $Ids on this desktop (closed: Dolphin stopping?)" }
  $rect = New-Object Win+RECT
  [Win]::GetClientRect($handle, [ref]$rect) | Out-Null
  $bitmap = New-Object System.Drawing.Bitmap ([Math]::Max(1, $rect.Right)), ([Math]::Max(1, $rect.Bottom))
  $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
  $dc = $graphics.GetHdc()
  # PW_CLIENTONLY | PW_RENDERFULLCONTENT: the client area as the GPU drew it
  [Win]::PrintWindow($handle, $dc, 3) | Out-Null
  $graphics.ReleaseHdc($dc)
  $bitmap.Save($Output, [System.Drawing.Imaging.ImageFormat]::Png)
  $graphics.Dispose(); $bitmap.Dispose()
  return [Win]::Title($handle)
}
# (this run's Dolphin: the one given this run's user folder, not another program's; looked up until it is
# there, then kept)
$pattern = "*" + [Management.Automation.WildcardPattern]::Escape($UserFolder) + "*"
$ids = @()
$ended = "the limit of $Limit s"
$clock = [Diagnostics.Stopwatch]::StartNew()
$looked = -1000
while ($clock.Elapsed.TotalSeconds -lt $Limit) {
  if (Test-Path (Join-Path $Work "shot-stop")) { $ended = "stopped"; break }
  if ($clock.ElapsedMilliseconds - $looked -ge 1000) {
    $looked = $clock.ElapsedMilliseconds
    if ($ids.Count -eq 0) {
      $ids = @(Get-CimInstance Win32_Process -Filter "Name='Dolphin.exe'" | Where-Object { $_.CommandLine -like $pattern } |
        ForEach-Object { [uint32]$_.ProcessId })
    } elseif (-not @($ids | Where-Object { Get-Process -Id $_ -ErrorAction SilentlyContinue })) {
      $ended = "Dolphin exited"; break
    }
  }
  foreach ($request in @(Get-ChildItem -Path $Work -Filter "shot-*.req" -ErrorAction SilentlyContinue)) {
    $base = Join-Path $Work $request.BaseName
    Remove-Item -Force $request.FullName
    try { Answer "$base.txt" ("ok " + (Capture ([uint32[]]$ids) "$base.png")) } catch { Answer "$base.txt" "error: $_" }
  }
  Start-Sleep -Milliseconds 50
}
Answer (Join-Path $Work "shot-end.txt") $ended
"""


# The debugger: gdb runs here and reaches Dolphin's GDB stub through a relay on the Windows side
# (stdin/stdout <-> 127.0.0.1:PORT, started over WSL interop's own pipes), so WSL's NAT is no
# obstacle and no port is opened to the network. (The pattern is OpenMMO's mmo/windows/dev.sh.)
RELAY_PS1 = r"""
param([int]$Port)
$c = $null
for ($i = 0; $i -lt 300 -and -not $c; $i++) {
    try { $c = New-Object Net.Sockets.TcpClient('127.0.0.1', $Port) } catch { Start-Sleep -Milliseconds 100 }
}
if (-not $c) { [Console]::Error.WriteLine("relay: nothing on 127.0.0.1:$Port"); exit 1 }
$c.NoDelay = $true
$n = $c.GetStream()
$in = [Console]::OpenStandardInput()
$out = [Console]::OpenStandardOutput()
$a = $in.CopyToAsync($n)
$b = $n.CopyToAsync($out)
[void][Threading.Tasks.Task]::WaitAny(@($a, $b))
$c.Close()
"""

GDB_PORT = 55020


class Shooter:
    """Screenshots of the render window while Dolphin still runs. Dolphin.exe: CAPTURE_PS1 started on Dolphin's
    desktop beside it, asked by a file and answering within 50 ms; a Linux Dolphin: xwd on the virtual display.
    A title's last line is followed by its power-off, which closes Dolphin in a second or two: the shot is taken
    as the line is seen."""

    def __init__(self, work: Path, user: Path, display: str = "", limit: float = 0):
        self.work, self.user, self.display, self.count, self.helper = work, user, display, 0, None
        for old in work.glob("shot-*"):
            old.unlink(missing_ok=True)
        if not NATIVE:
            (work / "capture.ps1").write_text(CAPTURE_PS1)
            self.helper = subprocess.Popen(
                [windows_tool("powershell.exe"), "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                 to_windows(work / "desktop.ps1"), "launch", to_windows(user), "powershell.exe",
                 base64.b64encode(subprocess.list2cmdline(
                     ["-NoProfile", "-ExecutionPolicy", "Bypass", "-File", to_windows(work / "capture.ps1"),
                      to_windows(work), to_windows(user), str(int(limit))]).encode()).decode()],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def shoot(self, output: Path, wait: float = 15) -> tuple[bool, str]:
        """the render window to OUTPUT (left as it was on a failure): (True, its title) or (False, why not)"""
        if NATIVE:
            try:
                output.parent.mkdir(parents=True, exist_ok=True)
                return True, x_screenshot(self.display, output)
            except (ValueError, subprocess.CalledProcessError) as error:
                return False, str(error)
        self.count += 1
        base = self.work / f"shot-{self.count}"
        answer, end = Path(f"{base}.txt"), self.work / "shot-end.txt"
        Path(f"{base}.req").touch()
        # (the helper's start, before its first answer, takes a few seconds)
        deadline = time.monotonic() + wait
        while not answer.exists():
            if end.exists() or time.monotonic() > deadline:
                Path(f"{base}.req").unlink(missing_ok=True)
                why = end.read_text(errors="replace").strip() if end.exists() else f"no answer in {wait:g} s"
                return False, f"the capture helper had ended ({why})"
            time.sleep(0.05)
        text = answer.read_text(errors="replace").strip()
        answer.unlink(missing_ok=True)
        image = Path(f"{base}.png")
        if not text.startswith("ok") or not image.exists() or image.stat().st_size <= 200:
            image.unlink(missing_ok=True)
            return False, text if not text.startswith("ok") else "an empty capture"
        output.parent.mkdir(parents=True, exist_ok=True)
        shutil.move(str(image), output)
        return True, text[2:].strip()

    def stop(self) -> None:
        if self.helper is None:
            return
        (self.work / "shot-stop").touch()
        try:
            self.helper.wait(timeout=10)
        except subprocess.TimeoutExpired:
            self.helper.kill()
        for old in self.work.glob("shot-*"):
            old.unlink(missing_ok=True)


def find_gdb():
    """a gdb that knows PowerPC: WL_GDB, else powerpc-eabi-gdb, gdb-multiarch, or a gdb built for
    every target"""
    if os.environ.get("WL_GDB"):
        return os.environ["WL_GDB"]
    for name in ("powerpc-eabi-gdb", "gdb-multiarch"):
        if shutil.which(name):
            return shutil.which(name)
    gdb = shutil.which("gdb")
    if gdb:
        configuration = subprocess.run([gdb, "--configuration"], capture_output=True, text=True).stdout
        if "--enable-targets=all" in configuration:
            return gdb
    return None


def start_gdb(elf: Path, relay: Path, breakpoints=()):
    """gdb attached to Dolphin's stub (which waits for it before running the program), the
    program let go; returns the process, whose stdin takes further commands"""
    gdb = find_gdb()
    if gdb is None:
        print("dolphin_run.py: no gdb that knows PowerPC (WL_GDB, powerpc-eabi-gdb, gdb-multiarch)",
              file=sys.stderr)
        return None
    if ON_WINDOWS:
        remote = f"target remote 127.0.0.1:{GDB_PORT}"
    else:
        ps = "/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe"
        remote = (f"target remote | cd /mnt/c && {ps} -NoProfile -ExecutionPolicy Bypass "
                  f"-File '{to_windows(relay)}' {GDB_PORT}")
    process = subprocess.Popen([gdb, "-q", "-nx", "-ex", "set pagination off", "-ex", "set confirm off",
                                "-ex", "set architecture powerpc:750", "-ex", f"file {elf}",
                                # (Dolphin's stub answers the trace status query with a bare OK,
                                # which gdb takes for an error)
                                "-ex", "set remote trace-status-packet off",
                                # (PowerShell takes seconds to start the relay: a shorter timeout
                                # sends the first packet again, Dolphin answers both, and every
                                # reply after is one late)
                                "-ex", "set remotetimeout 60", *(["-ex", "set debug remote 1"] if os.environ.get("WL_GDB_DEBUG") else []), "-ex", remote,
                                *(argument for symbol in breakpoints for argument in ("-ex", f"break {symbol}")),
                                "-ex", "continue"],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    return process


# Every libogc thread's backtrace: the stub only shows the CPU, which is often the idle thread
# while the program's threads wait. libogc (tuxedo) links its threads from s_firstThread, each
# with the context it was switched out with; each is loaded into the registers in turn for gdb to
# unwind (the program is not resumed afterwards).
THREADS_GDB = """
set $wl_thread = s_firstThread
set $wl_count = 0
while $wl_thread != 0 && $wl_count < 32
  printf "\\n--- thread %p, state %d, priority %d\\n", $wl_thread, $wl_thread->state, $wl_thread->prio
  if $wl_thread->ctx.gpr[1] != 0
    set $pc = $wl_thread->ctx.pc
    set $lr = $wl_thread->ctx.lr
    set $r1 = $wl_thread->ctx.gpr[1]
    bt 24
  end
  set $wl_thread = $wl_thread->next
  set $wl_count = $wl_count + 1
end
"""


def gdb_backtrace(process) -> str:
    """stops the program (gdb's interrupt) and returns where it is: the CPU's backtrace, then
    every libogc thread's"""
    import signal
    process.send_signal(signal.SIGINT)
    time.sleep(1)
    commands = "printf \"--- the CPU\\n\"\nbt 24\ninfo registers pc lr r1\n" + THREADS_GDB + "kill\nquit\n"
    try:
        output, _ = process.communicate(commands, timeout=120)
    except subprocess.TimeoutExpired:
        process.kill()
        output, _ = process.communicate()
    return output


def dolphin_ini(sd_image: str, sd_folder: str, dump_frames: bool, gdb_port: int = 0, video: str = "",
                panics: bool = False, single_core: bool = False, mmu: bool = False,
                unthrottled: bool = False, dump_audio: bool = False) -> str:
    lines = ["[Interface]", "ConfirmStop = False", f"UsePanicHandlers = {panics}", "ShowLogWindow = False",
             "[Analytics]", "PermissionAsked = True", "Enabled = False",
             # (the render window apart from the game list, at the size screenshots are taken)
             "[Display]", "RenderToMain = False", "RenderWindowAutoSize = False",
             "RenderWindowWidth = 640", "RenderWindowHeight = 480",
             # (the console's own clock: a person's global Dolphin.ini may overclock the CPU, which
             # would make every timing measured here look faster than the console runs)
             "[Core]", "WiiSDCard = True", "WiiSDCardAllowWrites = True",
             "OverclockEnable = False", "Overclock = 1.0",
             *([f"GFXBackend = {video}"] if video else []),
             *(["CPUThread = False"] if single_core else []),
             # (full MMU emulation: page tables and the DSI a miss raises, which a program that maps
             # memory through the page table and handles its faults needs; Dolphin skips it for speed)
             *(["MMU = True"] if mmu else []),
             # (no speed limit: the console's clock and everything the program sees are the same, the
             # emulated hours only pass sooner where the host has the speed to spare)
             *(["EmulationSpeed = 0.0"] if unthrottled else []),
             f"WiiSDCardEnableFolderSync = {'True' if sd_folder else 'False'}",
             "[General]", f"WiiSDCardPath = {sd_image}"]
    if gdb_port:
        # (Dolphin waits for the debugger to connect before it runs the program)
        lines.append(f"GDBPort = {gdb_port}")
    if sd_folder:
        lines.append(f"WiiSDCardSyncFolder = {sd_folder}")
    if dump_frames:
        lines += ["[Movie]", "DumpFrames = True", "DumpFramesSilent = True"]
    if dump_audio:
        # (the audio the console sent out, as WAV files in User/Dump/Audio)
        lines += ["[DSP]", "DumpAudio = True", "DumpAudioSilent = True"]
    return "\n".join(lines) + "\n"


def gfx_ini(dump_frames: bool, widescreen: bool = False, hacks: dict | None = None, fps: bool = True) -> str:
    # CPU access to the EFB on (Dolphin may skip it for speed, and peeks then read 0): programs
    # and tests read pixels back; EFB copies to textures written to RAM, as the console does
    # (Dolphin's default keeps them in its own texture cache only and zeroes the RAM they were to go
    # to, so a copy the CPU reads, such as a render target's image, reads 0), and when the copy
    # runs, not deferred to a later synchronization; --gfx-hack adds or overrides [Hacks] entries
    sections = {"Hacks": {"EFBAccessEnable": "True", "EFBToTextureEnable": "False", "DeferEFBCopies": "False"},
                # (the window, and so the capture, in the TV's shape: 1 forces 16:9, 2 forces 4:3)
                "Settings": {"AspectRatio": str(1 if widescreen else 2)}}
    if dump_frames:
        sections["Settings"]["DumpFramesAsImages"] = "True"
    if fps:
        # (Dolphin's frame counter drawn in the window's corner: this Dolphin has no title-bar counter; a
        # --screenshot run leaves it out, as the screenshot is the window)
        sections["Settings"]["ShowFPS"] = "True"
    for name, value in (hacks or {}).items():
        section, _, key = name.rpartition(".")  # "Settings.CPUCull" names its section, "X" means [Hacks]
        sections.setdefault(section or "Hacks", {})[key] = value
    return "".join(f"[{section}]\n" + "".join(f"{key} = {value}\n" for key, value in entries.items())
                   for section, entries in sections.items())


def windows_tool(name: str) -> str:
    """a Windows program by name, from System32 when WSL's PATH lacks Windows' directories (as it
    can after a restart, or with appendWindowsPath off)"""
    if ON_WINDOWS or shutil.which(name):
        return name
    for folder in ("/mnt/c/Windows/System32", "/mnt/c/Windows/System32/WindowsPowerShell/v1.0"):
        candidate = Path(folder) / name
        if candidate.exists():
            return str(candidate)
    return name


def to_windows(path: Path) -> str:
    if ON_WINDOWS or NATIVE:
        return str(path)
    return subprocess.run(["wslpath", "-w", str(path)], capture_output=True, text=True,
                          check=True).stdout.strip()


def windows_temp() -> Path:
    if ON_WINDOWS:
        return Path(os.environ["TEMP"])
    temp = subprocess.run([windows_tool("cmd.exe"), "/c", "echo %TEMP%"], capture_output=True, text=True,
                          cwd="/mnt/c").stdout.strip()
    return Path(subprocess.run(["wslpath", "-u", temp], capture_output=True, text=True,
                               check=True).stdout.strip())


def find_dolphin(explicit) -> Path:
    if explicit:
        return Path(explicit)
    if os.environ.get("WL_DOLPHIN"):
        return Path(os.environ["WL_DOLPHIN"])
    users = Path("C:/Users") if ON_WINDOWS else Path("/mnt/c/Users")
    candidates = sorted(users.glob("*/Documents/Emulators/Dolphin-x64/Dolphin.exe"))
    if not candidates and not ON_WINDOWS:
        for name in ("dolphin-emu-nogui", "dolphin-emu"):
            if shutil.which(name):
                return Path(shutil.which(name))
        if subprocess.run(["flatpak", "info", FLATPAK_APP], capture_output=True).returncode == 0:
            return Path("flatpak")
    if not candidates:
        sys.exit("dolphin_run.py: no Dolphin.exe, dolphin-emu or Flathub Dolphin; pass --dolphin or set WL_DOLPHIN")
    return candidates[0]


def copy_tree(source: Path, destination: Path) -> None:
    """contents only: a Windows drive mounted in WSL refuses the permission bits copytree copies, and the setting of
    a file's times. A record beside the copy (<destination>.copied.json) keeps, for each file copied, its source's size
    and time and the copy's own time just after it was written. A file whose source and copy both still match is kept,
    so a large card (a game's data) is copied once, not at every run; what the source lacks is removed. A file a run
    wrote (Dolphin syncs the card back into the copy when it stops) has another time and is copied again, so what an
    earlier run wrote, or left half written, never reaches the next run"""
    record_path = destination.with_name(destination.name + ".copied.json")
    try:
        record = json.loads(record_path.read_text())
    except (FileNotFoundError, ValueError):
        record = {}
    copied = {}
    wanted = set()
    for path in sorted(source.rglob("*")):
        relative = path.relative_to(source)
        wanted.add(relative)
        target = destination / relative
        if path.is_dir():
            target.mkdir(parents=True, exist_ok=True)
            continue
        status = path.stat()
        key = relative.as_posix()
        try:
            present = target.stat()
            if record.get(key) == [status.st_size, status.st_mtime_ns, present.st_mtime_ns]:
                copied[key] = record[key]
                continue
        except FileNotFoundError:
            pass
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, target)
        copied[key] = [status.st_size, status.st_mtime_ns, target.stat().st_mtime_ns]
    for path in sorted(destination.rglob("*"), reverse=True):
        if path.relative_to(destination) not in wanted:
            if path.is_dir():
                shutil.rmtree(path, ignore_errors=True)
            else:
                path.unlink(missing_ok=True)
    record_path.write_text(json.dumps(copied))


SMALL_FILE = 16 << 20  # (a PS2 memory card is 8.25 MB)


def card_changes(source: Path, card: Path):
    """the files of the card (a folder) that are not in source (a folder) or differ from its: a different
    size, or for a file of 16 MiB or less different bytes. A larger file of the same size counts as the same
    (a game's data is not read twice at every run; Dolphin may write every file back with a new time, so
    times say nothing). Relative paths, in order."""
    changed = []
    for path in sorted(card.rglob("*")):
        if path.is_dir():
            continue
        relative = path.relative_to(card)
        original = source / relative
        if not original.is_file():
            changed.append(relative)
            continue
        size = path.stat().st_size
        if size != original.stat().st_size:
            changed.append(relative)
        elif size <= SMALL_FILE and path.read_bytes() != original.read_bytes():
            changed.append(relative)
    return changed


def copy_out(source: Path, card: Path, destination: Path):
    """what the program changed on the card, copied to destination (the folders it is in made), nothing else
    removed or overwritten but the files themselves; the relative paths copied"""
    changed = card_changes(source, card)
    for relative in changed:
        target = destination / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(card / relative, target)
    return changed


def ours(user_folder: str) -> str:
    """PowerShell for this run's Dolphin processes: those given this run's user folder (--name),
    so that runs of other programs, or other people's Dolphins, are left alone"""
    escaped = user_folder.replace("'", "''")
    return ("Get-CimInstance Win32_Process -Filter \"Name='Dolphin.exe'\" | "
            f"Where-Object {{ $_.CommandLine -like '*{escaped}*' }}")


def kill_dolphin(user_folder: str) -> None:
    subprocess.run([windows_tool("powershell.exe"), "-NoProfile", "-Command",
                    f"{ours(user_folder)} | ForEach-Object {{ Stop-Process -Id $_.ProcessId -Force }}"],
                   capture_output=True)


def close_dolphin(user_folder: str, script: Path, seconds: float = 15) -> None:
    """stops the emulation as closing its window does (ConfirmStop is off), so that Dolphin writes
    the SD card's folder back: WM_CLOSE to its windows on its own desktop (DESKTOP_PS1); killed if it
    has not gone in time"""
    subprocess.run([windows_tool("powershell.exe"), "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                    to_windows(script), "close", user_folder], capture_output=True)
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        running = subprocess.run([windows_tool("powershell.exe"), "-NoProfile", "-Command",
                                  f"@({ours(user_folder)}).Count"], capture_output=True, text=True)
        if running.stdout.strip() in ("0", ""):
            return
        time.sleep(0.5)
    kill_dolphin(user_folder)


def native_command(dolphin: Path, work: Path):
    """how a Linux Dolphin starts with no window of its own: dolphin-emu-nogui on its headless platform, the Qt
    dolphin-emu on X11 (a virtual display, start_xvfb), the Flathub app the same, seeing only the run's folder"""
    if dolphin.name == "dolphin-emu-nogui":
        return [str(dolphin), "-p", "headless"]
    if str(dolphin) == "flatpak":
        # (no session bus: Qt's desktop-portal call never answers without a desktop, 25 s lost)
        return ["flatpak", "run", "--no-session-bus", "--nosocket=wayland", f"--filesystem={work}",
                "--env=QT_QPA_PLATFORM=xcb", FLATPAK_APP]
    return [str(dolphin), "-platform", "xcb"]


def sandboxed_dolphins(user: Path):
    """the Flathub app's Dolphin processes of one run, found by the user folder on their command line (the sandbox
    gives them process numbers the host sees and can signal)"""
    found = []
    for entry in Path("/proc").iterdir():
        if not entry.name.isdigit() or int(entry.name) == os.getpid():
            continue
        try:
            argv = (entry / "cmdline").read_bytes().split(b"\0")
        except OSError:
            continue
        if argv and Path(argv[0].decode(errors="replace")).name == "dolphin-emu" and str(user).encode() in argv:
            found.append(int(entry.name))
    return found


def remove_tree(path: Path) -> None:
    """a run's copy gone, its read-only parts too (a staging's read-only master files, such as the hard disk's
    checkpoints, keep their modes in the copy: shutil.rmtree alone left 2 GB a Linux run behind)"""
    def unlock(function, name, _exc):
        try:
            os.chmod(os.path.dirname(name) or ".", 0o755)
            if os.path.isdir(name):
                os.chmod(name, 0o755)
            function(name)
        except OSError:
            pass

    shutil.rmtree(path, onexc=unlock)


def start_xvfb():
    """a virtual X display (Xvfb) for a Linux Dolphin's windows, nothing on the screen; the X server and its
    display's name"""
    if not shutil.which("Xvfb"):
        sys.exit("dolphin_run.py: Linux's dolphin-emu runs on Xvfb (the xvfb package), which is not installed")
    read, write = os.pipe()
    server = subprocess.Popen(["Xvfb", "-displayfd", str(write), "-screen", "0", "1024x768x24", "-nolisten", "tcp"],
                              pass_fds=(write,), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    os.close(write)
    with os.fdopen(read) as number:
        return server, f":{number.readline().strip()}"


def xwd_to_png(xwd: bytes, output: Path) -> None:
    """an xwd dump of a 24- or 32-bit TrueColor window (ZPixmap) written as an RGB PNG"""
    header = struct.unpack(">25I", xwd[:100])
    size, width, height, byte_order, bits, line = header[0], header[4], header[5], header[7], header[11], header[12]
    masks, colours = header[14:17], header[19]
    if header[2] != 2 or bits not in (24, 32):
        raise ValueError(f"an xwd dump of {bits} bits a pixel, format {header[2]}")
    pixels = xwd[size + 12 * colours:]
    shifts = [(mask & -mask).bit_length() - 1 for mask in masks]
    step, order = bits // 8, "little" if byte_order == 0 else "big"
    rows = bytearray()
    for y in range(height):
        rows.append(0)
        row = pixels[y * line:y * line + width * step]
        for x in range(0, width * step, step):
            value = int.from_bytes(row[x:x + step], order)
            rows += bytes((value & mask) >> shift for mask, shift in zip(masks, shifts))

    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    output.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                       + chunk(b"IDAT", zlib.compress(bytes(rows))) + chunk(b"IEND", b""))


def x_screenshot(display: str, output: Path) -> str:
    """the render window on a virtual X display (its title has Dolphin's ' | backend' parts), as a PNG; its title"""
    tree = subprocess.run(["xwininfo", "-root", "-children", "-display", display], capture_output=True,
                          text=True).stdout
    windows = re.findall(r'^\s+(0x[0-9a-f]+) "([^"]*\| [^"]*)"', tree, re.M)
    if not windows:
        raise ValueError("no render window on the virtual display")
    dump = subprocess.run(["xwd", "-silent", "-id", windows[0][0], "-display", display], capture_output=True,
                          check=True).stdout
    xwd_to_png(dump, output)
    return windows[0][1]


def dolphin_messages(log: Path, most: int = 24):
    """Dolphin's own warnings and errors, each kind once with how many times it came (an invalid
    access in a loop logs millions): the first of each, its numbers and addresses aside"""
    if not log.exists():
        return []
    kinds = {}
    order = []
    with log.open(errors="replace") as lines:
        for line in lines:
            if "OSREPORT" in line or ("E[" not in line and "W[" not in line):
                continue
            line = line.rstrip()
            text = line.split(": ", 1)[-1] if " W[" in line or " E[" in line else line
            kind = re.sub(r"0x[0-9a-fA-F]+|\b\d+\b", "#", text)
            if kind not in kinds:
                kinds[kind] = [line, 0]
                order.append(kind)
            kinds[kind][1] += 1
    messages = []
    for kind in order[:most]:
        first, count = kinds[kind]
        messages.append(first if count == 1 else f"{first} (and {count - 1} more like it)")
    if len(order) > most:
        messages.append(f"... {len(order) - most} more kinds of message")
    return messages


class RunWatch:
    """when a run ends early: a --fail line ends it grace seconds later (what the program writes after it, a freeze
    watch's profile, still reaches the log); no new line for idle seconds ends it at once (a hang that stops the
    program's own watchers too). update() is given the log's lines and the time, and says why it changed course"""

    def __init__(self, fail, grace: float, idle: float, started: float, deadline: float, boot: float = 0):
        self.fail, self.grace, self.idle, self.boot = fail, grace, idle, boot
        self.started, self.deadline = started, deadline
        self.failed = self.idle_ended = False
        self.count, self.changed = 0, started

    def update(self, lines, now: float) -> str:
        if len(lines) != self.count:
            self.count, self.changed = len(lines), now
        if not self.failed and self.fail is not None and any(self.fail.search(line) for line in lines):
            self.failed = True
            self.deadline = min(self.deadline, now + self.grace)
            return f"a --fail line after {now - self.started:.0f} s; ending the run in {self.grace:g} s"
        # (before the first line, boot seconds: a Dolphin that draws on the processor takes minutes to start)
        limit = self.idle if self.count else max(self.idle, self.boot)
        if self.idle and now - self.changed > limit:
            self.failed = self.idle_ended = True
            return f"no new OSREPORT line for {limit:g} s; ending the run"
        return ""


# Dolphin's own stamp on a log line: the host's wall clock as minutes, seconds and milliseconds of the hour
LOG_CLOCK = re.compile(r"^(\d+):(\d\d):(\d\d\d) ")


class LineStamps:
    """--stamp: the wall-clock second at which each log line matching `pattern` first appeared, counted from
    `started`, and Dolphin's own stamp on it (its log's clock, to the millisecond: no poll in it). update() is
    given the log's complete OSREPORT lines as Dolphin wrote them (complete_lines: a line still being written
    is left for the next look) and the time; report() gives the lines to print"""

    def __init__(self, pattern, started: float):
        self.pattern, self.started = pattern, started
        self.seen = 0
        self.stamps = []  # (seconds, Dolphin's clock in seconds of the hour or None, line, after the run's end)

    def update(self, lines, now: float, late: bool = False) -> None:
        for raw in lines[self.seen:]:
            line = raw.split("]: ", 1)[-1]
            if self.pattern.search(line):
                clock = LOG_CLOCK.match(raw)
                at = int(clock[1]) * 60 + int(clock[2]) + int(clock[3]) / 1000 if clock else None
                self.stamps.append((now - self.started, at, line, late))
        self.seen = max(self.seen, len(lines))

    def report(self):
        out, before = [], None
        for seconds, at, line, late in self.stamps:
            since = ""
            if before is not None:
                since = f" (+{seconds - before[0]:.2f}"
                if at is not None and before[1] is not None:
                    since += f"; log clock +{(at - before[1]) % 3600:.3f}"
                since += ")"
            mark = " (after the run's end: at most)" if late else ""
            out.append(f"stamp {seconds:8.2f} s{since}{mark}: {line}")
            before = (seconds, at)
        if len(self.stamps) >= 2:
            first, last = self.stamps[0], self.stamps[-1]
            span = f"stamps: {len(self.stamps)} lines, {last[0] - first[0]:.2f} s from the first to the last"
            if first[1] is not None and last[1] is not None:
                span += f" (Dolphin's log clock: {(last[1] - first[1]) % 3600:.3f} s)"
            out.append(span)
        elif not self.stamps:
            out.append("stamps: no line matched --stamp")
        return out


def complete_lines(log: Path, whole: bool = False):
    """the OSREPORT lines of the log as Dolphin wrote them (its stamp first), without a last line that is
    still being written (unless `whole`: Dolphin has stopped)"""
    if not log.exists():
        return []
    text = log.read_text(errors="replace")
    if not whole and not text.endswith("\n"):
        text = text[:text.rfind("\n") + 1]
    return [line for line in text.splitlines() if "OSREPORT" in line]


def osreport_lines(log: Path):
    if not log.exists():
        return []
    return [line.split("]: ", 1)[-1] for line in log.read_text(errors="replace").splitlines()
            if "OSREPORT" in line]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("program", type=Path, help="the .dol or .elf to boot")
    parser.add_argument("--dolphin", help="Dolphin.exe (default: WL_DOLPHIN, else Documents/Emulators/Dolphin-x64)")
    parser.add_argument("--seconds", type=float, default=30, help="the longest to wait (default 30)")
    parser.add_argument("--until", help="stop once an OSREPORT line contains this text")
    parser.add_argument("--fail", help="a regular expression; an OSREPORT line matching it fails the run and ends it "
                                       "--fail-grace seconds later (a recompiled title's freeze, stall and crash "
                                       "reports: 'freeze: no new frame|stall: no scheduling|GUEST CRASH|script stopped at line|\\*\\*\\* CRASH')")
    parser.add_argument("--fail-grace", type=float, default=15,
                        help="seconds a run goes on after a --fail line, so what the program writes after it (a "
                             "freeze watch's 10 s profile) reaches the log (default 15)")
    parser.add_argument("--idle", type=float, default=0,
                        help="end the run, failed, when no new OSREPORT line comes for this many seconds (a hang that "
                             "stops the program's own watchers too); 0, the default, never")
    parser.add_argument("--boot-idle", type=float, default=None,
                        help="--idle's allowance before the program's first OSREPORT line; by default 600 s for the "
                             "Flathub app (it sees no GPU under WSL: Vulkan on the processor, about 2 minutes to start "
                             "on a busy machine), else --idle's")
    parser.add_argument("--sd", type=Path, help="a folder synced in as the virtual SD card (sd:/)")
    parser.add_argument("--sd-out", type=Path, metavar="DIR",
                        help="after the run, copy here what the program wrote to the card (files new or changed "
                             "since --sd, with their folders): a log, a save")
    parser.add_argument("--screenshot", type=Path,
                        help="save the render window here (PNG): at the end, or as the --until line is seen and again "
                             "2 s later (the later one kept while Dolphin is still there)")
    parser.add_argument("--single-core", action="store_true",
                        help="the GPU emulated on the CPU's thread (slower; no CPU/GPU races)")
    parser.add_argument("--mmu", action="store_true",
                        help="Dolphin's full MMU emulation (page tables, and a DSI on a miss)")
    parser.add_argument("--dump-audio", type=Path, metavar="DIR",
                        help="copy the audio the console sent out (Dolphin's WAV dumps) into this folder")
    parser.add_argument("--unthrottled", action="store_true",
                        help="no speed limit: a long run finishes sooner, the program sees no difference")
    parser.add_argument("--keep-work", action="store_true",
                        help="keep the run's copies (the card's folder and image, the program, the dumps) in its "
                             "work folder; by default they are deleted when the run ends, keeping the logs")
    parser.add_argument("--panics", action="store_true",
                        help="show Dolphin's panic messages (they stop the emulation until answered)")
    parser.add_argument("--wii-aspect", choices=("4:3", "16:9"), default="4:3",
                        help="the TV's shape the console's settings give programs (default 4:3)")
    parser.add_argument("--wii-progressive", action="store_true",
                        help="the console's 480p setting on (SYSCONF IPL.PGS; Dolphin always reports a component cable)")
    parser.add_argument("--wii-eurgb60", choices=("on", "off"), default=None,
                        help="the console's EuRGB60 setting (SYSCONF IPL.E60); it matters only in a PAL region "
                             "(a PAL NAND: Dolphin's region setting), where off gives 576i at 50 Hz")
    parser.add_argument("--video", default="Vulkan",
                        help="Dolphin's video backend (Vulkan, D3D, D3D12, OGL, or '' for Dolphin's own; default "
                             "Vulkan: long runs on Direct3D 11 have reset the GPU's driver)")
    parser.add_argument("--dump-frames", type=Path, help="dump every frame as PNGs into this folder")
    parser.add_argument("--gfx-hack", action="append", default=[], metavar="NAME=VALUE",
                        help="a GFX.ini entry, added or overriding the defaults: NAME=VALUE in [Hacks] (EFBAccessEnable, "
                             "EFBToTextureEnable and DeferEFBCopies by default), SECTION.NAME=VALUE in another "
                             "section, e.g. Settings.CPUCull=False; repeatable")
    parser.add_argument("--config", action="append", default=[], metavar="SYSTEM.SECTION.KEY=VALUE",
                        help="a Dolphin setting for this run (Dolphin's -C), e.g. Dolphin.Core.RAMOverrideEnable=True; "
                             "repeatable")
    parser.add_argument("--stamp", metavar="REGEX",
                        help="print the wall-clock second (from Dolphin's start) at which each OSREPORT line matching "
                             "this first appeared: an unthrottled bench timed by its own lines, not by the boot")
    parser.add_argument("--name", default="wl-dolphin", help="the work folder's name under %%TEMP%%")
    parser.add_argument("--break", dest="break_at", action="append", default=[], metavar="SYMBOL",
                        help="with --backtrace: stop there (exit, abort, a function); the backtrace is then "
                             "of where it stopped")
    parser.add_argument("--backtrace", type=Path, metavar="ELF",
                        help="run under gdb, through Dolphin's GDB stub, with this ELF's symbols; at the end, stop "
                             "the program and print its backtrace and registers")
    args = parser.parse_args()
    if args.sd_out and not args.sd:
        parser.error("--sd-out needs --sd (the card it copies the changes of)")

    dolphin = find_dolphin(args.dolphin)
    global NATIVE
    NATIVE = not ON_WINDOWS and dolphin.suffix.lower() != ".exe"
    if NATIVE and args.backtrace:
        parser.error("--backtrace needs Dolphin.exe")
    if NATIVE and args.screenshot and dolphin.name == "dolphin-emu-nogui":
        parser.error("--screenshot needs dolphin-emu or the Flathub app (dolphin-emu-nogui has no window)")
    # (Linux: the user's cache rather than /tmp, which can be in memory; a staging's copy is gigabytes)
    work = (Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache") / "wl-dolphin" if NATIVE
            else windows_temp()) / args.name
    user = work / "user"
    if user.exists():
        shutil.rmtree(user / "Dump", ignore_errors=True)
    (user / "Config").mkdir(parents=True, exist_ok=True)
    sd_folder = ""
    if args.sd:
        # Dolphin builds the card from the folder at boot; a copy beside it keeps the source safe
        # from the sync back
        synced = work / "sd"
        synced.mkdir(parents=True, exist_ok=True)
        copy_tree(args.sd, synced)
        sd_folder = to_windows(synced)
    (user / "Config" / "Logger.ini").write_text(LOGGER_INI)
    (user / "Config" / "Dolphin.ini").write_text(dolphin_ini(to_windows(work / "sd.raw"), sd_folder,
                                                              bool(args.dump_frames),
                                                              GDB_PORT if args.backtrace else 0, args.video,
                                                              args.panics, args.single_core, args.mmu,
                                                              args.unthrottled, bool(args.dump_audio)))
    hacks = dict(item.split("=", 1) for item in args.gfx_hack)
    (user / "Config" / "GFX.ini").write_text(gfx_ini(bool(args.dump_frames), args.wii_aspect == "16:9", hacks,
                                                     fps=not args.screenshot))
    log = user / "Logs" / "dolphin.log"
    if log.exists():
        log.unlink()
    program = work / args.program.name
    shutil.copyfile(args.program, program)
    if not NATIVE:
        (work / "desktop.ps1").write_text(DESKTOP_PS1)
    xvfb = None
    if not NATIVE:
        kill_dolphin(to_windows(user))
    arguments = ["-u", to_windows(user), *([] if dolphin.name == "dolphin-emu-nogui" else ["-b"]),
                 # (the console's TV shape, SYSCONF's IPL.AR, which programs read)
                 "-C", f"SYSCONF.IPL.AR={1 if args.wii_aspect == '16:9' else 0}",
                 *(["-C", "SYSCONF.IPL.PGS=1"] if args.wii_progressive else []),
                 *(["-C", f"SYSCONF.IPL.E60={1 if args.wii_eurgb60 == 'on' else 0}"] if args.wii_eurgb60 else []),
                 *(item for setting in args.config for item in ("-C", setting)),
                 "-e", to_windows(program)]
    try:
        if NATIVE:
            environment = dict(os.environ)
            environment.pop("WAYLAND_DISPLAY", None)
            if dolphin.name != "dolphin-emu-nogui":
                xvfb, environment["DISPLAY"] = start_xvfb()
            process = subprocess.Popen([*native_command(dolphin, work), *arguments], env=environment,
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        else:
            # (headless: Dolphin on a desktop of its own; the launcher waits for it, so its exit is Dolphin's)
            process = subprocess.Popen([windows_tool("powershell.exe"), "-NoProfile", "-ExecutionPolicy", "Bypass",
                                        "-File", to_windows(work / "desktop.ps1"), "launch", to_windows(user),
                                        to_windows(dolphin),
                                        base64.b64encode(subprocess.list2cmdline(arguments).encode()).decode()],
                                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    except OSError as error:
        print(f"dolphin_run.py: {error}", file=sys.stderr)
        return 3
    shooter = None
    if args.screenshot and not (NATIVE and dolphin.name == "dolphin-emu-nogui"):
        shooter = Shooter(work, user, environment.get("DISPLAY", "") if NATIVE else "", args.seconds + 600)
    shot, shot_note = False, ""
    debugger = None
    if args.backtrace:
        (work / "relay.ps1").write_text(RELAY_PS1)
        debugger = start_gdb(args.backtrace, work / "relay.ps1", args.break_at)
    fail = re.compile(args.fail) if args.fail else None
    seen_until = args.until is None
    failed = False
    started = time.monotonic()
    deadline = started + args.seconds
    boot_idle = args.boot_idle if args.boot_idle is not None else (600 if str(dolphin) == "flatpak" else 0)
    watch = RunWatch(fail, args.fail_grace, args.idle, started, deadline, boot_idle)
    stamps = LineStamps(re.compile(args.stamp), started) if args.stamp else None
    while time.monotonic() < watch.deadline and process.poll() is None:
        if stamps is not None:
            stamps.update(complete_lines(log), time.monotonic())
        lines = osreport_lines(log)
        note = watch.update(lines, time.monotonic())
        if note:
            print(f"dolphin_run.py: {note}", file=sys.stderr)
        failed = watch.failed
        if watch.idle_ended:
            break
        if args.until and any(args.until in line for line in lines):
            seen_until = True
            if shooter is not None:
                # (at once: the line may be a title's last, its power-off next; the shot after 2 s replaces it)
                shot, shot_note = shooter.shoot(args.screenshot)
            time.sleep(2)  # the frame after it reaches the screen
            break
        if shooter is not None and args.until and stamps is None:
            # (the --until line seen within a quarter second, while the window is still there)
            time.sleep(0.25)
        elif stamps is not None:
            # (four looks a second: a stamp a quarter second late at most)
            for _ in range(4):
                time.sleep(0.25)
                stamps.update(complete_lines(log), time.monotonic())
        else:
            time.sleep(1)

    if stamps is not None:
        stamps.update(complete_lines(log), time.monotonic())
    exited = process.poll() is not None
    if exited and not seen_until:
        print(f"dolphin_run.py: Dolphin exited by itself after {time.monotonic() - started:.0f} s (the program "
              "stopped or reset, or crashed into a panic screen that reloads, or Dolphin failed)", file=sys.stderr)
    if debugger is not None:
        print("backtrace:")
        for line in gdb_backtrace(debugger).splitlines():
            if line.strip() and not line.startswith(("warning:", "Type ", "For help")):
                print(f"  {line}")
    if shooter is not None:
        later, note = shooter.shoot(args.screenshot)
        if later or not shot:
            shot, shot_note = later, note
        elif shot:
            shot_note += f" (as --until was seen; 2 s later: {note})"
        if shot:
            print(f"screenshot: {args.screenshot} ({shot_note})")
        else:
            print(f"no screenshot: {shot_note}" + (" (Dolphin had exited by itself)" if exited else ""), file=sys.stderr)
        shooter.stop()
    if NATIVE:
        # (Dolphin stops the emulation on SIGINT, writing the card back; `flatpak run` does not pass it on, so the
        # sandbox's Dolphin is told by its own process number)
        for pid in sandboxed_dolphins(user) if str(dolphin) == "flatpak" else [process.pid]:
            os.kill(pid, signal.SIGINT)
    else:
        close_dolphin(to_windows(user), work / "desktop.ps1")
    try:
        process.wait(timeout=30)
    except subprocess.TimeoutExpired:
        process.kill()
    if NATIVE and str(dolphin) == "flatpak":
        # (killing `flatpak run` leaves the sandbox running: a Dolphin with no display, on until the machine stops)
        for pid in sandboxed_dolphins(user):
            os.kill(pid, signal.SIGKILL)
    if xvfb is not None:
        xvfb.terminate()
    if args.sd_out:
        # (Dolphin wrote the card back to the run's copy as it stopped)
        copied = copy_out(args.sd, work / "sd", args.sd_out)
        print(f"sd out: {len(copied)} files in {args.sd_out}" + "".join(f"\n  {relative}" for relative in copied[:20]))
    if args.dump_frames:
        frames = sorted((user / "Dump" / "Frames").glob("*.png"))
        args.dump_frames.mkdir(parents=True, exist_ok=True)
        for frame in frames:
            try:
                shutil.copyfile(frame, args.dump_frames / frame.name)
            except FileNotFoundError:  # (removed under us: another run with the same --name started)
                pass
        print(f"frames: {len(frames)} in {args.dump_frames}")
    if args.dump_audio:
        waves = sorted((user / "Dump" / "Audio").glob("*.wav"))
        args.dump_audio.mkdir(parents=True, exist_ok=True)
        for wave in waves:
            shutil.copyfile(wave, args.dump_audio / wave.name)
        print(f"audio: {len(waves)} files in {args.dump_audio}")
    if not args.keep_work:
        # the run's copies (the card's folder, its image, the program, the dumps) are gigabytes per
        # run name and are made again by the next run; the logs and the configuration stay
        for path in (work / "sd", work / "sd.copied.json", work / "sd.raw", program, user / "Dump"):
            if path.is_dir():
                remove_tree(path)
            elif path.exists():
                path.unlink(missing_ok=True)

    lines = osreport_lines(log)
    for line in lines:
        print(line)
    for line in dolphin_messages(log):
        print(f"dolphin: {line}")
    if stamps is not None:
        stamps.update(complete_lines(log, whole=True), time.monotonic(), late=True)
        for line in stamps.report():
            print(f"dolphin_run.py: {line}")
    # the wall-clock length: an unthrottled run of a fixed workload (a capture bench) is compared by it, since the
    # title's own clocks count emulated time and cannot see Dolphin's core mode or settings
    print(f"dolphin_run.py: the run took {time.monotonic() - started:.1f} s of wall-clock time")
    if fail is not None and any(fail.search(line) for line in lines):
        failed = True
    if failed:
        return 1
    if not seen_until:
        print(f"dolphin_run.py: '{args.until}' never appeared in {args.seconds:g} s", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
