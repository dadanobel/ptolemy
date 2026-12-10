# SPDX-License-Identifier: GPL-2.0-or-later
"""Independent RGB565 sampling and triangle coverage for the fixed 640x480 Glide fixture."""

import gzip
import hashlib
from math import isqrt


def expected_frame(colors):
    rgba = [
        bytes((255 if c & 0xF800 else 0, 255 if c & 0x07E0 else 0, 255 if c & 31 else 0, 255)) for c in colors
    ]
    n = isqrt(len(rgba))
    result = bytearray(b"\x00\x00\x00\xff" * (640 * 480))
    # Pixel centres; the diagonal is the triangle's bottom/right edge and exclusive.
    for y in range(64, 320):
        for x in range(64, 383 - y):
            at = 4 * (y * 640 + x)
            s = (x - 64) * n // 256
            t = (y - 64) * n // 256
            result[at : at + 4] = rgba[n * t + s]
    return bytes(result)


def check_frame(path, tag, actual, colors):
    expected = expected_frame(colors)

    def ppm(filename, rgba):
        pixels = bytes(x for i, x in enumerate(rgba) if i % 4 != 3)
        filename.write_bytes(gzip.compress(b"P6\n640 480\n255\n" + pixels, mtime=0))

    ppm(path / (tag + "-actual.ppm.gz"), actual)
    different = sum(actual[p : p + 4] != expected[p : p + 4] for p in range(0, len(expected), 4))
    if different:
        ppm(path / (tag + "-expected.ppm.gz"), expected)
        p = next(p for p in range(0, len(expected), 4) if actual[p : p + 4] != expected[p : p + 4])
        first = f"{p // 4 % 640},{p // 4 // 640}: {actual[p : p + 4].hex()} vs {expected[p : p + 4].hex()}"
    else:
        first = "-"
    row = (
        tag,
        640 * 480,
        different,
        hashlib.sha256(actual).hexdigest(),
        hashlib.sha256(expected).hexdigest(),
        first,
    )
    print("frame", *row)
    return row
