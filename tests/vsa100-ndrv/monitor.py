# SPDX-License-Identifier: GPL-2.0-or-later
"""Deterministic VGA monitor, EDID 1.3 with established and detailed timings."""


def edid():
    e = bytearray(128)
    e[:8] = bytes.fromhex("00 ff ff ff ff ff ff 00")
    e[8:10] = (16 << 10 | 20 << 5 | 12).to_bytes(2, "big")  # PTL
    e[16:25] = bytes((1, 30, 1, 3, 8, 32, 24, 120, 0x08))
    e[35:38] = bytes((0x21, 0x08, 0))  # 640x480, 800x600, 1024x768 at 60 Hz.
    e[38:54] = bytes((1, 1)) * 8
    # 65 MHz, 1024 active + 320 blank, 768 + 38. Separate negative H/V sync.
    e[54:72] = bytes.fromhex("64 19 00 40 41 00 26 30 18 88 36 00 40 f0 10 00 00 18")
    e[72:90] = b"\0\0\0\xfc\0" + b"Ptolemy CRT\n "
    e[90:108] = b"\0\0\0\xfd\0" + bytes((50, 75, 30, 65, 8, 0, 10, 32, 32, 32, 32, 32, 32))
    e[108:126] = b"\0\0\0\x10\0" + bytes(13)
    e[127] = -sum(e) & 255
    return bytes(e)
