#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Extract the OS 9 driver from the owner's Voodoo 5 Macintosh CD."""

import argparse
import hashlib
import json
import struct
import tempfile
from pathlib import Path

CD = "4e8cd7f5a9752367c53807973853fe5cb53d068838e03b497cdd2d95626339e9"
MACTOOLS = "832c28a7faef35c7e2eb65e5cf1d29d01bfec7447faa64dbfe66cf24765b0029"
ROM = "f838550f9ee59885d5d3cbabcd0f554688cbd2f1d7ab10f30be1f1403a489c0d"
PEF = "e995ce98f90a6a089a38fd3a93895493ae1995d53fae2c4df949dc7bfe1e977b"
PEF_WITH_NAME = "8ce8d8ba103468ad8551acf2660cda4c4250d809ce3cfd0bc7faaa1b77f99704"
FILES = ("3Dfx Rave", "3dfx GlideLib2.x", "3dfx GlideLib3.x",
         "3dfx Graphics Accelerator", "3dfx MacTools", "3dfx OpenGL Renderer")


# Mac OS 9.2.2's OpenGL (Apple 1.2.4) added the texture's maximum anisotropy after the border colour in the texture
# state it hands its renderers, so the texture's name moved from +0x20 to +0x24. 3dfx's renderer (1.0b11, its last)
# reads the name there in glrGetTexture, gldDeleteTexture, gldModifyTexture and twice in gldCreateTexture: with 1.2.4
# every texture was filed under 0x3F800000 (the anisotropy's default, 1.0) and every bind missed. These five loads
# (lwz rX, 0x20(rY); offsets in the data fork) read +0x24 in the product.
RENDERER_NAME_LOADS = (0x77DC, 0x1A3CC, 0x1A560, 0x1A8DC, 0x1A920)


def renderer_for_os922(data):
    out = bytearray(data)
    for at in RENDERER_NAME_LOADS:
        check(out[at] == 0x80 and out[at + 2:at + 4] == b"\0\x20", "unexpected 3dfx OpenGL Renderer")
        out[at + 3] = 0x24
    return bytes(out)


def check(ok, message):
    if not ok:
        raise ValueError(message)


def verified(data, digest, description):
    check(hashlib.sha256(data).hexdigest() == digest, description + ": SHA-256 mismatch")
    return data


def u16(data, pos):
    return struct.unpack_from(">H", data, pos)[0]


def u32(data, pos):
    return struct.unpack_from(">I", data, pos)[0]


def span(data, pos, length):
    check(0 <= pos <= pos + length <= len(data), "record outside container")
    return data[pos:pos + length]


def catalog_leaves(tree):
    size, node = u16(tree, 32), u32(tree, 24)
    visited = set()
    while node:
        check(node not in visited, "catalog leaf cycle")
        visited.add(node)
        leaf = span(tree, node * size, size)
        count = u16(leaf, 10)
        check(leaf[8] == 255 and 2 * (count + 1) <= size - 14, "invalid catalog leaf")
        offsets = [u16(leaf, size - 2 * (i + 1)) for i in range(count + 1)]
        for left, right in zip(offsets, offsets[1:]):
            check(14 <= left < right <= size - 2 * len(offsets), "invalid catalog record")
            yield leaf[left:right]
        node = u32(leaf, 0)


def read_parts(image):
    # Classic HFS inside an Apple Partition Map. The approved CD has inline extents.
    count = u32(image, 516)
    for i in range(1, count + 1):
        entry = span(image, i * 512, 512)
        check(entry[:2] == b"PM", "invalid partition map")
        if entry[48:80].rstrip(b"\0") == b"Apple_HFS":
            volume = span(image, u32(entry, 8) * 512, u32(entry, 12) * 512)
            break
    else:
        raise ValueError("HFS partition missing")
    mdb = span(volume, 1024, 512)
    check(mdb[:2] == b"BD", "expected HFS Standard")
    block = u32(mdb, 20)
    start = 512 * u16(mdb, 28)

    def fork(record, offset, length):
        buf = bytearray()
        for j in range(3):
            first, n = struct.unpack_from(">HH", record, offset + 4 * j)
            buf.extend(span(volume, start + first * block, min(length - len(buf), n * block)))
            if len(buf) == length:
                return bytes(buf)
        raise ValueError("overflow extents in approved media")

    entries = {}
    for rec in catalog_leaves(fork(mdb, 150, u32(mdb, 146))):
        parent = u32(rec, 2)
        name = span(rec, 7, rec[6]).decode("mac_roman")
        record = rec[(rec[0] + 2) & ~1:]
        if record[0] in (1, 2):
            entries[parent, name] = record
    folder = 2
    for name in ("US", "MacVoodoo", "parts"):
        record = entries[folder, name]
        check(record[0] == 1, "expected directory " + name)
        folder = u32(record, 6)
    check({name for (parent, name) in entries if parent == folder} == set(FILES),
          "unexpected driver package contents")
    files = {}
    for name in FILES:
        record = entries[folder, name]
        check(record[0] == 2, "expected file " + name)
        files[name + ".data"] = fork(record, 74, u32(record, 26))
        files[name + ".rsrc"] = fork(record, 86, u32(record, 36))
        info = {"name": name, "type": record[4:8].decode("mac_roman"),
                "creator": record[8:12].decode("mac_roman"), "flags": u16(record, 12),
                "finder_info_hex": (record[4:20] + record[56:72]).hex()}
        files[name + ".info"] = (json.dumps(info, sort_keys=True) + "\n").encode()
    return files


def rom_resource(fork):
    data_pos, map_pos, data_len, map_len = struct.unpack_from(">4I", fork)
    data = span(fork, data_pos, data_len)
    rmap = span(fork, map_pos, map_len)
    types = u16(rmap, 24)
    for i in range(u16(rmap, types) + 1):
        entry = types + 2 + 8 * i
        if rmap[entry:entry + 4] != b"RomU":
            continue
        refs = types + u16(rmap, entry + 6)
        for j in range(u16(rmap, entry + 4) + 1):
            ref = refs + j * 12
            if u16(rmap, ref) == 1:
                at = u32(rmap, ref + 4) & 0xffffff
                return span(data, at + 4, u32(data, at))
    raise ValueError("RomU resource 1 missing")


def ndrv(rom):
    # Only walk the literal chain that constructs this ROM's driver property.
    marker = b"Joy!peffpwpc"
    at = rom.index(marker) - 2
    check(rom.count(marker) == 1, "ambiguous PEF")
    value = bytearray()
    name = b"driver,AAPL,MacOS,PowerPC"
    while True:
        check(rom[at] == 0x12, "expected b(string)")
        literal = span(rom, at + 2, rom[at + 1])
        at += 2 + len(literal)
        if literal == name:
            check(rom[at:at + 2] == b"\x01\x10", "expected property")
            break
        value.extend(literal)
        check(rom[at:at + 2] == b"\x01\x15", "expected encode-bytes")
        at += 2
        if rom[at:at + 2] == b"\x01\x12":
            at += 2  # encode+
    # The earlier identification hash concatenated the property name, too.
    verified(value + name, PEF_WITH_NAME, "PEF and FCode property name")
    end = max(u32(value, p + 16) + u32(value, p + 20)
              for p in range(40, 40 + 28 * u16(value, 32), 28))
    check(end == len(value), "PEF section end differs from property size")
    return verified(bytes(value), PEF, "NDRV")


def extract(source, output):
    files = read_parts(verified(source.read_bytes(), CD, "CD"))
    fork = verified(files["3dfx MacTools.rsrc"], MACTOOLS, "MacTools resource fork")
    rom = verified(rom_resource(fork), ROM, "RomU 1")
    files["Voodoo5.rom"] = rom
    files["Voodoo5.ndrv"] = ndrv(rom)
    if output.exists():
        check(output.is_dir() and {p.name for p in output.iterdir()} == set(files),
              "output exists with different contents")
        for name, content in files.items():
            check((output / name).read_bytes() == content, "different output: " + name)
        return
    with tempfile.TemporaryDirectory(dir=output.parent) as stage:
        complete = Path(stage) / "driver"
        complete.mkdir()
        for name, content in files.items():
            (complete / name).write_bytes(content)
        complete.rename(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cd", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        extract(args.cd, args.output)
    except (OSError, ValueError, KeyError, IndexError, struct.error) as error:
        parser.exit(1, str(error) + "\n")
