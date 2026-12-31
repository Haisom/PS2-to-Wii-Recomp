"""Orchestrate the experimental devkitPPC build in a private directory."""

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]


def digest(path):
    sha = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1024 * 1024), b""):
            sha.update(block)
    return sha.hexdigest()


def host_tools(sdk):
    """The cross compiler and make of a devkitPro installation: its own on Windows, the system's make elsewhere."""
    compiler = sdk / "devkitPPC/bin/powerpc-eabi-g++"
    bundled = sdk / "msys2/usr/bin/make.exe"
    if compiler.with_name(compiler.name + ".exe").is_file():
        return compiler.with_name(compiler.name + ".exe"), bundled
    return compiler, Path(shutil.which("make") or "make")


def validate_output(folder):
    folder = folder.resolve()
    if folder.is_relative_to(ROOT) or any((p / ".git").exists() for p in folder.parents):
        raise ValueError("Choose a private output directory outside Git")
    if folder.exists():
        raise ValueError(f"Choose a new output directory. Already exists: {folder}")
    # The Makefile and devkitPPC rules pass these paths through MSYS.
    if not re.fullmatch(r"[A-Za-z0-9_:./-]+", folder.as_posix()):
        raise ValueError("Use a simple output path without spaces or shell characters")
    return folder


def build(args):
    output = validate_output(args.output)
    iso, tool, sdk = args.iso.resolve(), args.recompiler.resolve(), args.devkitpro.resolve()
    compiler, make = host_tools(sdk)
    for path in (iso, tool, make, compiler, sdk / "devkitPPC/wii_rules"):
        if not path.is_file():
            raise ValueError(f"Missing required input or tool: {path}")
    if not 1 <= args.jobs <= 32 or not (1 << 20) <= args.slot_bytes <= (64 << 20):
        raise ValueError("Use 1 to 32 jobs and a planning size between 1 and 64 MiB")
    if args.units_per_chunk is not None and args.units_per_chunk < 1:
        raise ValueError("--units-per-chunk must be positive")
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("PS2WII_")}
    env.update(DEVKITPRO=sdk.as_posix(), DEVKITPPC=(sdk / "devkitPPC").as_posix(),
               CXX="powerpc-eabi-g++", PYTHON=Path(sys.executable).as_posix(), PS2WII_GENERATED=(output / "ee/generated").as_posix(),
               PS2WII_GAME_OBJECTS=(output / "ee-objects").as_posix(),
               PS2WII_OVERLAY_PLAN=(output / "plan").as_posix(),
               PS2WII_IOP_GENERATED=(output / "iop-generated").as_posix(),
               PS2WII_BUILD_ROOT=(output / "wii-build").as_posix())
    env["PATH"] = os.pathsep.join([str(compiler.parent), str(Path(sys.executable).parent), env.get("PATH", "")])
    if os.environ.get("PS2WII_CATALOG"):
        env["PS2WII_CATALOG"] = str(Path(os.environ["PS2WII_CATALOG"]).resolve())
    output.mkdir(parents=True)
    report = {"format_version": 1, "status": "building_diagnostic", "steps": [], "ee_unit_kib": args.ee_unit_kib,
              "gameplay_verified": False, "disc_sha256": digest(iso), "recompiler_sha256": digest(tool)}

    def record():
        tmp = output / "build-state.tmp"
        tmp.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        os.replace(tmp, output / "build-state.json")

    def step(name, *cmd):
        log = output / (name + ".log")
        report["current"] = name
        record()
        print(f"[{name}] {log}", flush=True)
        try:
            with log.open("xb") as stream:
                result = subprocess.run(list(map(str, cmd)), cwd=ROOT, env=env, stdout=stream, stderr=subprocess.STDOUT)
        except OSError as exc:
            report.update(status="stopped", error=str(exc))
            record()
            raise
        if result.returncode:
            report.update(status="stopped", exit_code=result.returncode)
            record()
            with log.open("rb") as stream:
                stream.seek(max(0, log.stat().st_size - 800))
                detail = stream.read().decode("utf-8", "replace").strip()
            raise ValueError(f"{name} failed. See {log}\n{detail}")
        report["steps"].append(name)
        record()

    cli = [sys.executable, "-u", "ps2wii.py"]
    modules = output / "inputs/runtime-candidates"
    step("modules", *cli, "extract-candidates", iso, "--output", output / "inputs")
    step("boot", *cli, "scaffold", iso, "--output", output / "title")
    step("link-irx", sys.executable, "tools/ioprecomp/link_irx.py", modules, "--output", output / "linked")
    step("translate-iop", sys.executable, "tools/ioprecomp/ioprecomp.py", "--strict-aot", output / "linked",
         output / "iop-generated")
    runtime = ["--runtime-bin", args.runtime_bin.resolve()] if args.runtime_bin else []
    step("translate-ee", *cli, "translate-game", output / "title/assets/game.elf", "--recompiler", tool,
         "--modules", modules, "--ee-unit-kib", args.ee_unit_kib, *runtime, "--output", output / "ee")
    step("compile-ee", *cli, "compile-ppc", output / "ee/generated", "--compiler", compiler, "--jobs", args.jobs,
         "--optimization", "Os", "--runtime-include", ROOT / "third_party/ps2-native-recomp/runtime/include",
         "--output", output / "ee-objects")
    split = ["--units-per-chunk", args.units_per_chunk] if args.units_per_chunk else []
    step("plan", *cli, "plan-overlays", output / "ee/generated", output / "ee-objects",
         "--slot-bytes", args.slot_bytes, *split, "--output", output / "plan")
    step("wii", make, "-s", f"-j{args.jobs}", "-f", "wii-runner/Makefile",
         "STRICT_AOT=1", "CODE_OVERLAYS=1", "BOOT_DIAGNOSTICS=1")
    from tools.wii_probe import overlay_files
    build_dir = output / "wii-build"
    dol = build_dir / "ps2wii-overlay-aot-probe.dol"
    report["current"] = "verify-package"
    record()
    try:
        index, banks = overlay_files(build_dir)
        if dol.stat().st_size <= 256:
            raise ValueError("Missing Wii executable payload")
        dol_hash, index_hash = digest(dol), digest(index)
    except (OSError, ValueError) as exc:
        report.update(status="stopped", error=str(exc))
        record()
        raise
    report["steps"].append("verify-package")
    report.update(current=None, status="diagnostic_built_untested", dol_sha256=dol_hash,
                  index_sha256=index_hash, overlays=len(banks))
    record()
    return dol
