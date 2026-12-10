#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Adds a custom Finder icon to the Tools Classic extension's resource fork.

    add-icon.py TOOLS.rsrc ICONS.rsrc OUT.rsrc

Copies every resource with ID -16455 (the Finder's custom-icon family: ICN#, icl4, icl8, ics#, ics4, ics8, icns) from
ICONS.rsrc (assets/tools-classic-icon.rsrc, the owner's design kit) into TOOLS.rsrc. The Finder shows it when the
file's hasCustomIcon flag (0x0400) is set; the product sets it with the type and creator."""
import struct
import sys

CUSTOM = -16455


def read(path):
    """[(type, id, attributes, name or None, data)] of a resource fork stored as a data fork."""
    d = open(path, 'rb').read()
    data_at, map_at, _, map_len = struct.unpack('>4I', d[:16])
    m = d[map_at:map_at + map_len]
    types_at, names_at = struct.unpack('>HH', m[24:28])
    out = []
    for i in range(struct.unpack('>h', m[types_at:types_at + 2])[0] + 1):
        kind, count, refs = struct.unpack('>4shH', m[types_at + 2 + 8 * i:types_at + 10 + 8 * i])
        for j in range(count + 1):
            at = types_at + refs + 12 * j
            rid, name_at, word = struct.unpack('>hhI', m[at:at + 8])
            name = None if name_at == -1 else m[names_at + name_at + 1:names_at + name_at + 1 + m[names_at + name_at]]
            start = data_at + (word & 0xFFFFFF)
            size = struct.unpack('>I', d[start:start + 4])[0]
            out.append((kind, rid, word >> 24, name, d[start + 4:start + 4 + size]))
    return out


def write(resources):
    """A resource fork (as a data fork) holding these resources, grouped by type in their given order."""
    kinds = []
    for r in resources:
        if r[0] not in kinds:
            kinds.append(r[0])
    data, names, refs = b'', b'', b''
    entries = []
    for kind in kinds:
        group = [r for r in resources if r[0] == kind]
        entries.append((kind, len(group), len(refs)))
        for _, rid, attributes, name, body in group:
            name_at = -1
            if name is not None:
                name_at, names = len(names), names + bytes([len(name)]) + name
            refs += struct.pack('>hhII', rid, name_at, attributes << 24 | len(data), 0)
            data += struct.pack('>I', len(body)) + body
    types_len = 2 + 8 * len(kinds)
    types = struct.pack('>h', len(kinds) - 1) + b''.join(
        struct.pack('>4shH', kind, count - 1, types_len + at) for kind, count, at in entries)
    map_len = 28 + len(types) + len(refs) + len(names)
    header = struct.pack('>4I', 256, 256 + len(data), len(data), map_len)
    mp = header + bytes(4 + 2 + 2) + struct.pack('>HH', 28, 28 + len(types) + len(refs)) + types + refs + names
    return header + bytes(240) + data + mp


def main():
    tools, icons, out = sys.argv[1:4]
    have = read(tools)
    icon = [r for r in read(icons) if r[1] == CUSTOM]
    if not icon or any(r[1] == CUSTOM for r in have):
        sys.exit('add-icon.py: no -16455 icons in %s, or %s has some already' % (icons, tools))
    merged = have + icon
    blob = write(merged)
    if read_bytes(blob) != merged:
        sys.exit('add-icon.py: the written fork does not read back')
    open(out, 'wb').write(blob)
    print('%s: %d resources, %d bytes (%s)' % (out, len(merged), len(blob), ' '.join(sorted({r[0].decode('mac_roman') for r in icon}))))


def read_bytes(blob):
    import tempfile
    with tempfile.NamedTemporaryFile() as f:
        f.write(blob)
        f.flush()
        return read(f.name)


if __name__ == '__main__':
    main()
