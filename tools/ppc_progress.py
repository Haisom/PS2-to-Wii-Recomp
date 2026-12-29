"""Record completed Wii objects incrementally, including interrupted builds."""

import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import tempfile


def object_digest(path: Path):
    """Reject the wrong target and truncated ELF32 section tables before reuse."""
    try:
        with path.open("rb") as stream:
            header = stream.read(52)
            if (len(header) != 52 or header[:7] != b"\x7fELF\x01\x02\x01" or
                    struct.unpack_from(">HHI", header, 16) != (1, 20, 1)):
                return None
            offset = struct.unpack_from(">I", header, 32)[0]
            size, count = struct.unpack_from(">HH", header, 46)
            length = os.fstat(stream.fileno()).st_size
            if offset < 52 or size != 40 or not count or offset + size * count > length:
                return None
            stream.seek(offset)
            sections = stream.read(size * count)
            if len(sections) != size * count:
                return None
            for section in range(0, len(sections), size):
                kind, start, data_size = struct.unpack_from(">4xI8xII", sections, section)
                # SHT_NULL and SHT_NOBITS consume no file data.
                if kind not in (0, 8) and start + data_size > length:
                    return None
            stream.seek(52)
            digest = hashlib.sha256(header)
            for data in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(data)
            return digest.hexdigest()
    except OSError:
        return None


def completed(path: Path, build_id: str):
    """Only reuse receipts for this invocation's exact manifest and compiler."""
    objects = {}
    if path.is_file():
        with path.open("rb") as stream:
            for line in stream:
                try:
                    item = json.loads(line)
                except (UnicodeDecodeError, json.JSONDecodeError):
                    continue  # a partial write is a cache miss
                if (isinstance(item, list) and len(item) == 3 and item[0] == build_id
                        and isinstance(item[1], str) and isinstance(item[2], str)):
                    objects[item[1]] = item[2]
    return objects


def compile_object(command, target: Path):
    """Publish an object only when the compiler and the ELF check both succeed."""
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=target.parent, prefix=".ppc-", suffix=".tmp", delete=False) as fp:
        temp = Path(fp.name)
    try:
        result = subprocess.run([*command, "-o", str(temp)], check=False, text=True,
                                capture_output=True, errors="replace")
        digest = None
        if not result.returncode:
            digest = object_digest(temp)
            if digest is None:
                return 1, result.stdout, result.stderr + "\nCompiler produced an invalid Wii object.\n", None
            temp.replace(target)
        return result.returncode, result.stdout, result.stderr, digest
    finally:
        temp.unlink(missing_ok=True)
