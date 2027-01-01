"""Verify the reviewed source inventory and assemble redistribution notices offline."""
import argparse
import fnmatch
import hashlib
import json
from pathlib import Path, PurePosixPath
import re
import subprocess
import sys
from urllib.parse import urlsplit


ROOT = Path(__file__).resolve().parents[1]
VENDOR = "third_party/ps2-native-recomp"
PIN = "cb5c2b671507423ec44ca6cdd18a3a70e9ee193f"
LOGO = "assets/ps2-to-wii.png"
CREDITS = "THIRD_PARTY_NOTICES.md"
POLICY = "licenses/inventory.json"
PUFF = f"{VENDOR}/runtime/src/gs/gpu/gpu.cpp"
REQUIRED = {"project", "recompiler", "play", "puff", "libogc", "wiiuse", "wpad", "libdvm", "fatfs"}
MANIFESTS = (
    "requirements*.txt", "*-requirements.txt", "constraints*.txt", "pyproject.toml",
    "pipfile*", "setup.py", "setup.cfg", "package*.json", "yarn.lock", "pnpm-lock.yaml",
    "cargo.toml", "cargo.lock", "go.mod", "go.sum", "vcpkg*.json", "conanfile.*",
    "*.lock", ".gitmodules", "meson.wrap", "*.wrap",
)
FORBIDDEN = set("""
    .iso .cso .ciso .wbfs .gcm .wad .rom .ps2 .irx .xff .dump .raw .bin .bmp .nand
    .bios .chd .rvz .nkit .vcd .mcr .psu .gci .sav .srm .dol .elf .exe .dll .dylib
    .so .o .obj .lib .a .map .zip .rar .7z .tar .gz .log .state .vob .bik .pss
""".split())
SPDX = re.compile(rb"^[ \t]*(?://+|/\*+|\*|#)?[ \t]*SPDX-License-Identifier:[ \t]*([^\r\n]+)", re.I | re.M)
PERMITTED_SOURCE = {"MIT", "BSD-2-Clause", "BSD-3-Clause", "ISC", "Zlib"}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def tracked(root):
    # Check only tracked paths. Never walk a user's disc or build directories.
    ignored = subprocess.check_output(
        ["git", "ls-files", "-ci", "--exclude-per-directory=.gitignore", "-z"], cwd=root)
    if ignored:
        raise ValueError("A tracked path matches the project's private/build exclusions. "
                         "Review git ls-files -ci --exclude-per-directory=.gitignore")
    raw = subprocess.check_output(["git", "ls-files", "--stage", "-z"], cwd=root)
    files = {}
    for record in raw.split(b"\0"):
        if not record:
            continue
        info, path = record.split(b"\t", 1)
        name = path.decode("utf-8")
        mode, _, stage = info.split()
        file = root / name
        if (mode not in (b"100644", b"100755") or stage != b"0" or file.is_symlink()
                or root not in file.resolve().parents):
            raise ValueError(f"Unreviewed symlink, submodule or conflict in {name!r}")
        if file.stat().st_size > 8 * 1024 * 1024:
            raise ValueError(f"Review oversized tracked file {name!r}")
        data = file.read_bytes()
        files[name] = data if name == LOGO else data.replace(b"\r\n", b"\n")
    return files


def vendor_fingerprint(files):
    # Include paths and contents. Renames or new imports require a provenance review.
    entries = [f"{digest(files[p])}  {p}\n" for p in sorted(files) if p.startswith("third_party/")]
    return digest("".join(entries).encode())


def notice(files, path):
    data = files[path]
    if path == PUFF:
        start = data.index(b"// Canonical Huffman table construction")
        end = data.index(b"bool inflate_rfc1951(", start)
        return data[start:end]
    return data


def validate_paths(files, policy):
    notice_paths = {r["path"] for r in policy["notices"].values()}
    for name, data in files.items():
        path = PurePosixPath(name.lower())
        if name == LOGO:
            if digest(data) != policy["logo_sha256"]:
                raise ValueError("Changed logo needs an artwork and trademark review")
            continue
        if (path.suffix in FORBIDDEN or b"\0" in data or name.lower().startswith("assets/")
                or path.name in {"system.cnf", "staged.json", "observations.json", "overlay-plan.json"}
                or re.fullmatch(r"[a-z]{4}_[0-9]{3}\.[0-9]{2}", path.name)
                or set(path.parts) & {"ee-objects", "iop-generated", "vu-recordings", "ps2wii-overlays"}):
            raise ValueError(f"Remove private, binary or unreviewed asset {name!r} from Git")
        if any(fnmatch.fnmatchcase(path.name, pattern) for pattern in MANIFESTS):
            if name not in policy["requirements"]:
                raise ValueError(f"Review new dependency manifest {name!r}")
        if name not in notice_paths and (re.match(r"^(?:licen[cs]e|copying|notice)(?:[.-]|$)", path.name)
                                         or name.startswith("licenses/notices/")):
            raise ValueError(f"Review additional license or notice {name!r}")
        if path.suffix in {".cpp", ".hpp", ".c", ".h", ".py", ".sh", ".wgsl"}:
            for match in SPDX.findall(data):
                if match.decode().strip().removesuffix("*/").strip() not in PERMITTED_SOURCE:
                    raise ValueError(f"Review source license in {name!r} before including it")
        if path.name == "cmakelists.txt" or path.suffix == ".cmake":
            if re.search(rb"(?im)^\s*(?:FetchContent_\w+|ExternalProject_Add|find_package)\s*\(", data):
                raise ValueError(f"Review external CMake dependency in {name!r}")


def validate_dependencies(files, policy):
    for path, pins in policy["requirements"].items():
        actual = [line.strip() for line in files[path].decode().splitlines()
                  if line.strip() and not line.lstrip().startswith("#")]
        if actual != list(pins):
            raise ValueError(f"Review exact dependency versions and credits for {path}")
        for pin, record in pins.items():
            if not re.fullmatch(r"[\w.-]+==[\w.-]+", pin) or record["license"] not in PERMITTED_SOURCE:
                raise ValueError(f"Review dependency license and pin for {pin}")
            check_credit(record, files[CREDITS].decode())
    make = files["wii-runner/Makefile"].decode()
    libraries = re.findall(r"(?m)^WII_LIBS\s*:=\s*(.*)$", make)
    if (len(libraries) != 1 or libraries[0].split() != policy["wii_libs"]
            or len(re.findall(r"(?m)^\s*WII_LIBS\s*[:+?]?=", make)) != 1
            or re.findall(r"(?<!\S)-l[\w.+-]+", make) != policy["wii_libs"]):
        raise ValueError("Review Wii library list and binary notices")
    for path, data in files.items():
        if path.startswith(".github/workflows/") and path.endswith((".yml", ".yaml")):
            for action in re.findall(r"(?m)^\s*(?:-\s*)?uses:\s*['\"]?([^'\"\s]+)", data.decode()):
                repo, _, version = action.partition("@")
                if repo not in policy["actions"] or not re.fullmatch("[0-9a-f]{40}", version):
                    raise ValueError(f"Review GitHub Action and pin to a full commit in {path}")
                if policy["actions"][repo]["license"] not in PERMITTED_SOURCE:
                    raise ValueError(f"Review action license for {repo}")
                check_credit(policy["actions"][repo], files[CREDITS].decode())


def check_credit(record, credits):
    url = urlsplit(record["source"])
    if (url.scheme != "https" or not url.hostname or not url.path.strip("/")
            or not record["authors"] or any(not who.strip() or who not in credits for who in record["authors"])):
        raise ValueError(f"Check author credits and source for {record['source']}")


def verify(files):
    policy = json.loads(files[POLICY])
    if LOGO not in files:
        raise ValueError("Update the artwork inventory for the missing logo")
    validate_paths(files, policy)
    validate_dependencies(files, policy)
    credits = files[CREDITS].decode()
    if PIN not in files[f"{VENDOR}/README.md"].decode() or PIN not in credits:
        raise ValueError("Review the upstream MIT revision and update its provenance")
    notices = policy["notices"]
    if not REQUIRED <= notices.keys() or any(notices[k]["license"] != "MIT" for k in ("project", "recompiler")):
        raise ValueError("Restore the required notices and project MIT license")
    if PIN not in notices["recompiler"]["source"]:
        raise ValueError("Upstream license source must refer to the reviewed MIT revision")
    if any(not files.get(path, b"").startswith(b"MIT License\n") for path in ("LICENSE", f"{VENDOR}/LICENSE")):
        raise ValueError("Restore the original MIT license texts")
    if notices["project"]["path"] != "LICENSE" or notices["recompiler"]["path"] != f"{VENDOR}/LICENSE":
        raise ValueError("Restore both MIT licenses at their original paths")
    sections = [credits.strip()]
    for key, record in notices.items():
        check_credit(record, credits)
        path = record["path"]
        if path not in files:
            raise ValueError(f"Missing notice for {key} in {path}")
        if key != "project" and path not in credits:
            raise ValueError(f"Restore the link to {path} in {CREDITS}")
        if not path.startswith("licenses/notices/") and record["license"] not in PERMITTED_SOURCE:
            raise ValueError(f"Review bundled license for {key}")
        data = notice(files, path)
        if digest(data) != record["sha256"]:
            raise ValueError(f"Missing or modified notice for {key} in {path}")
        if not record["license"].strip():
            raise ValueError(f"Missing license for {key}")
        authors = ", ".join(record["authors"])
        sections.append(f"--- {key} ({record['license']}) ---\n{authors}\n{record['source']}\n\n{data.decode()}")
    actual = vendor_fingerprint(files)
    if actual != policy["vendor_sha256"]:
        raise ValueError(f"Review changed third_party sources and credits. Candidate SHA-256 {actual}")
    return "\n\n".join(sections)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bundle", type=Path, help="create a new UTF-8 notices file outside the checkout")
    args = parser.parse_args()
    try:
        files = tracked(ROOT)
        bundle = verify(files)
        if args.bundle:
            target = args.bundle.resolve()
            if ROOT == target or ROOT in target.parents:
                raise ValueError("Write notices outside the source checkout")
            with target.open("x", encoding="utf-8", newline="\n") as out:
                out.write(bundle)
        print(f"Verified licenses, credits and dependency inventory for {len(files)} tracked files.")
    except (KeyError, ValueError, OSError, TypeError, subprocess.CalledProcessError) as error:
        sys.exit(f"License check failed. {error}")


if __name__ == "__main__":
    main()
