"""Extract simple devkitPPC code overlays without spawning a second objcopy."""

import struct


def binary_payload(data: bytes, sections: list, base: int, size: int) -> bytes | None:
    """Handle one read-only, identity-mapped load segment. Defer other layouts to objcopy.

    The caller has validated the section table and bounded size to the code slot.
    A load segment can include ELF headers before the first code byte. Only
    allocatable sections belong in the result, with gaps zero-filled.
    """
    if (len(data) < 52 or data[:7] != b"\x7fELF\x01\x02\x01" or
            struct.unpack_from(">HHI", data, 16) != (2, 20, 1)):
        return None
    phoff = struct.unpack_from(">I", data, 28)[0]
    if (struct.unpack_from(">HH", data, 42) != (32, 1) or
            phoff < 52 or phoff + 32 > len(data)):
        return None
    kind, offset, address, load, filesz, memsz, flags, _ = struct.unpack_from(">8I", data, phoff)
    if (kind != 1 or flags != 5 or load != address or filesz != memsz or
            offset + filesz > len(data) or address > base or size <= 0 or
            base + size > min(address + filesz, 1 << 32)):
        return None
    cursor = 0
    result = bytearray()
    for s in sorted(sections, key=lambda item: item["address"]):
        start = s["address"] - base
        end = start + s["size"]
        if (s["type"] != 1 or s["flags"] not in (2, 6) or start < cursor or
                s["size"] <= 0 or end > size or (not cursor and start != 0) or
                s["offset"] != offset + s["address"] - address):
            return None
        result.extend(bytes(start - cursor))
        result.extend(data[s["offset"]:s["offset"] + s["size"]])
        cursor = end
    return bytes(result) if cursor == size else None
