# SPDX-License-Identifier: GPL-2.0-or-later
"""Decode the straight-line command stream between this fixture's two FIFO read pointers."""

import struct


def transfers(memory, start, end):
    if end < start:
        raise RuntimeError("unexpected wrap in fixture packet trace")
    stream = memory[start:end]
    words = struct.unpack("<" + "I" * (len(stream) // 4), stream)
    index = 0
    found = []
    while index < len(words):
        h = words[index]
        kind = h & 7
        if kind == 0 and h == 0:
            size = 1
        elif kind == 1:
            size = 1 + (h >> 16)
        elif kind == 2:
            size = 1 + (h >> 3).bit_count()
        elif kind == 3:
            params = h >> 10 & 255
            color = int(bool(params & 3)) if h >> 28 & 1 else 3 * (params & 1) + (params >> 1 & 1)
            attrs = (
                2
                + color
                + ((params >> 2) & 7).bit_count()
                + 2 * (params >> 5 & 1)
                + (params >> 6 & 1)
                + 2 * (params >> 7 & 1)
            )
            size = 1 + (h >> 6 & 15) * attrs + (h >> 29)
        elif kind == 4:
            size = 1 + (h >> 15 & 0x3FFF).bit_count() + (h >> 29)
        elif kind == 5:
            size = 2 + (h >> 3 & 0x7FFFF)
            if index + size > len(words):
                raise RuntimeError("partial packet 5")
            payload = words[index + 2 : index + size]
            address = words[index + 1]
            raw = memory[address : address + 4 * len(payload)] if h >> 30 == 0 else b""
            found.append(
                (
                    hex(start + 4 * index),
                    hex(h),
                    h >> 30,
                    hex(address),
                    " ".join(f"{w:08x}" for w in payload),
                    raw.hex(),
                )
            )
        else:
            raise RuntimeError(f"unexpected packet 0x{h:08x} at 0x{start + index * 4:x}")
        if index + size > len(words):
            raise RuntimeError("partial packet")
        index += size
    return found
