#!/usr/bin/env python3
"""Inspect a PS2 ISO and create a Wii recompilation workbench scaffold.

This deliberately does not claim to translate a PS2 program into a bootable
Wii game. That requires a Wii implementation of the PS2 runtime.
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import hashlib
import json
import os
import re
import shutil
import subprocess
import struct
import sys
import tempfile
import zlib
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import BinaryIO, Callable, Iterator

from tools.localize import configure, msg
from tools.overlay_elf import binary_payload, rename_symbols


SECTOR_SIZE = 2048
PVD_LBA = 16
MAX_DESCRIPTOR_SCAN = 64
ELF_HEADER_SIZE = 52
PS2_EM_MIPS = 8
PS2_EF_R5900 = 0x00920000
PS2_EF_ARCH_MASK = 0x00FF0000
PT_LOAD = 1
PF_X = 0x1
SHT_RELA = 4
SHT_REL = 9
SHT_RELR = 19


class DiscError(ValueError):
    """The selected image is not a supported PS2 ISO image."""


@dataclass(frozen=True)
class IsoRecord:
    name: str
    extent_lba: int
    size: int
    flags: int
    extended_attribute_length: int

    @property
    def is_directory(self) -> bool:
        return bool(self.flags & 0x02)

    @property
    def is_multi_extent(self) -> bool:
        return bool(self.flags & 0x80)


@dataclass(frozen=True)
class ElfInfo:
    elf_type: int
    machine: int
    entry: int
    flags: int
    program_header_count: int
    program_header_offset: int
    program_header_size: int
    section_header_offset: int
    section_header_entry_size: int
    section_header_count: int
    section_name_table_index: int


def _both_endian_u32(record: bytes, offset: int, label: str) -> int:
    little = struct.unpack_from("<I", record, offset)[0]
    big = struct.unpack_from(">I", record, offset + 4)[0]
    if little != big:
        raise DiscError(f"ISO has inconsistent {label} values.")
    return little


def _iso_name_key(name: str) -> str:
    """Match ISO names independent of case and the ;version suffix."""
    base = name.rsplit(";", 1)[0]
    return base.rstrip(".").casefold()


class IsoImage:
    def __init__(self, path: Path):
        self.path = path
        try:
            self._file: BinaryIO = path.open("rb")
        except OSError as exc:
            raise DiscError(f"Cannot open input image: {exc}") from exc
        self.file_size = os.fstat(self._file.fileno()).st_size
        self.block_size = SECTOR_SIZE
        try:
            self.root = self._read_primary_volume_descriptor()
        except Exception:
            self._file.close()
            raise

    def close(self) -> None:
        self._file.close()

    def __enter__(self) -> "IsoImage":
        return self

    def __exit__(self, *_: object) -> None:
        self.close()

    def _read_at(self, offset: int, length: int) -> bytes:
        if offset < 0 or length < 0 or offset + length > self.file_size:
            raise DiscError("ISO directory entry points outside the image.")
        self._file.seek(offset)
        data = self._file.read(length)
        if len(data) != length:
            raise DiscError("Unexpected end of ISO image.")
        return data

    def _read_primary_volume_descriptor(self) -> IsoRecord:
        if self.file_size < (PVD_LBA + 1) * SECTOR_SIZE:
            raise DiscError("Image is too small to contain an ISO-9660 volume descriptor.")

        pvd: bytes | None = None
        for lba in range(PVD_LBA, PVD_LBA + MAX_DESCRIPTOR_SCAN):
            descriptor = self._read_at(lba * SECTOR_SIZE, SECTOR_SIZE)
            if descriptor[1:6] != b"CD001" or descriptor[6] != 1:
                raise DiscError("Image does not contain a supported ISO-9660 descriptor sequence.")
            if descriptor[0] == 1:
                pvd = descriptor
                break
            if descriptor[0] == 255:
                break

        if pvd is None:
            raise DiscError("No ISO-9660 primary volume descriptor was found.")

        little_block_size = struct.unpack_from("<H", pvd, 128)[0]
        big_block_size = struct.unpack_from(">H", pvd, 130)[0]
        if little_block_size != big_block_size or little_block_size != SECTOR_SIZE:
            raise DiscError("Only 2048-byte ISO-9660 logical blocks are supported.")

        root = self._parse_record(pvd, 156)
        if not root.is_directory:
            raise DiscError("ISO primary root record is not a directory.")
        return root

    def _parse_record(self, data: bytes, offset: int) -> IsoRecord:
        if offset >= len(data):
            raise DiscError("Malformed ISO directory record.")
        length = data[offset]
        if length < 34 or offset + length > len(data):
            raise DiscError("Malformed ISO directory record length.")
        record = data[offset : offset + length]
        identifier_length = record[32]
        if identifier_length == 0 or 33 + identifier_length > length:
            raise DiscError("Malformed ISO directory record name.")
        if record[26] != 0 or record[27] != 0:
            raise DiscError("Interleaved ISO files are not supported.")

        raw_name = record[33 : 33 + identifier_length]
        if raw_name == b"\x00":
            name = "."
        elif raw_name == b"\x01":
            name = ".."
        else:
            name = raw_name.decode("ascii", errors="replace")

        extent = _both_endian_u32(record, 2, "extent")
        size = _both_endian_u32(record, 10, "file size")
        return IsoRecord(name, extent, size, record[25], record[1])

    def _entries(self, directory: IsoRecord) -> Iterator[IsoRecord]:
        if not directory.is_directory:
            raise DiscError(f"{directory.name!r} is not a directory.")
        start = (directory.extent_lba + directory.extended_attribute_length) * self.block_size
        raw = self._read_at(start, directory.size)
        position = 0
        while position < len(raw):
            sector_offset = position % self.block_size
            if raw[position] == 0:
                position += self.block_size - sector_offset
                continue
            length = raw[position]
            if length < 34 or sector_offset + length > self.block_size:
                raise DiscError("Malformed ISO directory: invalid record or sector crossing.")
            entry = self._parse_record(raw, position)
            if entry.name not in (".", ".."):
                yield entry
            position += length

    def runtime_file_entries(self) -> list[tuple[str, IsoRecord, str]]:
        """Return ELF/XFF/IRX candidates without assuming the game loads them."""
        candidates: list[tuple[str, IsoRecord, str]] = []
        visited: set[tuple[int, int]] = set()
        pending: list[tuple[IsoRecord, str]] = [(self.root, "")]
        while pending:
            directory, prefix = pending.pop()
            key = (directory.extent_lba, directory.size)
            if key in visited:
                continue
            visited.add(key)

            for entry in self._entries(directory):
                path = f"{prefix}/{entry.name}".lstrip("/")
                if entry.is_directory:
                    pending.append((entry, path))
                    continue

                logical_name = entry.name.rsplit(";", 1)[0]
                kind = Path(logical_name).suffix.upper().lstrip(".")
                if kind in {"ELF", "XFF", "IRX"}:
                    candidates.append((path, entry, kind))
        return sorted(candidates, key=lambda item: item[0].casefold())

    def runtime_file_candidates(self) -> list[dict[str, object]]:
        """List ELF/XFF/IRX files by extension without extracting or interpreting them."""
        return [
            {
                "path": path,
                "kind": kind,
                "bytes": entry.size,
                "multi_extent": entry.is_multi_extent,
            }
            for path, entry, kind in self.runtime_file_entries()
        ]

    def find(self, path_parts: list[str]) -> IsoRecord:
        current = self.root
        for index, part in enumerate(path_parts):
            wanted = _iso_name_key(part)
            match = next((e for e in self._entries(current) if _iso_name_key(e.name) == wanted), None)
            if match is None:
                raise DiscError(f"Boot path component {part!r} was not found on the disc.")
            if match.is_multi_extent:
                raise DiscError(f"Multi-extent files are not supported ({match.name}).")
            if index < len(path_parts) - 1 and not match.is_directory:
                raise DiscError(f"Boot path component {match.name!r} is not a directory.")
            current = match
        return current

    def read_entry(self, entry: IsoRecord, limit: int | None = None) -> bytes:
        if limit is not None and entry.size > limit:
            raise DiscError(f"Disc file {entry.name!r} exceeds the supported read size.")
        offset = (entry.extent_lba + entry.extended_attribute_length) * self.block_size
        return self._read_at(offset, entry.size)

    def copy_entry(self, entry: IsoRecord, destination: Path) -> str:
        if entry.is_multi_extent:
            raise DiscError(f"Multi-extent ISO files are not supported ({entry.name}).")
        offset = (entry.extent_lba + entry.extended_attribute_length) * self.block_size
        if offset + entry.size > self.file_size:
            raise DiscError("Boot executable points outside the ISO image.")
        digest = hashlib.sha256()
        self._file.seek(offset)
        remaining = entry.size
        with destination.open("xb") as output:
            while remaining:
                chunk = self._file.read(min(1024 * 1024, remaining))
                if not chunk:
                    raise DiscError("Unexpected end of image while extracting the boot executable.")
                output.write(chunk)
                digest.update(chunk)
                remaining -= len(chunk)
        return digest.hexdigest()


def parse_elf_header(header: bytes, file_size: int) -> ElfInfo:
    if len(header) < ELF_HEADER_SIZE or header[:4] != b"\x7fELF":
        raise DiscError("PS2 BOOT file is not an ELF executable.")
    if header[4] != 1:
        raise DiscError("Only 32-bit ELF executables are supported.")
    if header[5] != 1:
        raise DiscError("PS2 Emotion Engine executable must use little-endian ELF encoding.")
    if header[6] != 1:
        raise DiscError("Unsupported ELF identification version.")

    (
        elf_type,
        machine,
        version,
        entry,
        phoff,
        shoff,
        flags,
        ehsize,
        phentsize,
        phnum,
        shentsize,
        shnum,
        shstrndx,
    ) = struct.unpack_from("<HHIIIIIHHHHHH", header, 16)
    if version != 1 or ehsize < ELF_HEADER_SIZE or ehsize > file_size:
        raise DiscError("Malformed ELF header sizes or version.")
    if machine != PS2_EM_MIPS:
        raise DiscError(f"Expected a MIPS PS2 executable (ELF machine 8); found {machine}.")
    if (flags & PS2_EF_ARCH_MASK) != PS2_EF_R5900:
        raise DiscError("MIPS ELF does not identify the PS2 Emotion Engine R5900 in e_flags.")
    if elf_type not in (2, 3, 0xFF90, 0xFF91):
        raise DiscError(f"Unsupported PS2 ELF executable type {elf_type}.")
    if phnum and (phentsize < 32 or phoff + phentsize * phnum > file_size):
        raise DiscError("ELF program-header table extends beyond the boot executable.")
    if shnum and (shoff == 0 or shentsize < 40 or shoff + shentsize * shnum > file_size):
        raise DiscError("ELF section-header table extends beyond the boot executable.")
    if shoff and shentsize < 40:
        raise DiscError("ELF section-header entry size is too small.")
    if shnum and shstrndx != 0xFFFF and shstrndx >= shnum:
        raise DiscError("ELF section-name table index is outside the section table.")

    return ElfInfo(elf_type, machine, entry, flags, phnum, phoff, phentsize, shoff, shentsize, shnum, shstrndx)


def elf_load_plan(read_at: Callable[[int, int], bytes], file_size: int, elf: ElfInfo) -> dict[str, object]:
    """Validate PT_LOAD ranges and inventory section-based MIPS REL/RELA records."""
    def read_checked(offset: int, length: int, label: str) -> bytes:
        if offset < 0 or length < 0 or offset + length > file_size:
            raise DiscError(f"ELF {label} points outside the executable.")
        data = read_at(offset, length)
        if len(data) != length:
            raise DiscError(f"Unexpected end of ELF while reading {label}.")
        return data

    load_segments: list[dict[str, int]] = []
    entry_in_executable_segment = False
    entry_in_load_segment = False
    for index in range(elf.program_header_count):
        offset = elf.program_header_offset + index * elf.program_header_size
        fields = struct.unpack("<8I", read_checked(offset, 32, f"program header {index}"))
        p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align = fields
        if p_type != PT_LOAD:
            continue
        if p_filesz > p_memsz:
            raise DiscError(f"ELF PT_LOAD segment {index} has file size larger than memory size.")
        if p_offset + p_filesz > file_size:
            raise DiscError(f"ELF PT_LOAD segment {index} data extends beyond the executable.")
        if p_vaddr + p_memsz > 0x100000000:
            raise DiscError(f"ELF PT_LOAD segment {index} wraps the 32-bit address space.")
        executable = bool(p_flags & PF_X)
        contains_entry = p_vaddr <= elf.entry < p_vaddr + p_memsz
        entry_in_load_segment |= contains_entry
        entry_in_executable_segment |= executable and contains_entry
        load_segments.append(
            {
                "program_header_index": index,
                "file_offset": p_offset,
                "virtual_address": p_vaddr,
                "physical_address": p_paddr,
                "file_bytes": p_filesz,
                "memory_bytes": p_memsz,
                "flags": p_flags,
                "alignment": p_align,
            }
        )

    section_count = elf.section_header_count
    section_name_table_index = elf.section_name_table_index
    section_headers: list[tuple[int, ...]] = []
    if elf.section_header_offset:
        sh0 = struct.unpack(
            "<10I", read_checked(elf.section_header_offset, 40, "section header 0")
        )
        if section_count == 0:
            section_count = sh0[5]  # Extended section numbering stores e_shnum in sh_size.
        if section_name_table_index == 0xFFFF:
            section_name_table_index = sh0[6]  # Extended numbering stores e_shstrndx in sh_link.
        if section_count <= 0 or elf.section_header_offset + section_count * elf.section_header_entry_size > file_size:
            raise DiscError("ELF section-header table has an invalid extended section count.")
        if section_name_table_index >= section_count and section_name_table_index != 0:
            raise DiscError("ELF section-name table index is outside the section table.")
        for index in range(section_count):
            offset = elf.section_header_offset + index * elf.section_header_entry_size
            section_headers.append(struct.unpack("<10I", read_checked(offset, 40, f"section header {index}")))
    elif section_count:
        raise DiscError("ELF declares sections but has no section-header table.")

    relocation_sections: list[dict[str, object]] = []
    unparsed_relocation_sections: list[int] = []
    relocation_type_counts: dict[str, int] = {}
    relocation_entry_count = 0
    for index, section in enumerate(section_headers):
        section_type, section_offset, section_size = section[1], section[4], section[5]
        if section_type == SHT_RELR:
            unparsed_relocation_sections.append(index)
            continue
        if section_type not in (SHT_REL, SHT_RELA):
            continue

        entry_size = section[9]
        minimum_entry_size = 8 if section_type == SHT_REL else 12
        if entry_size < minimum_entry_size or section_size % entry_size:
            raise DiscError(f"ELF relocation section {index} has an invalid entry size.")
        if section_offset + section_size > file_size:
            raise DiscError(f"ELF relocation section {index} extends beyond the executable.")
        symbol_table_index, target_section_index = section[6], section[7]
        if symbol_table_index >= section_count or target_section_index >= section_count:
            raise DiscError(f"ELF relocation section {index} references a missing section.")

        count = section_size // entry_size
        type_counts: dict[str, int] = {}
        entries_per_chunk = max(1, 65536 // entry_size)
        for start in range(0, count, entries_per_chunk):
            chunk_count = min(entries_per_chunk, count - start)
            chunk = read_checked(section_offset + start * entry_size, chunk_count * entry_size, f"relocation section {index}")
            for entry_index in range(chunk_count):
                _r_offset, r_info = struct.unpack_from("<II", chunk, entry_index * entry_size)
                relocation_type = str(r_info & 0xFF)
                type_counts[relocation_type] = type_counts.get(relocation_type, 0) + 1
                relocation_type_counts[relocation_type] = relocation_type_counts.get(relocation_type, 0) + 1
        relocation_entry_count += count
        relocation_sections.append(
            {
                "section_index": index,
                "format": "REL" if section_type == SHT_REL else "RELA",
                "target_section_index": target_section_index,
                "symbol_table_section_index": symbol_table_index,
                "entry_count": count,
                "relocation_types": type_counts,
            }
        )

    return {
        "load_segments": load_segments,
        "entry_in_load_segment": entry_in_load_segment,
        "entry_in_executable_segment": entry_in_executable_segment,
        "section_table_present": bool(elf.section_header_offset),
        "section_count": section_count,
        "relocation_sections": relocation_sections,
        "relocation_entry_count": relocation_entry_count,
        "relocation_type_counts": relocation_type_counts,
        "unparsed_relr_section_indices": unparsed_relocation_sections,
        "relocation_inventory_scope": "SHT_REL/SHT_RELA section entries counted only; no relocation applied; PT_DYNAMIC and custom module formats are not parsed.",
    }


def stream_read_at(stream: BinaryIO, offset: int, length: int) -> bytes:
    stream.seek(offset)
    return stream.read(length)


def iso_elf_load_plan(iso: IsoImage, entry: IsoRecord, elf: ElfInfo) -> dict[str, object]:
    base_offset = (entry.extent_lba + entry.extended_attribute_length) * iso.block_size
    return elf_load_plan(lambda offset, length: iso._read_at(base_offset + offset, length), entry.size, elf)


def boot_path(iso: IsoImage) -> str:
    system_cnf = iso.find(["SYSTEM.CNF"])
    if system_cnf.is_directory:
        raise DiscError("SYSTEM.CNF is a directory, not a file.")
    cnf = iso.read_entry(system_cnf, limit=1024 * 1024).removeprefix(b"\xef\xbb\xbf").decode("latin-1")

    boot_values: dict[str, str] = {}
    for line in cnf.splitlines():
        match = re.match(r'^\s*(BOOT2?)\s*=\s*(cdrom\d*)\s*:\s*(.*?)\s*$', line, re.IGNORECASE)
        if match:
            path = match.group(3).strip().strip('"')
            boot_values[match.group(1).upper()] = match.group(2) + ":" + path if path else ""

    boot_value = boot_values.get("BOOT2") or boot_values.get("BOOT")
    if not boot_value:
        raise DiscError("SYSTEM.CNF has no recognized BOOT2/BOOT executable path.")
    return boot_value


def boot_executable(iso: IsoImage) -> tuple[str, IsoRecord, ElfInfo]:
    boot_value = boot_path(iso).split(":", 1)[1]
    parts = [part for part in re.split(r"[\\/]", boot_value) if part]
    if not parts:
        raise DiscError("SYSTEM.CNF contains an empty boot path.")

    entry = iso.find(parts)
    if entry.is_directory:
        raise DiscError("SYSTEM.CNF points to a directory, not an executable.")
    offset = (entry.extent_lba + entry.extended_attribute_length) * iso.block_size
    header = iso._read_at(offset, min(ELF_HEADER_SIZE, entry.size))
    elf = parse_elf_header(header, entry.size)
    return entry.name, entry, elf


def print_json(value: object) -> None:
    print(json.dumps(value, indent=2, ensure_ascii=False))


def inspect_command(args: argparse.Namespace) -> int:
    with IsoImage(args.iso) as iso:
        boot_name, entry, elf = boot_executable(iso)
        load_plan = iso_elf_load_plan(iso, entry, elf)
        runtime_files = iso.runtime_file_candidates()
        print_json(
            {
                "input_image": args.iso.name,
                "format": "ISO-9660 / 2048-byte sectors",
                "boot_file": boot_name,
                "boot_file_bytes": entry.size,
                "elf": asdict(elf),
                "elf_load_plan": load_plan,
                "runtime_file_candidates": runtime_files,
                "wii_scaffold_supported": True,
                "bootable_wii_conversion": False,
                "status": "PS2 boot executable and runtime-file candidates identified; native runtime coverage is unverified for this input.",
            }
        )
    return 0


def extract_candidates_command(args: argparse.Namespace) -> int:
    """Extract extension-identified executable/module candidates from any PS2 ISO."""
    output = args.output.resolve()
    if output.exists():
        raise DiscError(f"Output path already exists; choose a new path: {output}")

    with IsoImage(args.iso) as iso:
        boot_name, _boot_entry, elf = boot_executable(iso)
        load_plan = iso_elf_load_plan(iso, _boot_entry, elf)
        candidates = iso.runtime_file_entries()
        multi_extent = [path for path, entry, _kind in candidates if entry.is_multi_extent]
        if multi_extent:
            listed = ", ".join(multi_extent[:5])
            more = " ..." if len(multi_extent) > 5 else ""
            raise DiscError(
                "Cannot safely extract ISO multi-extent candidates (unsupported): " + listed + more
            )
        for path, entry, _kind in candidates:
            offset = (entry.extent_lba + entry.extended_attribute_length) * iso.block_size
            if offset + entry.size > iso.file_size:
                raise DiscError(f"Runtime candidate points outside the ISO image: {path}")

        output.parent.mkdir(parents=True, exist_ok=True)
        output.mkdir()
        asset_dir = output / "runtime-candidates"
        asset_dir.mkdir()
        extracted: list[dict[str, object]] = []
        for index, (iso_path, entry, kind) in enumerate(candidates):
            original_name = iso_path.rsplit("/", 1)[-1].rsplit(";", 1)[0]
            safe_name = re.sub(r"[^A-Za-z0-9._-]+", "_", original_name).strip(" ._")
            if not safe_name:
                safe_name = f"candidate.{kind.lower()}"
            filename = f"{index:04d}_{safe_name}"
            destination = asset_dir / filename
            digest = iso.copy_entry(entry, destination)
            extracted.append(
                {
                    "source_iso_path": iso_path,
                    "kind": kind,
                    "bytes": entry.size,
                    "sha256": digest,
                    "asset_path": destination.relative_to(output).as_posix(),
                }
            )

    report = {
        "format_version": 1,
        "source_image": args.iso.name,
        "source_boot_file": boot_name,
        "ps2_elf": asdict(elf),
        "ps2_elf_load_plan": load_plan,
        "discovery": "extension-based candidates (.ELF, .XFF, .IRX)",
        "runtime_candidates": extracted,
        "status": "runtime_candidates_extracted_not_linked",
        "limitations": [
            "Extension matching does not prove that a candidate is loaded by the game.",
            "Compressed, embedded, extensionless, or other game-specific modules are not detected.",
            "Extracted files are not linked, relocated, recompiled, or bootable on Wii.",
        ],
    }
    (output / "candidates.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    (output / "README.md").write_text(
        "# PS2 runtime-file candidates\n\n"
        f"Source image: `{args.iso.name}`\n\n"
        f"Extracted {len(extracted)} ELF/XFF/IRX candidates under `runtime-candidates/`. "
        "The list is extension-based and does not show which files the game loads. "
        "Files remain unlinked and unrelocated; this is an input-preparation step, not a Wii conversion.\n",
        encoding="utf-8",
    )
    print(msg("Extracted {count} extension-identified candidates: {output}",
              count=len(extracted), output=output))
    print(msg("Status: inputs prepared only; candidates are not linked or bootable on Wii."))
    return 0


def scaffold_command(args: argparse.Namespace) -> int:
    output = args.output.resolve()
    if output.exists():
        raise DiscError(f"Output path already exists; choose a new path: {output}")

    template_root = Path(__file__).resolve().parent / "wii-input"
    if not template_root.is_dir():
        raise DiscError(f"Wii input bridge source is missing: {template_root}")

    with IsoImage(args.iso) as iso:
        boot_name, entry, elf = boot_executable(iso)
        load_plan = iso_elf_load_plan(iso, entry, elf)
        runtime_files = iso.runtime_file_candidates()
        output.parent.mkdir(parents=True, exist_ok=True)
        output.mkdir()
        assets = output / "assets"
        assets.mkdir()
        elf_path = assets / "game.elf"
        elf_hash = iso.copy_entry(entry, elf_path)

    bridge = output / "wii-input"

    shutil.copytree(template_root, bridge)
    project = {
        "format_version": 1,
        "title": args.title or "PS2 port workspace",
        "source_image": args.iso.name,
        "source_boot_file": boot_name,
        "source_boot_sha256": elf_hash,
        "source_boot_bytes": entry.size,
        "ps2_elf": asdict(elf),
        "ps2_elf_load_plan": load_plan,
        "runtime_file_candidates": runtime_files,
        "wii_output": None,
        "status": "scaffold_only_not_bootable",
        "runtime_blockers": [
            "PS2 Emotion Engine recompilation targeting Wii/PPC",
            "game-loaded ELF/XFF/IRX module loading and relocation support",
            "PS2 VU0/VU1 execution support",
            "Graphics Synthesizer to Wii GX rendering backend",
            "IOP, SIF, SPU2, CD/DVD, kernel, save and timing services",
        ],
    }
    (output / "project.json").write_text(json.dumps(project, indent=2) + "\n", encoding="utf-8")
    (output / "README.md").write_text(
        "# Wii port workspace\n\n"
        f"- **Title:** {project['title']}\n"
        f"- **PS2 boot file:** `{boot_name}`\n"
        f"- **SHA-256:** `{elf_hash}`\n"
        f"- **ELF entry:** `0x{elf.entry:08X}`\n\n"
        "This workspace contains the extracted boot ELF and the Wii input bridge. "
        "It is **not a bootable Wii game**: the PS2 CPU/device runtime and Wii GX renderer are not included. "
        "The original ISO remains untouched. Use only game images you are authorized to examine.\n\n"
        "`project.json` lists ELF/XFF/IRX file candidates by ISO path and size. This is an extension-based inventory, "
        "not proof that every listed file is loaded by the game.\n\n"
        "The input bridge is under `wii-input/`; see its README for build and hardware notes.\n",
        encoding="utf-8",
    )
    print(msg("Created Wii port workspace: {output}", output=output))
    print(msg("Status: scaffold only; this is not a bootable Wii conversion."))
    print(msg("Extracted PS2 boot executable: assets/game.elf ({address:#010x} entry)", address=elf.entry))
    return 0


def translate_elf_command(args: argparse.Namespace) -> int:
    """Run PS2Recomp's host-side analysis and C++ generation stages."""
    elf_path = args.elf.resolve()
    analyzer = args.analyzer.resolve()
    recompiler = args.recompiler.resolve()
    output = args.output.resolve()

    for label, path in (("ELF", elf_path), ("PS2Recomp analyzer", analyzer), ("PS2Recomp recompiler", recompiler)):
        if not path.is_file():
            raise DiscError(f"{label} file was not found: {path}")
    if output.exists():
        raise DiscError(f"Output path already exists; choose a new path: {output}")

    digest = hashlib.sha256()
    with elf_path.open("rb") as source:
        source_bytes = os.fstat(source.fileno()).st_size
        header = source.read(ELF_HEADER_SIZE)
        elf = parse_elf_header(header, source_bytes)
        digest.update(header)
        bytes_read = len(header)
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
            bytes_read += len(chunk)
        load_plan = elf_load_plan(lambda offset, length: stream_read_at(source, offset, length), source_bytes, elf)
    if bytes_read != source_bytes:
        raise DiscError("PS2 ELF changed while it was being read; retry with a stable input file.")

    output.mkdir(parents=True)
    config_path = output / "recomp.toml"
    print(msg("Stage 1/2: analyzing the PS2 ELF with PS2Recomp"))
    analyzed = subprocess.run([str(analyzer), str(elf_path), str(config_path)], check=False)
    if analyzed.returncode != 0:
        raise DiscError(f"PS2Recomp analyzer failed with exit code {analyzed.returncode}; see {output}")
    if not config_path.is_file():
        raise DiscError(f"PS2Recomp analyzer reported success but did not create {config_path}")

    print(msg("Stage 2/2: generating target-independent C++"))
    compiled = subprocess.run([str(recompiler), str(config_path)], check=False)
    if compiled.returncode != 0:
        raise DiscError(f"PS2Recomp failed with exit code {compiled.returncode}; see {output}")

    generated_dir = output / "output"
    cpp_files = sorted(path.relative_to(output).as_posix() for path in generated_dir.rglob("*.cpp")) if generated_dir.is_dir() else []
    if not cpp_files:
        raise DiscError(f"PS2Recomp completed without generating C++ files under {generated_dir}")

    report = {
        "format_version": 1,
        "source_elf": elf_path.name,
        "source_sha256": digest.hexdigest(),
        "source_bytes": source_bytes,
        "ps2_elf": asdict(elf),
        "ps2_elf_load_plan": load_plan,
        "engine": "PS2Recomp",
        "generated_cpp": cpp_files,
        "wii_executable": None,
        "status": "ps2_cpp_generated_not_wii_bootable",
        "blockers": [
            "Wii/PPC build of generated code and PS2 runtime",
            "game-loaded module capture, linking, and relocation handling where required",
            "PS2 VU, Graphics Synthesizer, IOP, sound, storage, kernel, and timing services",
        ],
    }
    (output / "stage.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(msg("Generated {count} C++ source files in {generated_dir}",
              count=len(cpp_files), generated_dir=generated_dir))
    print(msg("Status: PS2 code generation only; no Wii executable was produced."))
    return 0


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def _write_json(path: Path, data: dict[str, object]) -> None:
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    temporary.replace(path)


def verify_ee_units(generated: Path, kib: int) -> dict[str, int]:
    """Check generated resident and XFF dispatch tables before the lengthy PPC compilation."""
    table = (generated / "table.cpp").read_text(encoding="utf-8")
    rows = re.findall(r"\{0x([\da-fA-F]+)u,\s*(\d+)u,\s*&(\w*unit_[\da-fA-F]+),\s*(\w+)\}", table)
    sizes = {int(size) for _, size, _, _ in rows}
    if sizes != {kib * 1024}:
        raise DiscError(f"Generated EE unit sizes {sorted(sizes)} do not match {kib} KiB")
    names = {name for _, _, name, _ in rows}
    if len(names) != len(rows) or names != {p.stem for p in generated.glob("*unit_*.cpp")}:
        raise DiscError("Generated EE translation table and unit sources do not match")

    # A unit split introduces new entries wherever control crosses a boundary.
    # Check the generator's entry table against its actual dispatch cases,
    # including destinations in units that appear later in table.cpp.
    valid = {}
    calls = []
    origins = set()
    for addr, _, name, array in rows:
        base = int(addr, 16)
        origin = (name.rsplit("unit_", 1)[0], base)
        if base % (kib * 1024) or origin in origins:
            raise DiscError(f"Overlapping or misaligned EE unit {name}")
        origins.add(origin)
        source = (generated / (name + ".cpp")).read_text(encoding="utf-8")
        # A bit for each instruction, the first in a word's top bit, then the number of entries before each word
        # (generated.hpp, UnitInfo::entries). An entry's ID is its place among the unit's entries, from 1.
        words = kib * 8
        dense = re.search(r"const std::uint32_t " + re.escape(array) + r"\[(\d+)\] = \{([^}]+)\};", source)
        if not dense or int(dense[1]) != 2 * words:
            raise DiscError(f"Missing or invalid EE entry array for {name}")
        values = [v.strip() for v in dense[2].strip().rstrip(",").split(",")]
        if len(values) != 2 * words or not all(re.fullmatch(r"(?:0x[0-9a-fA-F]+|\d+)u?", v) for v in values):
            raise DiscError(f"Malformed EE entry array for {name}")
        values = [int(v.rstrip("u"), 0) for v in values]
        cases = re.findall(r"case (\d+)u: goto [EL]_([0-9a-fA-F]{8});", source)
        targets = {int(i): int(pc, 16) for i, pc in cases}
        used = set()
        for word in range(words):
            if values[word] > 0xffffffff or values[words + word] != len(used):
                raise DiscError(f"Wrong EE entry count in {name}")
            for bit in range(32):
                if not values[word] & (0x80000000 >> bit):
                    continue
                entry = len(used) + 1
                if targets.get(entry) != base + (word * 32 + bit) * 4:
                    raise DiscError(f"EE entry {entry} in {name} does not dispatch to its declared address")
                used.add(entry)
        if len(used) != len(cases):
            raise DiscError(f"Unmatched EE dispatch cases in {name}")
        valid[name] = used
        calls.extend(re.findall(r"\b(\w*unit_[0-9a-fA-F]+)\(c, (\d+)u,", source))
    for target, entry in calls:
        if target not in valid or int(entry) not in valid[target]:
            raise DiscError(f"Generated EE direct call has no target in {target} at entry {entry}")
    return {"units": len(valid), "entries": sum(map(len, valid.values())), "direct_calls": len(calls)}


def translate_game_command(args: argparse.Namespace) -> int:
    """Run ps2-native-recomp's offline ELF plus XFF module translator."""
    elf_path = args.elf.resolve()
    recompiler = args.recompiler.resolve()
    modules = args.modules.resolve() if args.modules else None
    runtime_bin = args.runtime_bin.resolve() if args.runtime_bin else None
    output = args.output.resolve()

    if not elf_path.is_file():
        raise DiscError(f"PS2 ELF file was not found: {elf_path}")
    if not recompiler.is_file():
        raise DiscError(f"eerecomp executable was not found: {recompiler}")
    if modules is not None and not modules.is_dir():
        raise DiscError(f"Runtime module directory was not found: {modules}")
    if runtime_bin is not None and not runtime_bin.is_dir():
        raise DiscError(f"Tool runtime directory was not found: {runtime_bin}")
    if output.exists():
        raise DiscError(f"Output path already exists; choose a new path: {output}")

    source_bytes = elf_path.stat().st_size
    with elf_path.open("rb") as source:
        elf = parse_elf_header(source.read(ELF_HEADER_SIZE), source_bytes)
        load_plan = elf_load_plan(lambda offset, length: stream_read_at(source, offset, length), source_bytes, elf)
    if elf.machine != PS2_EM_MIPS:
        raise DiscError(f"Expected a PS2 MIPS ELF (e_machine={PS2_EM_MIPS}), found {elf.machine}.")

    module_files = sorted(path for path in modules.rglob("*") if path.is_file()) if modules else []
    module_manifest = [
        {
            "path": path.relative_to(modules).as_posix(),
            "bytes": path.stat().st_size,
            "sha256": _sha256_file(path),
        }
        for path in module_files
    ]

    output.mkdir(parents=True)
    generated = output / "generated"
    command = [str(recompiler), str(elf_path)]
    if modules is not None:
        command.extend(["--modules", str(modules)])
    if args.ee_unit_kib != 16:
        command.extend(["--ee-unit-kib", str(args.ee_unit_kib)])
    command.extend(["--out", str(generated), "--stats"])
    print(msg("Stage 1/1: translating the PS2 ELF and discovered runtime modules"))
    environment = os.environ.copy()
    path_entries = [str(recompiler.parent)]
    if runtime_bin is not None:
        path_entries.append(str(runtime_bin))
    if environment.get("PATH"):
        path_entries.append(environment["PATH"])
    environment["PATH"] = os.pathsep.join(path_entries)
    completed = subprocess.run(
        command, check=False, text=True, capture_output=True, errors="replace", env=environment
    )
    (output / "recompiler.log").write_text(completed.stdout + completed.stderr, encoding="utf-8")
    if completed.returncode != 0:
        raise DiscError(f"eerecomp failed with exit code {completed.returncode}; see {output / 'recompiler.log'}")

    cpp_files = sorted(path.relative_to(output).as_posix() for path in generated.rglob("*.cpp"))
    if not cpp_files or not (generated / "units.hpp").is_file() or not (generated / "table.cpp").is_file():
        raise DiscError(f"eerecomp completed without a complete generated C++ unit set under {generated}")
    dispatch = verify_ee_units(generated, args.ee_unit_kib)

    report = {
        "format_version": 1,
        "engine": "ps2-native-recomp/eerecomp",
        "ee_unit_kib": args.ee_unit_kib,
        "ee_dispatch": dispatch,
        "source_elf": elf_path.name,
        "source_sha256": _sha256_file(elf_path),
        "source_bytes": source_bytes,
        "ps2_elf": asdict(elf),
        "ps2_elf_load_plan": load_plan,
        "runtime_module_directory": str(modules) if modules else None,
        "runtime_module_files": module_manifest,
        "generated_cpp": cpp_files,
        "generated_cpp_count": len(cpp_files),
        "wii_executable": None,
        "status": "ps2_cpp_generated_not_wii_bootable",
        "blockers": [
            "PS2 runtime/device implementation and event-safe integration",
            "Wii GX renderer and PS2 VU/GS/IOP/SIF/SPU2 support",
            "Wii executable link, DOL packaging, and game-level validation",
        ],
    }
    _write_json(output / "translation.json", report)
    print(msg("Generated {count} C++ files in {generated}", count=len(cpp_files), generated=generated))
    print(msg("Status: generated PS2 code only; no Wii executable was produced."))
    return 0


def compile_ppc_command(args: argparse.Namespace) -> int:
    """Compile generated game C++ into Wii PowerPC object files, without linking."""
    from tools import ppc_progress

    source_root = args.input.resolve()
    runtime_include = args.runtime_include.resolve()
    output = args.output.resolve()
    compiler_arg = str(args.compiler)
    compiler = Path(compiler_arg).expanduser()
    if not compiler.is_file():
        located = shutil.which(compiler_arg)
        if located is None:
            raise DiscError(f"PowerPC C++ compiler was not found: {compiler_arg}")
        compiler = Path(located)
    compiler = compiler.resolve()

    if not source_root.is_dir():
        raise DiscError(f"Generated C++ directory was not found: {source_root}")
    is_ee_generated = (source_root / "units.hpp").is_file() and (source_root / "table.cpp").is_file()
    is_iop_generated = (
        (source_root / "ioprecomp.strict-aot").is_file()
        and (source_root / "iop_table.cpp").is_file()
        and (source_root / "iop_module_table.cpp").is_file()
    )
    if not (is_ee_generated or is_iop_generated):
        raise DiscError(
            f"{source_root} is not a recognized eerecomp or strict ioprecomp generated-code directory"
        )
    if not (runtime_include / "ps2" / "generated.hpp").is_file():
        raise DiscError(f"PS2 runtime include directory is incomplete: {runtime_include}")
    runtime_source = Path(args.runtime_source).resolve() if getattr(args, "runtime_source", None) else runtime_include.parent / "src"
    if is_iop_generated and not (runtime_source / "iop" / "iop.hpp").is_file():
        raise DiscError(f"IOP runtime source directory is incomplete: {runtime_source}")
    include_roots = [("generated", source_root), ("runtime_include", runtime_include)]
    if is_iop_generated:
        include_roots.append(("runtime_source", runtime_source))
    if output == source_root or source_root in output.parents:
        raise DiscError("Object output must be outside the generated C++ directory.")
    if output.exists() and not args.resume:
        raise DiscError(f"Output path already exists; choose a new path: {output}")
    if output.exists() and not output.is_dir():
        raise DiscError(f"Object output exists but is not a directory: {output}")
    if args.jobs < 1 or args.jobs > 32:
        raise DiscError("--jobs must be between 1 and 32.")

    input_files = []
    cpp_files = []
    sources = []
    for root_name, root in include_roots:
        for path in sorted(item for item in root.rglob("*") if item.is_file()):
            item = {"path": path.relative_to(root).as_posix(), "sha256": _sha256_file(path)}
            input_files.append({"root": root_name, **item})
            if root_name == "generated" and path.match("*.cpp"):
                cpp_files.append(path)
                sources.append(item)
    if not cpp_files:
        raise DiscError(f"No generated C++ source files were found under {source_root}")
    version = subprocess.run([str(compiler), "--version"], check=False, text=True, capture_output=True, errors="replace")
    if version.returncode != 0:
        raise DiscError(f"Could not query the C++ compiler version: {compiler}")
    version_line = version.stdout.splitlines()[0] if version.stdout.splitlines() else compiler.name

    flags = [
        "-DGEKKO", "-mrvl", "-mcpu=750", "-meabi", "-mhard-float",
        "-DPS2WII_WII=1", "-DPS2WII_STATIC_ONLY=1",
        "-std=gnu++20", f"-{args.optimization}",
    ]
    if args.boot_diagnostics:
        flags.append("-DPS2WII_BOOT_DIAGNOSTICS=1")
    build_state = {
        "compiler": str(compiler),
        "compiler_version": version_line,
        "target": "Nintendo Wii PowerPC 750 EABI",
        "optimization": args.optimization,
        "translation_kind": "iop" if is_iop_generated else "ee",
        "boot_diagnostics": args.boot_diagnostics,
        "flags": flags,
        "source_directory": str(source_root),
        "runtime_include": str(runtime_include),
        "runtime_source": str(runtime_source) if is_iop_generated else None,
        "sources": sources,
        "input_files": input_files,
    }
    state_path = output / "compile-state.json"
    if output.exists():
        if state_path.is_file():
            try:
                previous_state = json.loads(state_path.read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError) as exc:
                raise DiscError(f"Cannot read prior compile state at {state_path}: {exc}") from exc
            legacy_ee_state = dict(build_state)
            legacy_ee_state.pop("translation_kind", None)
            legacy_ee_state.pop("runtime_source", None)
            compatible_legacy_ee_state = is_ee_generated and previous_state == legacy_ee_state
            if previous_state != build_state and not compatible_legacy_ee_state:
                raise DiscError("Cannot resume: compiler, flags, or generated C++ inputs changed.")
        elif any(output.iterdir()):
            raise DiscError("Cannot resume this directory because it has no compile-state.json manifest.")
    else:
        output.mkdir(parents=True)
    _write_json(state_path, build_state)

    # Older manifests remain readable, but an object without a successful
    # compilation receipt must be rebuilt once, even if its header looks valid.
    build_id = hashlib.sha256(json.dumps([build_state, _sha256_file(compiler)],
                                        sort_keys=True).encode()).hexdigest()
    journal = output / "compile-progress.jsonl"
    completed = ppc_progress.completed(journal, build_id) if args.resume else {}

    def compile_one(source: Path):
        relative = source.relative_to(source_root)
        name = relative.as_posix()
        object_path = output / relative.with_suffix(".o")
        if name in completed and ppc_progress.object_digest(object_path) == completed[name]:
            return (name, object_path, 0, "", ""), None
        command = [
            str(compiler), *flags,
            *(f"-I{root}" for _, root in include_roots),
            "-c", str(source),
        ]
        code, stdout, stderr, digest = ppc_progress.compile_object(command, object_path)
        return (name, object_path, code, stdout, stderr), digest

    results: list[tuple[str, Path, int, str, str]] = []
    reused = 0
    with journal.open("ab+") as progress, ThreadPoolExecutor(max_workers=args.jobs) as executor:
        if progress.tell():
            progress.seek(-1, os.SEEK_END)
            if progress.read(1) != b"\n":
                progress.write(b"\n")  # isolate a torn last line from the next receipt
        futures = [executor.submit(compile_one, source) for source in cpp_files]
        for completed_count, future in enumerate(as_completed(futures), start=1):
            result, digest = future.result()
            results.append(result)
            if digest:
                progress.write((json.dumps([build_id, result[0], digest]) + "\n").encode())
                progress.flush()
            elif result[2] == 0:
                reused += 1
            if completed_count == 1 or completed_count % 8 == 0 or completed_count == len(futures):
                print(msg("PowerPC compile progress: {completed_count}/{total}",
                          completed_count=completed_count, total=len(futures)))
    results.sort(key=lambda item: item[0])

    log_parts: list[str] = []
    failures: list[dict[str, object]] = []
    for relative, object_path, return_code, stdout, stderr in results:
        if stdout or stderr:
            log_parts.append(f"===== {relative} =====\n{stdout}{stderr}")
        if return_code != 0:
            failures.append({"source": relative, "return_code": return_code})
    (output / "compile.log").write_text("\n".join(log_parts), encoding="utf-8")

    objects = [item[1] for item in results if item[2] == 0]
    report = {
        "format_version": 1,
        "compiler": str(compiler),
        "compiler_version": version_line,
        "target": "Nintendo Wii PowerPC 750 EABI",
        "optimization": args.optimization,
        "translation_kind": "iop" if is_iop_generated else "ee",
        "boot_diagnostics": args.boot_diagnostics,
        "jobs": args.jobs,
        "resumed": args.resume,
        "reused_objects": reused,
        "compile_attempts": len(results) - reused,
        "source_directory": str(source_root),
        "source_count": len(cpp_files),
        "object_count": len(objects),
        "object_bytes": sum(path.stat().st_size for path in objects),
        "objects": [path.relative_to(output).as_posix() for path in objects],
        "failures": failures,
        "wii_executable": None,
        "status": "ppc_objects_compiled_not_linked" if not failures else "ppc_compile_failed",
        "blockers": [] if not failures else ["Resolve compiler errors recorded in compile.log"],
    }
    _write_json(output / "compile-report.json", report)
    if failures:
        first = failures[0]
        raise DiscError(
            f"PowerPC compilation failed for {len(failures)} of {len(cpp_files)} files; "
            f"first failure: {first['source']}; see {output / 'compile.log'}"
        )

    warning_count = sum(item[4].count("warning:") for item in results)
    print(msg("Compiled {count} {kind} PowerPC objects ({size} bytes) with {version_line}",
              count=len(objects), kind=report['translation_kind'], size=report['object_bytes'], version_line=version_line))
    print(msg("Compiler warnings: {warning_count}; see {log}",
              warning_count=warning_count, log=output / 'compile.log'))
    print(msg("Status: Wii-target objects only; no PS2 runtime was linked and no DOL was produced."))
    return 0


def _inspect_ppc_object_sections(path: Path) -> dict[str, int]:
    """Read allocatable section sizes from one 32-bit big-endian PPC ET_REL object."""
    try:
        data = path.read_bytes()
    except OSError as exc:
        raise DiscError(f"Cannot read PowerPC object {path}: {exc}") from exc
    if len(data) < 52 or data[:6] != b"\x7fELF\x01\x02":
        raise DiscError(f"Expected a 32-bit big-endian ELF object: {path}")
    elf_type, machine = struct.unpack_from(">HH", data, 16)
    if elf_type != 1 or machine != 20:
        raise DiscError(f"Expected a relocatable Wii PowerPC object (ET_REL, e_machine=20): {path}")
    shoff = struct.unpack_from(">I", data, 32)[0]
    shentsize, shnum, shstrndx = struct.unpack_from(">HHH", data, 46)
    if shentsize < 40 or shnum == 0 or shstrndx >= shnum or shoff + shentsize * shnum > len(data):
        raise DiscError(f"Malformed ELF section table in {path}")
    headers = [struct.unpack_from(">IIIIIIIIII", data, shoff + i * shentsize) for i in range(shnum)]
    names_header = headers[shstrndx]
    names_offset, names_size = names_header[4], names_header[5]
    if names_offset + names_size > len(data):
        raise DiscError(f"Malformed ELF section-name table in {path}")
    names = data[names_offset:names_offset + names_size]
    sizes = {"text": 0, "rodata": 0, "data": 0, "bss": 0, "other_alloc": 0, "writable": 0, "relocations": 0}
    for name_offset, section_type, flags, _addr, file_offset, section_size, *_ in headers:
        if name_offset >= len(names):
            continue
        name_end = names.find(b"\0", name_offset)
        section_name = names[name_offset:name_end].decode("ascii", "replace")
        if section_type in (SHT_RELA, SHT_REL):
            sizes["relocations"] += section_size
            continue
        if not (flags & 2) or section_size == 0:
            continue
        if flags & 1:
            sizes["writable"] += section_size
        if section_type != 8 and file_offset + section_size > len(data):
            raise DiscError(f"ELF section {section_name} extends beyond {path}")
        if section_type == 8:
            sizes["bss"] += section_size
        elif section_name.startswith(".text"):
            sizes["text"] += section_size
        elif section_name.startswith(".rodata"):
            sizes["rodata"] += section_size
        elif section_name.startswith((".data", ".sdata", ".got")):
            sizes["data"] += section_size
        else:
            sizes["other_alloc"] += section_size
    return sizes


def _generated_unit_identity(stem: str) -> tuple[str, int] | None:
    match = re.fullmatch(r"(m_\d+_.+)_unit_([0-9A-Fa-f]+)", stem)
    if match:
        return match.group(1), int(match.group(2), 16)
    match = re.fullmatch(r"unit_([0-9A-Fa-f]+)", stem)
    if match:
        return "boot", int(match.group(1), 16)
    return None


def group_hot_units(groups, profiles, limit, min_reuses):
    """Merge strongly coupled units within each module using single-unit traces."""
    singles = {(name, n): [unit] for name in sorted(groups) if name != "boot"
               for n, unit in enumerate(sorted(groups[name], key=lambda item: item["id"]))}
    weights, pairs = overlay_observations(singles, profiles)
    if min_reuses < 1 or not pairs:
        raise DiscError("Grouping needs reuse evidence and a positive minimum count")
    # Treat each cluster as indivisible. A direct call between its members
    # stays native within the linked block instead of entering a trampoline.
    owner = {key: key for key in singles}
    clusters = {key: [key] for key in singles}
    sizes = {key: unit[0]["estimated_overlay_bytes"] for key, unit in singles.items()}
    edges = sorted((-weight, a, b) for a, peers in pairs.items() for b, weight in peers.items()
                   if a < b and weight >= min_reuses and a[0] == b[0])
    for _, a, b in edges:
        left, right = sorted((owner[a], owner[b]))
        if left == right or sizes[left] + sizes[right] > limit:
            continue
        sizes[left] += sizes[right]
        for key in clusters.pop(right):
            owner[key] = left
            clusters[left].append(key)
    blocks, remap, counts = [], {}, {}
    for ordinal, (key, members) in enumerate(sorted(clusters.items())):
        name = key[0]
        blocks.append({"module": name, "index": counts.get(name, 0), "estimated_bytes": sizes[key],
                       "units": [singles[m][0] for m in sorted(members)]})
        counts[name] = counts.get(name, 0) + 1
        remap.update((m, ordinal) for m in members)
    # Project only a placement hint. Merged references are no longer
    # observable as switches. A new run must measure actual reloads.
    spread = {}
    for key, peers in pairs.items():
        for peer, weight in peers.items():
            i, j = sorted((remap[key], remap[peer]))
            if i != j:
                spread[i, j] = max(spread.get((i, j), 0), weight)
    layout = {(c["module"], c["index"]): [u["id"] for u in c["units"]] for c in blocks}
    hint = {"profile_kind": "projected_unit_weights", "overlay_layout": overlay_layout_hash(layout),
            "overlay_load_samples": sorted({remap[key] for key in weights}),
            "overlay_reuse_pairs": [[i, j, count] for (i, j), count in sorted(spread.items())]}
    return blocks, hint


def plan_overlays_command(args: argparse.Namespace) -> int:
    """Partition compiled eerecomp units into bounded code chunks and emit resident trampolines."""
    generated = args.generated.resolve()
    objects = args.objects.resolve()
    output = args.output.resolve()
    if not (generated / "units.hpp").is_file() or not (generated / "table.cpp").is_file():
        raise DiscError(f"Expected an eerecomp generated directory with units.hpp and table.cpp: {generated}")
    if not objects.is_dir():
        raise DiscError(f"PowerPC object directory was not found: {objects}")
    if args.slot_bytes < 1024 * 1024 or args.slot_bytes > 64 * 1024 * 1024:
        raise DiscError("--slot-bytes must be between 1 MiB and 64 MiB")
    if args.units_per_chunk is not None and args.units_per_chunk < 1:
        raise DiscError("--units-per-chunk must be positive")
    if args.group_profile and args.units_per_chunk:
        raise DiscError("Choose single-unit splitting or profile-guided grouping for each plan")
    if output == generated or generated in output.parents or output == objects or objects in output.parents:
        raise DiscError("Overlay plan output must be outside the generated-source and object directories")
    if output.exists():
        raise DiscError(f"Output path already exists; choose a new path: {output}")

    table_text = (generated / "table.cpp").read_text(encoding="utf-8", errors="replace")
    table_modules = set(re.findall(r'\{"([^"\r\n]+)",\s*0x[0-9A-Fa-f]+u,', table_text))
    if not table_modules:
        raise DiscError("Could not identify any generated ModuleInfo entries in table.cpp")

    unit_sources: dict[tuple[str, int], Path] = {}
    for source in sorted(generated.rglob("*.cpp")):
        identity = _generated_unit_identity(source.stem)
        if identity is not None:
            if identity in unit_sources:
                raise DiscError(f"Duplicate generated unit identity: {identity}")
            unit_sources[identity] = source
    if not unit_sources:
        raise DiscError("No generated unit source files matched the supported eerecomp naming scheme")

    object_by_identity: dict[tuple[str, int], Path] = {}
    for obj in sorted(objects.rglob("*.o")):
        identity = _generated_unit_identity(obj.stem)
        if identity is not None:
            if identity in object_by_identity:
                raise DiscError(f"Duplicate compiled unit object: {identity}")
            object_by_identity[identity] = obj
    missing = sorted(set(unit_sources) - set(object_by_identity))
    extra = sorted(set(object_by_identity) - set(unit_sources))
    if missing or extra:
        details = []
        if missing:
            details.append(f"{len(missing)} generated units have no PPC object (first: {missing[0]})")
        if extra:
            details.append(f"{len(extra)} PPC unit objects have no generated source (first: {extra[0]})")
        raise DiscError("Cannot plan overlays: " + "; ".join(details))

    by_group: dict[str, list[dict[str, object]]] = {}
    for identity, obj in object_by_identity.items():
        group, unit_id = identity
        sections = _inspect_ppc_object_sections(obj)
        if group != "boot":
            module_name = group[2:]
            if module_name not in table_modules:
                raise DiscError(f"Generated code group {module_name!r} is absent from table.cpp")
        else:
            module_name = "boot"
        if module_name != "boot" and sections["writable"]:
            raise DiscError(
                f"Overlay unit {module_name}/0x{unit_id:04X} defines {sections['writable']} bytes of writable state; "
                "persistent overlay data is not supported yet. Move shared runtime state into the resident runtime "
                "or add persistent data sections before packaging."
            )
        unit = {
            "id": unit_id,
            "source": unit_sources[identity].name,
            "object": obj.relative_to(objects).as_posix(),
            "sections": sections,
            "estimated_overlay_bytes": sum(sections[key] for key in ("text", "rodata", "data", "bss", "other_alloc")),
        }
        by_group.setdefault(module_name, []).append(unit)
    if "boot" not in by_group:
        raise DiscError("Generated unit set has no boot-image group")
    observed_modules = set(by_group) - {"boot"}
    if observed_modules != table_modules:
        missing_modules = sorted(table_modules - observed_modules)
        missing_table_rows = sorted(observed_modules - table_modules)
        raise DiscError(
            "Compiled module groups do not match table.cpp: "
            f"missing groups={missing_modules[:3]}, missing table rows={missing_table_rows[:3]}"
        )

    chunks: list[dict[str, object]] = []
    assignments: dict[tuple[str, int], tuple[int, int]] = {}
    for module_name in sorted(name for name in by_group if name != "boot"):
        current: dict[str, object] | None = None
        for unit in sorted(by_group[module_name], key=lambda item: int(item["id"])):
            size = int(unit["estimated_overlay_bytes"])
            if size > args.slot_bytes:
                raise DiscError(f"Unit {module_name}/0x{int(unit['id']):04X} alone exceeds the overlay slot ({size} > {args.slot_bytes} bytes)")
            if (current is None or int(current["estimated_bytes"]) + size > args.slot_bytes
                    or (args.units_per_chunk and len(current["units"]) >= args.units_per_chunk)):
                current = {
                    "module": module_name,
                    "index": sum(1 for item in chunks if item["module"] == module_name),
                    "estimated_bytes": 0,
                    "units": [],
                }
                chunks.append(current)
            current["units"].append(unit)
            current["estimated_bytes"] = int(current["estimated_bytes"]) + size
            assignments[(module_name, int(unit["id"]))] = (int(current["index"]), int(current["estimated_bytes"]))

    hint = None
    if args.group_profile:
        chunks, hint = group_hot_units(by_group, args.group_profile, args.slot_bytes, args.min_reuses)
        assignments = {(c["module"], u["id"]): (c["index"], c["estimated_bytes"])
                       for c in chunks for u in c["units"]}

    call_re = re.compile(r"\b((?:m_\d+_.+_)?unit_[0-9A-Fa-f]+)\s*\(")
    cross_chunk_calls: dict[str, int] = {}
    cross_chunk_details: dict[str, int] = {}
    missing_targets: set[str] = set()
    total_direct_calls = 0
    for source in sorted(generated.rglob("*.cpp")):
        source_id = _generated_unit_identity(source.stem)
        if source_id is None:
            continue
        source_group, source_unit = source_id
        source_module = "boot" if source_group == "boot" else source_group[2:]
        source_chunk = assignments.get((source_module, source_unit))
        body = source.read_text(encoding="utf-8", errors="replace")
        for symbol in call_re.findall(body):
            if symbol.startswith("m_"):
                target_match = re.fullmatch(r"(m_\d+_.+)_unit_([0-9A-Fa-f]+)", symbol)
                target_group = target_match.group(1) if target_match else ""
                target_module = target_group[2:] if target_group else ""
                target_unit = int(target_match.group(2), 16) if target_match else -1
            else:
                target_module = "boot"
                target_match = re.fullmatch(r"unit_([0-9A-Fa-f]+)", symbol)
                target_unit = int(target_match.group(1), 16) if target_match else -1
            total_direct_calls += 1
            if (target_module, target_unit) not in object_by_identity and (target_module, target_unit) not in assignments:
                missing_targets.add(symbol)
                continue
            target_chunk = assignments.get((target_module, target_unit))
            if source_chunk is not None and target_chunk is not None and (source_module, source_chunk[0]) != (target_module, target_chunk[0]):
                edge = f"{source_module}:{source_chunk[0]}->{target_module}:{target_chunk[0]}"
                cross_chunk_calls[edge] = cross_chunk_calls.get(edge, 0) + 1
                detail = f"{source_module}/0x{source_unit:04X}->{target_module}/0x{target_unit:04X}"
                cross_chunk_details[detail] = cross_chunk_details.get(detail, 0) + 1
    if missing_targets:
        example = sorted(missing_targets)[0]
        raise DiscError(f"Generated direct call references a unit missing from this translation: {example}")

    wrappers = [
        '#include "units.hpp"',
        '#include "ps2wii/overlay_dispatch.hpp"',
        "",
        "namespace gen {",
    ]
    for module_name in sorted(name for name in by_group if name != "boot"):
        group = "m_" + module_name
        for unit in sorted(by_group[module_name], key=lambda item: int(item["id"])):
            unit_id = int(unit["id"])
            wrappers.extend([
                f"void {group}_unit_{unit_id:04X}(ps2::Cpu &c, std::uint32_t entry, std::uint32_t depth) {{",
                f'    ps2wii::invoke_overlay_unit("{module_name}", {unit_id}u, c, entry, depth);',
                "}",
                "",
            ])
    wrappers.append("}  // namespace gen")

    metadata_arrays: list[str] = []
    metadata_names: set[str] = set()
    entries_re = re.compile(r"\bconst\s+std::uint32_t\s+([A-Za-z_][A-Za-z0-9_]*)\s*\[\s*\d+\s*\]\s*=\s*\{")
    for module_name in sorted(name for name in by_group if name != "boot"):
        for unit in sorted(by_group[module_name], key=lambda item: int(item["id"])):
            source = unit_sources[("m_" + module_name, int(unit["id"]))]
            text = source.read_text(encoding="utf-8", errors="replace")
            matches = list(entries_re.finditer(text))
            if len(matches) != 1:
                raise DiscError(f"Expected exactly one generated entry table in {source.name}; found {len(matches)}")
            match = matches[0]
            depth = 1
            cursor = match.end()
            while cursor < len(text) and depth:
                if text[cursor] == "{":
                    depth += 1
                elif text[cursor] == "}":
                    depth -= 1
                cursor += 1
            if depth:
                raise DiscError(f"Unterminated generated entry table in {source.name}")
            end = text.find(";", cursor)
            if end < 0:
                raise DiscError(f"Generated entry table lacks a semicolon in {source.name}")
            name = match.group(1)
            if name in metadata_names:
                raise DiscError(f"Duplicate generated entry table name: {name}")
            metadata_names.add(name)
            metadata_arrays.append(text[match.start():end + 1].strip())

    output.mkdir(parents=True)
    report = {
        "format_version": 1,
        "status": "overlay_plan_only_not_linked_or_bootable",
        "generated_directory": str(generated),
        "object_directory": str(objects),
        "slot_bytes": args.slot_bytes,
        "units_per_chunk": args.units_per_chunk,
        "direct_generated_function_symbol_references_scanned": total_direct_calls,
        "cross_chunk_call_edges": cross_chunk_calls,
        "cross_chunk_call_details": cross_chunk_details,
        "resident_entry_table_count": len(metadata_names),
        "groups": {
            name: {
                "unit_count": len(units),
                "estimated_bytes": sum(int(unit["estimated_overlay_bytes"]) for unit in units),
                "units": units,
            }
            for name, units in sorted(by_group.items())
        },
        "chunks": chunks,
        "blockers": [
            "planning does not link a resident DOL or validate native bank sizes",
            "build and run the matching DOL and overlay package to test calls and returns",
            "native EE, IOP and VU coverage and required Wii services depend on the input",
        ],
    }
    _write_json(output / "overlay-plan.json", report)
    if hint is not None:
        _write_json(output / "placement-hint.json", hint)
    (output / "overlay_trampolines.cpp").write_text("\n".join(wrappers) + "\n", encoding="utf-8")
    metadata_source = '\n'.join([
        '#include "units.hpp"',
        "",
        "namespace gen {",
        "using namespace ps2;",
        "",
        *metadata_arrays,
        "}  // namespace gen",
        "",
    ])
    (output / "overlay_metadata.cpp").write_text(metadata_source, encoding="utf-8")
    print(msg("Planned {count} Wii code chunks for {modules} translated PS2 modules.",
              count=len(chunks), modules=len(by_group) - 1))
    print(msg("Generated {count} resident entry tables and {definitions} trampoline definitions.",
              count=len(metadata_names), definitions=sum(len(units) for name, units in by_group.items() if name != 'boot')))
    for chunk in chunks:
        print(msg("  {module}[{index}]: {size} bytes, {units} units",
                  module=chunk['module'], index=chunk['index'], size=chunk['estimated_bytes'], units=len(chunk['units'])))
    print(msg("Direct unit symbol references scanned: {total_direct_calls}; cross-chunk edges: {edges}.",
              total_direct_calls=total_direct_calls, edges=len(cross_chunk_calls)))
    print(msg("Status: plan and trampoline declarations only; no overlays or Wii game were built."))
    return 0


def _read_ppc_elf(path: Path, *, data: bytes | None = None) -> tuple[list[dict[str, object]], dict[str, tuple[int, int, int]], list[str]]:
    """Read allocatable sections and defined ELF32 PPC symbols without binutils nm."""
    if data is None:
        data = path.read_bytes()
    if len(data) < 52 or data[:6] != b"\x7fELF\x01\x02":
        raise DiscError(f"Expected a 32-bit big-endian PowerPC ELF: {path}")
    elf_type, machine = struct.unpack_from(">HH", data, 16)
    if elf_type not in (1, 2) or machine != 20:
        raise DiscError(f"Expected a PowerPC ET_REL/ET_EXEC ELF: {path}")
    shoff = struct.unpack_from(">I", data, 32)[0]
    shentsize, shnum, shstrndx = struct.unpack_from(">HHH", data, 46)
    if shentsize < 40 or shnum == 0 or shstrndx >= shnum or shoff + shentsize * shnum > len(data):
        raise DiscError(f"Malformed ELF section table in {path}")
    headers = [struct.unpack_from(">IIIIIIIIII", data, shoff + i * shentsize) for i in range(shnum)]

    def read_string(table: bytes, offset: int) -> str:
        if offset >= len(table):
            return ""
        end = table.find(b"\0", offset)
        if end < 0:
            return ""
        return table[offset:end].decode("utf-8", "replace")

    shstr_header = headers[shstrndx]
    shstr_off, shstr_size = shstr_header[4], shstr_header[5]
    if shstr_off + shstr_size > len(data):
        raise DiscError(f"Malformed section-name table in {path}")
    section_names = data[shstr_off:shstr_off + shstr_size]
    sections: list[dict[str, object]] = []
    for index, header in enumerate(headers):
        name_off, section_type, flags, address, file_off, size, link, _info, align, entsize = header
        name = read_string(section_names, name_off)
        if flags & 2 and size:
            if section_type != 8 and file_off + size > len(data):
                raise DiscError(f"ELF allocatable section {name} exceeds {path}")
            sections.append({
                "index": index, "name": name, "type": section_type, "flags": flags,
                "address": address, "offset": file_off, "size": size, "align": align,
            })

    symbols: dict[str, tuple[int, int, int]] = {}
    undefined: set[str] = set()
    for header in headers:
        if header[1] != 2 or header[9] < 16:
            continue
        _name_off, _type, _flags, _addr, file_off, size, link, _info, _align, entsize = header
        if link >= len(headers) or file_off + size > len(data):
            raise DiscError(f"Malformed ELF symbol table in {path}")
        strings_header = headers[link]
        strings_off, strings_size = strings_header[4], strings_header[5]
        if strings_off + strings_size > len(data):
            raise DiscError(f"Malformed ELF symbol string table in {path}")
        strings = data[strings_off:strings_off + strings_size]
        table = data[file_off:file_off + size]
        for offset in range(0, len(table) - 15, entsize):
            name_off, value, symbol_size, info, _other, shndx = struct.unpack_from(">IIIBBH", table, offset)
            name = read_string(strings, name_off)
            if name and shndx == 0 and info >> 4 in (1, 2):
                if elf_type == 2:
                    raise DiscError(f"Linked PowerPC ELF retains unresolved symbol {name}: {path}")
                undefined.add(name)
            if name and shndx not in (0, 0xFFF1, 0xFFF2):
                previous = symbols.get(name)
                if previous is None or symbol_size > previous[1]:
                    symbols[name] = (value, symbol_size, shndx)
    return sections, symbols, sorted(undefined)


def _generated_function_symbol(module: str, unit_id: int) -> str:
    function = f"unit_{unit_id:04X}" if module == "boot" else f"m_{module}_unit_{unit_id:04X}"
    return f"_ZN3gen{len(function)}{function}ERN3ps23CpuEjj"


def _fixed_record(value: str, size: int, description: str) -> bytes:
    encoded = value.encode("utf-8")
    if not encoded or len(encoded) >= size or b"\0" in encoded:
        raise DiscError(f"{description} must fit in {size - 1} UTF-8 bytes: {value!r}")
    return encoded + bytes(size - len(encoded))


def overlay_imports_command(args: argparse.Namespace) -> int:
    """Emit GCC/linker keep roots for generated-object imports absent from that object set."""
    objects_dir = args.objects.resolve()
    output = args.output.resolve()
    if not objects_dir.is_dir():
        raise DiscError(f"PowerPC object directory was not found: {objects_dir}")
    if output == objects_dir or objects_dir in output.parents:
        raise DiscError("Overlay import response file must be outside the object directory")
    objects = sorted(objects_dir.rglob("*.o"))
    if not objects:
        raise DiscError(f"No PowerPC objects were found under {objects_dir}")
    defined: set[str] = set()
    undefined: set[str] = set()
    for path in objects:
        _sections, symbols, missing = _read_ppc_elf(path)
        defined.update(symbols)
        undefined.update(missing)
    imports = sorted(undefined - defined)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text("\n".join(f"-Wl,-u,{symbol}" for symbol in imports) + "\n", encoding="ascii")
    print(msg("Kept {count} external symbols referenced by the generated Wii code in {output}.",
              count=len(imports), output=output))
    return 0


def overlay_layout_hash(layout):
    """Identify the ordered chunk table and its unit membership across relinks."""
    rows = [(module, index, sorted(units)) for (module, index), units in layout.items()]
    return hashlib.sha256(json.dumps(rows, separators=(",", ":")).encode()).hexdigest()


def overlay_observations(units_by_chunk, profiles, linked_sizes=None):
    layout = {key: [unit["id"] for unit in units_by_chunk[key]] for key in sorted(units_by_chunk)}
    keys = list(layout)
    weights = {}
    evictions = {}
    for profile in profiles:
        try:
            report = json.loads(profile.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            raise DiscError(f"Cannot read overlay profile {profile}: {exc}") from exc
        if not isinstance(report, dict) or report.get("overlay_layout") != overlay_layout_hash(layout):
            raise DiscError(f"Profile {profile} does not match the overlay plan")
        if report.get("overlay_profile_disabled"):
            raise DiscError(f"Reuse profiling was disabled in {profile}. Rebuild with PS2WII_REUSE_PROFILE=1.")
        if "overlay_memory_bytes" in report:
            sizes = report["overlay_memory_bytes"]
            if (not isinstance(sizes, list) or len(sizes) != len(keys)
                    or any(type(n) is not int or not 0 < n <= 0xffffffff for n in sizes)):
                raise DiscError(f"Invalid linked overlay sizes in {profile}")
            if linked_sizes is not None:
                for key, size in zip(keys, sizes):
                    linked_sizes[key] = max(size, linked_sizes.get(key, 0))
        samples = report.get("overlay_load_samples")
        reuse = report.get("overlay_reuse_pairs", [])
        if not isinstance(reuse, list):
            raise DiscError(f"Invalid overlay reuse data in {profile}")
        if not isinstance(samples, list) or (not samples and not reuse):
            raise DiscError(f"No overlay load samples in {profile}")
        for index in samples:
            if type(index) is not int or not 0 <= index < len(keys):
                raise DiscError(f"Invalid overlay index in {profile}")
            key = keys[index]
            weights[key] = weights.get(key, 0) + 1
        pairs = report.get("overlay_evictions", [])
        if not isinstance(pairs, list):
            raise DiscError(f"Invalid overlay evictions in {profile}")
        for pair in pairs:
            if (not isinstance(pair, list) or len(pair) != 2 or pair[0] == pair[1]
                    or any(type(i) is not int or not 0 <= i < len(keys) for i in pair)):
                raise DiscError(f"Invalid overlay eviction pair in {profile}")
        # Whole-run reuse data includes hits and caller restorations. Sparse
        # eviction samples can also describe blocks beyond the measured set.
        for pair in reuse:
            if (not isinstance(pair, list) or len(pair) != 3 or pair[0] == pair[1]
                    or any(type(i) is not int or not 0 <= i < len(keys) for i in pair[:2])
                    or type(pair[2]) is not int or not 0 < pair[2] <= 0xffffffff):
                raise DiscError(f"Invalid overlay reuse pair in {profile}")
        for i, j, frequency in [(*pair, 1) for pair in pairs] + reuse:
            source, victim = keys[i], keys[j]
            # Both matter, even when sparse sampling saw only the incoming block.
            weights.setdefault(victim, 1)
            weights.setdefault(source, 1)
            for a, b in ((source, victim), (victim, source)):
                neighbors = evictions.setdefault(a, {})
                neighbors[b] = neighbors.get(b, 0) + frequency
    return weights, evictions


def overlay_graph(chunks, edges):
    names = {f"{m}:{i}": (m, i) for m, i in chunks}
    graph = {key: {} for key in chunks}
    if not isinstance(edges, dict):
        raise DiscError("Invalid overlay call graph")
    for edge, weight in edges.items():
        left, _, right = edge.partition("->")
        if left not in names or right not in names or not isinstance(weight, int) or weight < 0:
            raise DiscError(f"Invalid overlay call edge: {edge}")
        a, b = names[left], names[right]
        graph[a][b] = graph[b][a] = graph[a].get(b, 0) + weight
    return graph


def assign_overlay_banks(chunks, edges, slot_bytes: int, plan_bytes: int, observed=None, evictions=None):
    """Place heavily connected chunks in distinct banks under a fixed MEM2 limit."""
    if not chunks or not isinstance(plan_bytes, int) or plan_bytes <= 0 or slot_bytes <= 0:
        raise DiscError("Invalid overlay plan size")
    # Leave 1/16 of the estimated size for linker alignment and branch stubs.
    # Check actual ELF extents again after linking, including zero-fill sections.
    banks = max(1, min(len(chunks), slot_bytes // ((plan_bytes * 17 + 15) // 16)))
    stride = slot_bytes if banks == 1 else (slot_bytes // banks) & ~0xffff
    if stride <= 0:
        raise DiscError("Invalid overlay bank alignment")
    graph = overlay_graph(chunks, edges)
    placement = {}
    counts = [0] * banks
    observed = observed or {}
    evictions = evictions or {}
    activity = [0] * banks
    # Indirect calls across modules are not represented in the static graph.
    # Spread the observed working set first, then place remaining code by graph.
    for key in sorted(graph, key=lambda k: (-sum(evictions.get(k, {}).values()),
                                            -observed.get(k, 0), -sum(graph[k].values()), k)):
        conflicts = [0] * banks
        for neighbor, frequency in evictions.get(key, {}).items():
            if neighbor in placement:
                conflicts[placement[neighbor]] += frequency
        costs = [0] * banks
        for neighbor, weight in graph[key].items():
            if neighbor in placement:
                costs[placement[neighbor]] += weight
        bank = min(range(banks), key=lambda i: (conflicts[i], activity[i] if key in observed else 0,
                                                costs[i], counts[i], i))
        placement[key] = bank
        activity[bank] += observed.get(key, 0)
        counts[bank] += 1
    # An early greedy placement can become expensive as the rest of a hot
    # group is assigned. Move only on strict reductions in measured conflicts.
    for _ in range(banks):
        moved = False
        for key, current in placement.items():
            penalties = [0] * banks
            for peer, weight in evictions.get(key, {}).items():
                penalties[placement[peer]] += weight
            if penalties[current] == min(penalties):
                continue
            costs = [0] * banks
            for peer, weight in graph[key].items():
                costs[placement[peer]] += weight
            dest = min(range(banks), key=lambda i: (penalties[i], costs[i], counts[i], i))
            counts[current] -= 1
            counts[dest] += 1
            placement[key] = dest
            moved = True
        if not moved:
            break
    return stride, placement


def overlay_bank_layout(chunks, edges, capacity, plan_bytes, observed, conflicts, linked_sizes=None):
    """Try unequal banks only when they improve measured conflict weight."""
    stride, fixed = assign_overlay_banks(chunks, edges, capacity, plan_bytes, observed, conflicts)
    best = ([stride] * (1 + max(fixed.values())), fixed)

    def penalty(layout, costs=conflicts):
        return sum(weight for key, peers in costs.items() for peer, weight in peers.items()
                   if key < peer and layout[key] == layout[peer])

    lowest = penalty(fixed)
    if not lowest:
        return best
    graph = overlay_graph(chunks, edges)
    order = sorted(chunks, key=lambda k: (-sum(conflicts.get(k, {}).values()), -observed.get(k, 0),
                                          -sum(graph[k].values()), k))
    required, measured = {}, {}
    for key, units in chunks.items():
        sizes = [unit.get("estimated_overlay_bytes") for unit in units]
        if not all(type(size) is int and size > 0 for size in sizes):
            return best
        # Leave 32 KiB per block for linker stubs and alignment. The actual
        # linked extent, including BSS, is checked against the chosen bank.
        required[key] = (sum(sizes) + 32768 + 4095) & ~4095
        if linked_sizes and key in linked_sizes:
            # A prior link includes branch stubs and alignment. Allow room for
            # address changes. The new ELF must still fit before packaging.
            measured[key] = (max(sum(sizes), linked_sizes[key]) + 1024 + 255) & ~255

    # Keep the original frequency-first placement as the baseline. A second
    # pass prioritizes conflicts avoided per byte reserved. It must improve
    # conflict weight without increasing the size-weighted score. Neither
    # score predicts actual reads, which depend on the exact access order.
    for candidate in _pack_overlay_banks(order, required, graph, capacity, conflicts):
        score = penalty(candidate[1])
        if score < lowest:
            lowest, best = score, candidate
            if not score:
                return best

    for widths in (required, measured):
        if len(widths) != len(chunks):
            continue
        weighted = {k: {peer: count * (widths[k] + widths[peer]) for peer, count in peers.items()}
                    for k, peers in conflicts.items()}
        density = sorted(order, key=lambda k: -(sum(weighted.get(k, {}).values()) * capacity // widths[k]))
        passes = [(density, weighted)]
        if widths is measured:
            passes.insert(0, (order, conflicts))
        for priority, costs in passes:
            limit = penalty(best[1], weighted)
            for candidate in _pack_overlay_banks(priority, widths, graph, capacity, costs):
                score = penalty(candidate[1])
                if score < lowest and penalty(candidate[1], weighted) <= limit:
                    lowest, best = score, candidate
                    if not score:
                        return best
    return best


def _pack_overlay_banks(order, required, graph, capacity, conflicts):
    """Yield a complete placement after each pass, keeping empty banks reusable."""
    # Reserve space for the largest block before smaller hot blocks consume
    # the entire budget. Otherwise a late large block can force the equal-
    # sized fallback even though it can share a bank with cold code.
    largest = max(order, key=required.get)
    order = [largest, *(key for key in order if key != largest)]
    widths, members, layout = [], [], {}
    for _ in range(6):
        previous = layout.copy()
        for key in order:
            if key in layout:
                old = layout.pop(key)
                members[old].remove(key)
                widths[old] = max((required[q] for q in members[old]), default=0)
            free = capacity - sum(widths)
            costs = [0] * (len(widths) + 1)
            static = costs.copy()
            for other, weight in conflicts.get(key, {}).items():
                if other in layout:
                    costs[layout[other]] += weight
            for other, weight in graph[key].items():
                if other in layout:
                    static[layout[other]] += weight
            choices = [(costs[i], static[i], len(members[i]) if i < len(widths) else 0,
                        max(0, required[key] - width), i)
                       for i, width in enumerate([*widths, 0]) if required[key] <= width + free]
            if not choices:
                return
            dest = min(choices)[-1]
            if dest == len(widths):
                widths.append(0)
                members.append(set())
            members[dest].add(key)
            widths[dest] = max(widths[dest], required[key])
            layout[key] = dest
        if layout == previous:
            break
        occupied = [i for i, width in enumerate(widths) if width]
        index = {bank: i for i, bank in enumerate(occupied)}
        yield [widths[i] for i in occupied], {k: index[i] for k, i in layout.items()}


def build_overlays_command(args: argparse.Namespace) -> int:
    """Link bounded PPC overlay ELFs against the resident Wii ELF and package checked raw banks."""
    plan_path = args.plan.resolve()
    objects_dir = args.objects.resolve()
    resident_elf = args.resident_elf.resolve()
    output = args.output.resolve()
    linker = args.linker.resolve()
    objcopy = args.objcopy.resolve()
    if not plan_path.is_file() or not objects_dir.is_dir() or not resident_elf.is_file():
        raise DiscError("The overlay plan, object directory, or resident ELF is missing")
    if not linker.is_file() or not objcopy.is_file():
        raise DiscError("The requested PowerPC linker or objcopy executable is missing")
    if output in (plan_path, resident_elf) or output == objects_dir or objects_dir in output.parents:
        raise DiscError("Overlay package output must be separate from the plan and object directory")
    if args.slot_bytes <= 0 or args.slot_base < 0 or args.slot_base + args.slot_bytes > 0x100000000:
        raise DiscError("Invalid Wii overlay slot address or size")
    try:
        plan = json.loads(plan_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise DiscError(f"Cannot read overlay plan {plan_path}: {exc}") from exc
    chunks = plan.get("chunks")
    if not isinstance(chunks, list) or not chunks:
        raise DiscError("Overlay plan contains no chunks")
    units_by_chunk: dict[tuple[str, int], list[dict[str, object]]] = {}
    for chunk in chunks:
        if not isinstance(chunk, dict) or not isinstance(chunk.get("module"), str) or not isinstance(chunk.get("index"), int):
            raise DiscError("Overlay plan contains a malformed chunk record")
        key = (chunk["module"], chunk["index"])
        if key in units_by_chunk:
            raise DiscError(f"Overlay plan duplicates chunk {key}")
        units = chunk.get("units")
        if not isinstance(units, list) or not units:
            raise DiscError(f"Overlay plan chunk {key} has no units")
        units_by_chunk[key] = units

    linked_sizes = {}
    observed, evictions = overlay_observations(units_by_chunk, args.profile, linked_sizes)
    edges = plan.get("cross_chunk_call_edges", {})
    # Smaller blocks make a single worst-case size especially wasteful.
    # For a fresh split plan use static calls until a matching run is available.
    static_only = not evictions and plan.get("units_per_chunk") is not None
    costs = overlay_graph(units_by_chunk, edges) if static_only else evictions
    widths, banks = overlay_bank_layout(units_by_chunk, edges, args.slot_bytes,
                                        plan.get("slot_bytes", args.slot_bytes), observed, costs, linked_sizes)
    offsets = []
    cursor = 0
    for width in widths:
        if cursor % 32 or width <= 0 or cursor + width > args.slot_bytes:
            raise DiscError("Invalid overlay bank extent")
        offsets.append(cursor)
        cursor += width
    _, resident_symbols, _ = _read_ppc_elf(resident_elf)
    if output.exists() and not output.is_dir():
        raise DiscError(f"Overlay output exists and is not a directory: {output}")
    output.mkdir(parents=True, exist_ok=True)
    overlay_dir = output / "overlays"
    overlay_dir.mkdir(exist_ok=True)
    chunk_records: list[bytes] = []
    unit_records: list[bytes] = []
    chunk_report: list[dict[str, object]] = []
    used_unit_ids: set[tuple[str, int]] = set()
    if not 1 <= args.jobs <= 32:
        raise DiscError("Overlay link jobs must be between 1 and 32")
    for (module, _), units in units_by_chunk.items():
        for unit in units:
            if not isinstance(unit, dict) or type(unit.get("id")) is not int:
                raise DiscError(f"Malformed unit in overlay module {module}")
            identity = (module, unit["id"])
            if identity in used_unit_ids:
                raise DiscError(f"Overlay plan assigns unit {identity} more than once")
            used_unit_ids.add(identity)

    with tempfile.TemporaryDirectory(prefix=".ps2wii-overlay-link-", dir=output) as temp_name:
        def link_chunk(item):
            ordinal, (module, chunk_index) = item
            temp = Path(temp_name) / str(ordinal)
            temp.mkdir()
            bank = banks[(module, chunk_index)]
            bank_bytes = widths[bank]
            offset = offsets[bank]
            address_base = args.slot_base + offset
            units = units_by_chunk[(module, chunk_index)]
            source_objects: list[tuple[dict[str, object], Path, str]] = []
            for unit in units:
                unit_id = unit.get("id")
                relative = unit.get("object")
                if not isinstance(unit_id, int) or not isinstance(relative, str):
                    raise DiscError(f"Malformed unit in overlay chunk {module}[{chunk_index}]")
                obj = (objects_dir / Path(relative)).resolve()
                if objects_dir not in obj.parents or not obj.is_file():
                    raise DiscError(f"Overlay unit object is missing or outside its directory: {relative}")
                symbol = _generated_function_symbol(module, unit_id)
                source_objects.append((unit, obj, symbol))
            safe_module = re.sub(r"[^A-Za-z0-9_]", "_", module)
            private_symbols = {
                original: f"_ps2wii_body_{safe_module}_{chunk_index}_{int(unit['id']):04X}"
                for unit, _obj, original in source_objects
            }
            object_paths: list[Path] = []
            expected_symbols: list[tuple[dict[str, object], str]] = []
            for object_number, (unit, obj, original) in enumerate(source_objects):
                rewritten = temp / f"{object_number:03d}.o"
                object_paths.append(rewritten)
                expected_symbols.append((unit, private_symbols[original]))
                isolated = rename_symbols(obj.read_bytes(), private_symbols)
                if isolated is not None:
                    rewritten.write_bytes(isolated)
                    continue
                rewrite_command = [str(objcopy)]
                for old_symbol, new_symbol in private_symbols.items():
                    rewrite_command.extend(["--redefine-sym", f"{old_symbol}={new_symbol}"])
                rewrite_command.extend([str(obj), str(rewritten)])
                rewritten_result = subprocess.run(rewrite_command, check=False, capture_output=True,
                                                  text=True, errors="replace")
                if rewritten_result.returncode != 0 or not rewritten.is_file():
                    detail = (rewritten_result.stderr or rewritten_result.stdout).strip()
                    raise DiscError(f"Could not isolate body symbols for {module}[{chunk_index}]: {detail[-3000:]}")
            elf_path = temp / "linked.elf"
            bin_path = temp / "linked.bin"
            command = [str(linker), "-m", "elf32ppc", "--relax", f"-Ttext=0x{address_base:08x}",
                       f"-e", f"0x{address_base:08x}",
                       f"--just-symbols={resident_elf}", "-o", str(elf_path), *(str(path) for path in object_paths)]
            linked = subprocess.run(command, check=False, capture_output=True, text=True, errors="replace")
            if linked.returncode != 0:
                detail = (linked.stderr or linked.stdout).strip()
                raise DiscError(f"PowerPC overlay link failed for {module}[{chunk_index}]: {detail[-5000:]}")
            elf_data = elf_path.read_bytes()
            sections, symbols, _ = _read_ppc_elf(elf_path, data=elf_data)
            alloc_sections = sections
            if any(int(item["address"]) < address_base for item in alloc_sections):
                raise DiscError(f"Overlay {module}[{chunk_index}] contains an allocatable section below its code slot")
            if not alloc_sections or min(int(item["address"]) for item in alloc_sections) != address_base:
                raise DiscError(f"Overlay {module}[{chunk_index}] does not start at its configured code slot")
            overlay_end = max(int(item["address"]) + int(item["size"]) for item in alloc_sections)
            memory_bytes = overlay_end - address_base
            if memory_bytes <= 0 or memory_bytes > bank_bytes:
                raise DiscError(f"Overlay {module}[{chunk_index}] exceeds its bank: {memory_bytes} > {bank_bytes}")
            for name, (value, _size, _section) in symbols.items():
                if value == 0 and name and name[0] == "_":
                    # Undefined mangled symbols remain zero in the linked ELF.
                    raise DiscError(f"Overlay {module}[{chunk_index}] has an unresolved symbol: {name}")
            payload = binary_payload(elf_data, sections, address_base, memory_bytes)
            if payload is None:
                copied = subprocess.run([str(objcopy), "-O", "binary", str(elf_path), str(bin_path)],
                                         check=False, capture_output=True, text=True, errors="replace")
                if copied.returncode != 0 or not bin_path.is_file():
                    detail = (copied.stderr or copied.stdout).strip()
                    raise DiscError(f"Could not extract raw overlay {module}[{chunk_index}]: {detail[-3000:]}")
                payload = bin_path.read_bytes()
            else:
                bin_path.write_bytes(payload)
            if not payload or len(payload) > memory_bytes:
                raise DiscError(f"Raw overlay size is inconsistent for {module}[{chunk_index}]")
            safe_filename_module = re.sub(r"[^A-Za-z0-9_.-]", "_", module)
            base_name = f"{chunk_index:04d}_{safe_filename_module}_{zlib.crc32(payload):08x}.bin"
            relative_name = f"overlays/{base_name}"
            crc = zlib.crc32(payload) & 0xFFFFFFFF
            record = struct.pack(">64sIIII96sI", _fixed_record(module, 64, "module name"), chunk_index,
                                 len(payload), memory_bytes, crc, _fixed_record(relative_name, 96, "overlay filename"), offset)
            rows = []
            for unit, symbol in expected_symbols:
                if symbol not in symbols:
                    raise DiscError(f"Overlay ELF lacks translated unit symbol {symbol}")
                address, _symbol_size, section_index = symbols[symbol]
                if address < address_base or address >= address_base + len(payload) or (address & 3):
                    raise DiscError(f"Translated unit symbol is outside raw executable bytes: {symbol}")
                matching = next((item for item in sections if int(item["index"]) == section_index), None)
                if not matching or not (int(matching["flags"]) & 4):
                    raise DiscError(f"Translated unit symbol is not in executable PPC code: {symbol}")
                rows.append(struct.pack(">64sIII", _fixed_record(module, 64, "module name"),
                                        int(unit["id"]), chunk_index, address - address_base))
            return record, rows, bin_path, {
                "module": module, "chunk": chunk_index, "unit_count": len(units),
                "bank_offset": offset, "link_address": f"0x{address_base:08x}",
                "file_bytes": len(payload), "memory_bytes": memory_bytes, "crc32": f"{crc:08x}",
                "package_file": relative_name,
            }

        # Preserve stable index order irrespective of linker completion order.
        with ThreadPoolExecutor(max_workers=args.jobs) as workers:
            for record, rows, binary, info in workers.map(link_chunk, enumerate(sorted(units_by_chunk))):
                target = output / info["package_file"]
                if target.exists():
                    if target.read_bytes() != binary.read_bytes():
                        raise DiscError(f"Existing overlay does not match linked bytes: {target}")
                else:
                    os.replace(binary, target)
                chunk_records.append(record)
                unit_records.extend(rows)
                chunk_report.append(info)

    unit_records.sort(key=lambda record: (record[:64], struct.unpack_from(">I", record, 64)[0]))
    header = struct.pack(">4sIIIII", b"P2WI", 2, args.slot_base, args.slot_bytes,
                         len(chunk_records), len(unit_records))
    index_tmp = output / "overlays.idx.tmp"
    index_tmp.write_bytes(header + b"".join(chunk_records) + b"".join(unit_records))
    os.replace(index_tmp, output / "overlays.idx")
    report = {
        "format_version": 2,
        "bank_bytes": widths[0] if len(set(widths)) == 1 else None,
        "bank_sizes": widths,
        "placement_basis": "static_calls" if static_only or not observed else "observed_accesses",
        "bank_count": len(set(banks.values())),
        "profiled_chunks": len(observed),
        "profiled_memory_sizes": len(linked_sizes),
        "profiled_conflict_weight": sum(sum(peers.values()) for peers in evictions.values()) // 2,
        "remaining_conflict_weight": sum(count for key, peers in evictions.items()
                                            for peer, count in peers.items() if banks[key] == banks[peer]) // 2,
        "status": "native_ppc_overlays_linked_not_a_bootable_game",
        "resident_elf": str(resident_elf),
        "linker": str(linker),
        "objcopy": str(objcopy),
        "slot_base": f"0x{args.slot_base:08x}",
        "slot_bytes": args.slot_bytes,
        "chunks": chunk_report,
        "unit_count": len(unit_records),
        "unverified": [
            "resident ELF is not verified as a strict native game build",
            "this build step cannot verify SD/USB loading, nested returns or gameplay",
            "placement scores cannot establish runtime performance",
            "test required IOP and VU translations, graphics and OS services on the Wii target",
        ],
    }
    _write_json(output / "build-report.json", report)
    print(msg("Linked {blocks} native PPC code overlays ({units} unit entries).",
              blocks=len(chunk_records), units=len(unit_records)))
    print(msg("Wrote {index}; status: {status}.", index=output / 'overlays.idx', status=report['status']))
    return 0


def build_diagnostic_command(args: argparse.Namespace) -> int:
    from tools.build_native import build
    try:
        output = build(args)
    except ValueError as exc:
        raise DiscError(str(exc)) from exc
    print(msg("Wii diagnostic built at {output}. Gameplay is unverified.", output=output))
    return 0


def make_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="ps2wii",
        description=msg("Inspect an owned PS2 ISO and prepare a Wii recompilation workspace."),
    )
    subparsers = parser.add_subparsers(dest="command", required=True)

    diagnostic = subparsers.add_parser("build-diagnostic", help=msg("build a strict native Wii diagnostic from an ISO"))
    diagnostic.add_argument("iso", type=Path, help=msg("path to a raw ISO-9660 image"))
    diagnostic.add_argument("--output", "-o", type=Path, required=True, help=msg("new private directory outside Git"))
    diagnostic.add_argument("--recompiler", type=Path, required=True, help=msg("path to the built eerecomp executable"))
    diagnostic.add_argument("--runtime-bin", type=Path, help=msg("directory containing eerecomp's runtime DLL dependencies"))
    diagnostic.add_argument("--devkitpro", type=Path, default=Path(os.getenv("DEVKITPRO") or ("C:/devkitPro" if os.name == "nt" else "/opt/devkitpro")),
                            help=msg("devkitPro root with devkitPPC and MSYS2"))
    diagnostic.add_argument("--jobs", type=int, default=4, help=msg("parallel compiler jobs (1 to 32)"))
    diagnostic.add_argument("--slot-bytes", type=int, default=2 << 20, help=msg("planning size for each code block"))
    diagnostic.add_argument("--units-per-chunk", type=int, help=msg("limit the number of compiled units per block"))
    diagnostic.add_argument("--ee-unit-kib", type=int, choices=(4, 8, 16), default=16,
                            help=msg("PS2 code per translated unit in KiB (default 16)"))
    diagnostic.set_defaults(func=build_diagnostic_command)

    inspect = subparsers.add_parser("inspect", help=msg("validate the PS2 boot ELF and report Wii readiness"))
    inspect.add_argument("iso", type=Path, help=msg("path to a raw ISO-9660 image"))
    inspect.set_defaults(func=inspect_command)

    extract = subparsers.add_parser(
        "extract-candidates",
        help=msg("extract ELF/XFF/IRX candidates from any supported PS2 ISO without linking them"),
    )
    extract.add_argument("iso", type=Path, help=msg("path to a raw ISO-9660 image"))
    extract.add_argument("--output", "-o", type=Path, required=True, help=msg("new output directory (must not exist)"))
    extract.set_defaults(func=extract_candidates_command)

    scaffold = subparsers.add_parser("scaffold", help=msg("extract the boot ELF and create a Wii port workspace"))
    scaffold.add_argument("iso", type=Path, help=msg("path to a raw ISO-9660 image"))
    scaffold.add_argument("--output", "-o", type=Path, required=True, help=msg("new output directory (must not exist)"))
    scaffold.add_argument("--title", help=msg("human-readable title for the workspace"))
    scaffold.set_defaults(func=scaffold_command)

    translate = subparsers.add_parser(
        "translate-elf",
        help=msg("generate intermediate C++ from one PS2 ELF using PS2Recomp (not a Wii conversion)"),
    )
    translate.add_argument("elf", type=Path, help=msg("PS2 ELF file to analyze and recompile"))
    translate.add_argument("--analyzer", type=Path, required=True, help=msg("path to the built ps2_analyzer executable"))
    translate.add_argument("--recompiler", type=Path, required=True, help=msg("path to the built ps2_recomp executable"))
    translate.add_argument("--output", "-o", type=Path, required=True, help=msg("new output directory (must not exist)"))
    translate.set_defaults(func=translate_elf_command)

    translate_game = subparsers.add_parser(
        "translate-game",
        help=msg("translate a PS2 ELF and extracted runtime modules with eerecomp (intermediate C++ only)"),
    )
    translate_game.add_argument("elf", type=Path, help=msg("PS2 boot ELF file"))
    translate_game.add_argument("--recompiler", type=Path, required=True, help=msg("path to the built eerecomp executable"))
    translate_game.add_argument("--runtime-bin", type=Path, help=msg("directory containing eerecomp's runtime DLL dependencies"))
    translate_game.add_argument("--modules", type=Path, help=msg("directory of extracted runtime module candidates"))
    translate_game.add_argument("--ee-unit-kib", type=int, choices=(4, 8, 16), default=16,
                                help=msg("PS2 code per translated unit in KiB (default 16)"))
    translate_game.add_argument("--output", "-o", type=Path, required=True, help=msg("new output directory (must not exist)"))
    translate_game.set_defaults(func=translate_game_command)

    compile_ppc = subparsers.add_parser(
        "compile-ppc",
        help=msg("compile eerecomp or strict ioprecomp C++ units into Wii PowerPC objects (does not link a game)"),
    )
    compile_ppc.add_argument("input", type=Path, help=msg("eerecomp or strict ioprecomp generated C++ directory"))
    compile_ppc.add_argument("--runtime-include", type=Path, required=True, help=msg("PS2 native runtime include root"))
    compile_ppc.add_argument("--runtime-source", type=Path, help=msg("PS2 runtime source root (required for ioprecomp output when not adjacent to --runtime-include)"))
    compile_ppc.add_argument("--compiler", type=Path, required=True, help=msg("devkitPPC powerpc-eabi-g++ executable or PATH name"))
    compile_ppc.add_argument("--output", "-o", type=Path, required=True, help=msg("new object directory, or prior directory with --resume"))
    compile_ppc.add_argument("--jobs", type=int, default=4, help=msg("parallel compiler processes (1-32; default 4)"))
    compile_ppc.add_argument("--optimization", choices=("O0", "O1", "O2", "Os"), default="O0")
    compile_ppc.add_argument("--boot-diagnostics", action="store_true", help=msg("enable one-time translated-unit entry markers"))
    compile_ppc.add_argument("--resume", action="store_true", help=msg("resume a prior build with identical sources and flags"))
    compile_ppc.set_defaults(func=compile_ppc_command)

    overlay_plan = subparsers.add_parser(
        "plan-overlays",
        help=msg("partition compiled eerecomp units into bounded Wii code chunks (planning only)"),
    )
    overlay_plan.add_argument("generated", type=Path, help=msg("eerecomp generated directory containing units.hpp/table.cpp"))
    overlay_plan.add_argument("objects", type=Path, help=msg("matching Wii PowerPC object directory"))
    overlay_plan.add_argument("--slot-bytes", type=int, default=16 * 1024 * 1024, help=msg("maximum estimated bytes in one code chunk (default 16 MiB)"))
    overlay_plan.add_argument("--units-per-chunk", type=int, help=msg("limit the number of compiled units per block"))
    overlay_plan.add_argument("--group-profile", type=Path, action="append", default=[],
                              help=msg("group hot units using a matching single-unit probe report"))
    overlay_plan.add_argument("--min-reuses", type=int, default=10000,
                              help=msg("minimum measured pair weight for grouping (default 10000)"))
    overlay_plan.add_argument("--output", "-o", type=Path, required=True, help=msg("new output directory for the plan and trampoline source"))
    overlay_plan.set_defaults(func=plan_overlays_command)

    overlay_build = subparsers.add_parser(
        "build-overlays",
        help=msg("link planned Wii PowerPC overlays against a resident Wii ELF and write the package index"),
    )
    overlay_build.add_argument("plan", type=Path, help=msg("overlay-plan.json emitted by plan-overlays"))
    overlay_build.add_argument("objects", type=Path, help=msg("matching Wii PowerPC object directory"))
    overlay_build.add_argument("--resident-elf", type=Path, required=True, help=msg("linked resident strict-AOT Wii ELF containing trampolines"))
    overlay_build.add_argument("--linker", type=Path, required=True, help=msg("devkitPPC powerpc-eabi-ld executable"))
    overlay_build.add_argument("--objcopy", type=Path, required=True, help=msg("devkitPPC powerpc-eabi-objcopy executable"))
    overlay_build.add_argument("--slot-base", type=lambda value: int(value, 0), default=0x922E0000, help=msg("reserved Wii MEM2 code-bank address"))
    overlay_build.add_argument("--slot-bytes", type=int, default=17 * 1024 * 1024, help=msg("reserved overlay bank size"))
    overlay_build.add_argument("--profile", type=Path, action="append", default=[], help=msg("use a matching probe observations.json to guide bank placement"))
    overlay_build.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1), help=msg("parallel overlay link jobs (1 to 32)"))
    overlay_build.add_argument("--output", "-o", type=Path, required=True, help=msg("package directory; existing matching hash-named binaries are reused"))
    overlay_build.set_defaults(func=build_overlays_command)

    overlay_imports = subparsers.add_parser(
        "overlay-imports",
        help=msg("write resident-link keep roots for runtime symbols referenced by Wii overlay objects"),
    )
    overlay_imports.add_argument("objects", type=Path, help=msg("full generated Wii PowerPC object directory"))
    overlay_imports.add_argument("--output", "-o", type=Path, required=True, help=msg("GCC response file for the resident link"))
    overlay_imports.set_defaults(func=overlay_imports_command)
    return parser


def main(argv: list[str] | None = None) -> int:
    try:
        configure(os.environ.get("PS2WII_CATALOG"))
    except (OSError, ValueError) as exc:
        print(f"ps2wii: invalid UI catalog: {exc}", file=sys.stderr)
        return 2
    parser = make_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except (DiscError, OSError) as exc:
        print(msg("ps2wii: error: {detail}", detail=exc), file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
