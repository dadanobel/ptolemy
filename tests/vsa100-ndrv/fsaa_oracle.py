# SPDX-License-Identifier: GPL-2.0-or-later
"""Two-sample coverage for the Macintosh Glide fixture, Napalm 8.30."""

from math import isqrt


def vertex_offsets(aa_ctrl):
    if not aa_ctrl & 1 << 28 or aa_ctrl & 1 << 30:
        raise ValueError("both AA samples must be enabled")

    def signed7(shift):
        field = (aa_ctrl >> shift) & 127
        return field - 128 if field & 64 else field

    return [(signed7(0), signed7(7)), (signed7(14), signed7(21))]


def textured_rgba(aa_ctrl, colors):
    n = isqrt(len(colors))
    if (
        n not in (2, 4)
        or n * n != len(colors)
        or any(
            (c & 0xF800) not in (0, 0xF800) or (c & 0x7E0) not in (0, 0x7E0) or (c & 31) not in (0, 31)
            for c in colors
        )
    ):
        raise ValueError("2x2 or 4x4 endpoint RGB565 texture required")
    rgb = [(255 if c & 0xF800 else 0, 255 if c & 0x07E0 else 0, 255 if c & 31 else 0) for c in colors]
    offsets = vertex_offsets(aa_ctrl)
    out = bytearray(bytes((0, 0, 0, 255)) * (640 * 480))
    for y in range(59, 325):
        for x in range(59, 325):
            acc = [0, 0, 0]
            for dx, dy in offsets:
                u = 16 * (x - 64) + 8 - dx
                v = 16 * (y - 64) + 8 - dy
                if u >= 0 and v >= 0 and u + v < 4096:
                    col = rgb[n * (v * n // 4096) + (u * n // 4096)]
                    for i in range(3):
                        acc[i] += col[i]
            start = 4 * (y * 640 + x)
            out[start : start + 3] = bytes(c // 2 for c in acc)
    return bytes(out)
