"""Run the public synthetic checks without any game or Wii SDK inputs."""

import argparse
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def converter_checks(run):
    report = run(sys.executable, "-m", "unittest", "discover", "-s", "tests", "-v")
    lines = report.splitlines()
    counts = [line for line in lines if line.startswith(b"Ran ")]
    if not counts or counts[-1].startswith(b"Ran 0 "):
        raise SystemExit("No Python tests reported")
    for line in lines:
        if line.startswith(b"test_"):
            print(line.decode("utf-8", "replace"))
    print(counts[-1].decode("ascii"), flush=True)


def ee_pipeline(run, temp, cxx):
    print("Build the EE translator and recompile the synthetic boot ELF", flush=True)
    native = ROOT / "third_party/ps2-native-recomp"
    suffix = ".exe" if os.name == "nt" else ""
    compiler = temp / ("eerecomp" + suffix)
    # Match tools/eerecomp/CMakeLists.txt without requiring CMake or a Wii SDK.
    sources = ("main", "analysis", "codegen", "eerecomp_gen", "elf", "r5900", "snr2")
    run(cxx, "-std=c++20", "-I", native / "runtime/include", "-I", native / "runtime/src",
        "-I", native / "recomp", *(native / "recomp" / (s + ".cpp") for s in sources),
        native / "runtime/src/os.cpp", "-o", compiler, *(["-lshell32"] if os.name == "nt" else []))

    # Cases that once translated wrongly, and the disc tools: each a program of its own (tests/converter).
    for test in sorted((ROOT / "tests/converter").glob("*.py")):
        print(f"Run {test.name}", flush=True)
        takes_compiler = "--recompiler" in test.read_text(encoding="utf-8")
        run(sys.executable, test, *(["--recompiler", compiler] if takes_compiler else [compiler] if test.stem == "live_image" else []))

    iso, workspace, generated = temp / "ee.iso", temp / "workspace", temp / "ee-generated"
    run(sys.executable, "tests/ee_disc.py", iso)
    run(sys.executable, "ps2wii.py", "scaffold", iso, "-o", workspace)
    run(compiler, workspace / "assets/game.elf", "--ee-unit-kib", "4", "--out", generated)
    print("Compile and execute the translated EE branch and return paths", flush=True)
    program = temp / ("ee_execution" + suffix)
    run(cxx, "-std=c++20", "-UNDEBUG", "-DPS2WII_WII=1", "-DPS2WII_STRICT_AOT=1",
        "-DPS2WII_STATIC_ONLY=1", "-I", native / "runtime/include", "-I", generated,
        "tests/fixtures/ee_execution.cpp", *sorted(generated.glob("*.cpp")), "-o", program)
    run(program)
    print("Passed synthetic disc to compiled EE execution", flush=True)


def generated_iop(run, temp):
    # Original R3000 fixture for the project's strict IOP translator.
    # BEQ, delay slot, fall-through, JR and its delay slot.
    ram = bytearray(2 << 20)
    struct.pack_into("<5I", ram, 0x1000, 0x10200002, 0x2402FFFD, 0x24420007, 0x03E00008, 0x2400002A)
    snapshot = temp / "fixture.bin"
    snapshot.write_bytes(b"PS2WIOP1" + struct.pack("<III", 1, 0x1000, len(ram)) + ram)
    out = temp / "generated"
    run(sys.executable, "-m", "tools.ioprecomp.ioprecomp", "--strict-aot", "--max-instructions", "5",
        snapshot, out)
    if not (out / "ioprecomp.strict-aot").is_file():
        raise SystemExit("Strict IOP generation did not complete")
    return sorted(out.glob("iop_*.cpp"))


def runtime_checks(run, temp, cxx):
    sources = sorted((ROOT / "tests").glob("*.cpp"))
    if ROOT / "tests/iop_execution.cpp" not in sources:
        raise SystemExit("Missing execution test for translated IOP code")
    native = ROOT / "third_party/ps2-native-recomp/runtime"
    for source in sources:
        print(f"Compile and run {source.name}", flush=True)
        binary = temp / (source.stem + (".exe" if os.name == "nt" else ""))
        extra = []
        if source.stem == "iop_execution":
            extra = ["-I", native / "include", "-I", native / "src", *generated_iop(run, temp)]
        if source.stem in ("rgb24_copy", "texel_filter"):
            extra = ["-DPS2WII_WII=1", "-I", native / "include", "-I", native / "src",
                     native / "src/gs/raster.cpp"]
        if source.stem == "vu_wrap":
            recomp = native.parent / "recomp"
            extra = ["-I", native / "include", "-I", native / "src", "-I", recomp,
                     recomp / "vurecomp_gen.cpp", recomp / "vufast_gen.cpp"]
        run(cxx, "-std=c++20", "-UNDEBUG", "-I", "wii-runner/include",
            "-I", "wii-input/include", source, *extra, "-o", binary)
        if source.stem == "vu_wrap":
            generated = temp / "vu-wrap"
            run(binary, generated)
            program = temp / ("vu_wrap_execution" + binary.suffix)
            run(cxx, "-std=c++20", "-UNDEBUG", "-DPS2WII_STRICT_AOT=1", "-I", native / "include",
                "tests/fixtures/vu_wrap_execution.cpp", *sorted(generated.glob("vu1_*.cpp")), "-o", program)
            run(program, timeout=15)
        else:
            run(binary)
    print(f"Passed {len(sources)} C++ programs", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++", help="host C++20 compiler (Clang or GCC)")
    parser.add_argument("--suite", choices=("all", "converter", "runtime"), default="all",
                        help="run the converter checks, the compiled runtime checks, or both")
    args = parser.parse_args()
    # The diagnostic pipeline requires even synthetic build outputs outside Git.
    with tempfile.TemporaryDirectory(prefix="ps2wii-synthetic-") as directory:
        temp = Path(directory)
        env = dict(os.environ, TMP=directory, TEMP=directory, TMPDIR=directory)
        env.pop("PS2WII_CATALOG", None)
        env["CXX"] = args.cxx

        def run(*command, timeout=None):
            result = subprocess.run(command, cwd=ROOT, env=env, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, timeout=timeout)
            if result.returncode:
                sys.stderr.buffer.write(result.stdout)
                raise SystemExit(f"Failed with exit code {result.returncode}: {command}")
            return result.stdout

        if args.suite in ("converter", "all"):
            converter_checks(run)
            ee_pipeline(run, temp, args.cxx)
        if args.suite in ("runtime", "all"):
            runtime_checks(run, temp, args.cxx)


if __name__ == "__main__":
    main()
