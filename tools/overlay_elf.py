"""Fast paths for simple devkitPPC objects and linked code overlays."""

import struct


def rename_symbols(data: bytes, renames: dict[str, str]) -> bytearray | None:
    """Isolate generated body symbols in a conventional devkitPPC object.

    Keep all symbol indices and relocation targets intact. Append a private
    copy of the symbol strings so suffixes shared with other names remain
    valid. Delegate other formats and ambiguous names to objcopy.
    """
    if (len(data) < 52 or data[:7] != b"\x7fELF\x01\x02\x01" or
            struct.unpack_from(">HHIII", data, 16) != (1, 20, 1, 0, 0)):
        return None
    shoff, flags, ehsize, phsize, phnum, shsize, count, names = struct.unpack_from(">II6H", data, 32)
    if (flags or (ehsize, phsize, phnum, shsize) != (52, 0, 0, 40) or
            not 4 <= count < 0xff00 or names != count - 1 or shoff < 52 or
            shoff + 40 * count != len(data) or not renames):
        return None
    sections = list(struct.iter_unpack(">10I", memoryview(data)[shoff:]))
    symbols, strings, section_names = sections[-3:]
    if (symbols[1:4] != (2, 0, 0) or symbols[6] != count - 2 or symbols[9] != 16 or
            not symbols[5] or symbols[5] % 16 or strings[1:4] != (3, 0, 0) or
            section_names[1] != 3 or sections[0] != (0,) * 10):
        return None
    start, end = symbols[4], symbols[4] + symbols[5]
    for i, (_, kind, attr, _, offset, size, *_) in enumerate(sections[1:], 1):
        if (kind not in (1, 2, 3, 4, 8, 17, 0x6ffffff5) or attr & 0x800 or
                (kind == 2 and i != count - 3)):
            return None
        if kind != 8 and size:
            if (offset < 52 or offset + size > shoff or
                    (i != count - 3 and offset < end and start < offset + size)):
                return None
    table = data[strings[4]:strings[4] + strings[5]]
    if not table.startswith(b"\0") or not table.endswith(b"\0"):
        return None
    mapping = {old.encode(): new.encode() for old, new in renames.items()}
    targets = set(mapping.values())
    if (len(targets) != len(mapping) or
            any(not name or b"\0" in name for name in mapping.keys() | targets)):
        return None
    added = bytearray()
    updates = []
    seen = set()
    limit = max(map(len, mapping.keys() | targets)) + 1
    for pos in range(start, end, 16):
        name = struct.unpack_from(">I", data, pos)[0]
        if name >= len(table):
            return None
        if not name:
            continue
        stop = table.find(b"\0", name, name + limit)
        if stop < 0:
            continue
        old = table[name:stop]
        if old in targets:
            return None
        if old in mapping:
            if old in seen or data[pos + 12] >> 4 not in (1, 2):
                return None
            seen.add(old)
            updates.append((pos, len(table) + len(added)))
            added.extend(mapping[old] + b"\0")
    if not updates or len(data) + len(table) + len(added) >= 1 << 32:
        return None
    result = bytearray(data)
    result.extend(table)
    result.extend(added)
    struct.pack_into(">II", result, shoff + 40 * (count - 2) + 16, len(data), len(table) + len(added))
    for pos, new_name in updates:
        struct.pack_into(">I", result, pos, new_name)
    return result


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
