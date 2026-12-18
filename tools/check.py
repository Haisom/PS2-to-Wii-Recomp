"""Run the public synthetic checks without any game or Wii SDK inputs."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++", help="host C++20 compiler (Clang or GCC)")
    args = parser.parse_args()
    # The diagnostic pipeline requires even synthetic build outputs outside Git.
    with tempfile.TemporaryDirectory(prefix="ps2wii-synthetic-") as directory:
        temp = Path(directory)
        env = dict(os.environ, TMP=directory, TEMP=directory, TMPDIR=directory)
        env.pop("PS2WII_CATALOG", None)

        def run(*command):
            result = subprocess.run(command, cwd=ROOT, env=env, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT)
            if result.returncode:
                sys.stderr.buffer.write(result.stdout)
                raise SystemExit(f"Failed with exit code {result.returncode}: {command}")
            return result.stdout

        report = run(sys.executable, "-m", "unittest", "discover", "-s", "tests", "-q")
        counts = [line for line in report.splitlines() if line.startswith(b"Ran ")]
        if not counts or counts[-1].startswith(b"Ran 0 "):
            raise SystemExit("No Python tests reported")
        print(counts[-1].decode("ascii"), flush=True)
        sources = sorted((ROOT / "tests").glob("*.cpp"))
        if not sources:
            raise SystemExit("No C++ tests found")
        for source in sources:
            binary = temp / (source.stem + (".exe" if os.name == "nt" else ""))
            run(args.cxx, "-std=c++20", "-UNDEBUG", "-I", "wii-runner/include",
                "-I", "wii-input/include", "-I", "third_party/ps2-native-recomp/runtime/include", source, "-o", binary)
            run(binary)
        print(f"Passed {len(sources)} C++ tests", flush=True)
        run(sys.executable, "-m", "tools.localize", "export", temp / "en.json")
        run(sys.executable, "-m", "tools.localize", "build", temp / "en.json", temp / "checked.json")
        if (temp / "en.json").read_bytes() != (temp / "checked.json").read_bytes():
            raise SystemExit("English catalog did not round-trip")
        print("English catalog round-trip passed")


if __name__ == "__main__":
    main()
