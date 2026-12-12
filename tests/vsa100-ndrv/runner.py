#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the CD's Mac Voodoo 5 display driver on the Ptolemy device."""

import argparse
import csv
import hashlib
import struct
from pathlib import Path
from ndrv import Driver, FB, P, TEMP, RET, be, words
from board import Board
from monitor import edid


def check(test, detail):
    if not test:
        raise RuntimeError(detail)


def save(path, columns, rows):
    with path.open("w", newline="") as f:
        table = csv.writer(f, delimiter="\t", lineterminator="\n")
        table.writerow(columns)
        table.writerows(rows)


def run(d, modes):
    def do(name, code, sel=0, record=b""):
        rc = d.command(name, code, sel, record)
        check(rc == 0, f"{name}: OSErr {rc}")

    do("Initialize", 7)
    do("Open", 0)
    check(d.card.display()[:6] == (640, 480, 2560, 0x1ED4000, 3, 1), "initial desktop")
    seen = {}
    prev = 0xFFFFFFFE
    for _ in range(512):
        do("NextResolution", 5, 17, be(prev))
        prev = d.get(P + 4)
        if prev == 0xFFFFFFFD:
            break
        check(prev not in seen, "resolution enumeration cycle")
        seen[prev] = (d.get(P + 8), d.get(P + 12), d.get(P + 16))
    else:
        raise RuntimeError("resolution enumeration did not end")
    check(seen, "empty mode list")
    # A PowerPC client stores and loads one pixel through the address returned to QuickDraw.
    # Each routine is st{b,h,w} r4,0(r3); l{bz,hz,wz} r3,0(r3); blr.
    probe = [
        word
        for store, load in [(0x98830000, 0x88630000), (0xB0830000, 0xA0630000), (0x90830000, 0x80630000)]
        for word in (store, load, 0x4E800020)
    ]
    d.uc.mem_write(RET + 0x100, words(*probe))
    for mode, (w, h, refresh) in seen.items():
        do("ModeTiming", 5, 13, be(mode))
        check(d.get(P + 8) == 0x6465636C, f"{mode}: expected declaration timing")
        timing = d.get(P + 12)
        for i, fmt in enumerate((0, 4, 3)):
            size = 1 << i
            depth = 128 + i
            do("VideoParameters", 5, 18, struct.pack(">IHI", mode, depth, TEMP))
            vp = struct.unpack(">IH4HHHIIIHHHHI", d.uc.mem_read(TEMP, 42))
            do("SwitchMode", 4, 10, struct.pack(">HIH", depth, mode, 0))
            do("CurrentMode", 5, 10)
            check(d.get(P, 2) == depth and d.get(P + 2) == mode, "reported current mode")
            base = d.get(P + 8)
            width, height, stride, start, actual_fmt, enabled = d.card.display()[:6]
            check(
                (width, height) == (w, h) == (vp[5], vp[4]) and vp[12] == 8 * size, f"geometry {mode}/{depth}"
            )
            check(
                stride == vp[1] and stride >= width * size and enabled and actual_fmt == fmt, "scanout layout"
            )
            check(base >= FB and start + stride * height <= len(d.card.ram), "framebuffer bounds")
            d.phase = "PPC-client-pixel"
            expected = 0x27B1D963 & ((1 << (8 * size)) - 1)
            d.uc.mem_write(RET + 0x80, words(RET + 0x100 + 12 * i, 0))
            got = d.call(RET + 0x80, base, expected) & 0xFFFFFFFF
            check(
                got == expected and d.card.ram[start : start + size] == expected.to_bytes(size, "little"),
                f"alias {mode}/{depth}",
            )
            modes.append(
                (mode, width, height, refresh, timing, 8 * size, stride, fmt, hex(base), hex(start), "pass")
            )
    mode = next(iter(seen))
    do("SwitchMode", 4, 10, struct.pack(">HIH", 128, mode, 0))
    gamma = struct.pack(">6H", 0, 0, 0, 1, 256, 8)
    d.uc.mem_write(TEMP, gamma + bytes(range(256)))
    do("SetIdentityGamma", 4, 4, be(TEMP))
    d.uc.mem_write(TEMP, struct.pack(">4H", 0, 0x1111, 0x2222, 0x3333))
    do("SetEntries", 4, 3, struct.pack(">IHH", TEMP, 7, 0))
    check(d.card.clut(d.card.state, 7) == 0x112233, "indexed palette")
    do("SwitchMode", 4, 10, struct.pack(">HIH", 130, mode, 0))
    descending = gamma + bytes(reversed(range(256)))
    d.uc.mem_write(TEMP, descending)
    do("SetGamma", 4, 4, be(TEMP))
    do("GetGamma", 5, 8)
    check(bytes(d.uc.mem_read(d.get(P), len(descending))) == descending, "gamma getter")
    check(all(d.card.clut(d.card.state, i) == ((255 - i) * 0x010101) for i in range(256)), "direct gamma ramp")
    do("SupportsCursor", 5, 22)
    check(d.get(P) == 1, "driver cursor support")
    do("SetCursor", 4, 22, be(TEMP))
    background = d.card.scanout()
    do("DrawCursor", 4, 23, struct.pack(">iiI", 12, 34, 1))
    do("GetCursor", 5, 23)
    check(struct.unpack(">iiII", d.uc.mem_read(P, 16)) == (12, 34, 1, 1), "cursor getter")
    display = d.card.display()
    check(display[7:10] == (12, 34, 1) and display[12:14] == (0x333333, 0xBBBBBB), "cursor position/colours")
    check(d.card.ram[display[6] : display[6] + 16] == bytes([0x33]) * 8 + bytes([0x55]) * 8, "cursor planes")
    at = (display[0] * 34 + 12) * 4
    pixels = d.card.scanout()[at : at + 16]
    expected = (
        bytes.fromhex("33 33 33 ff bb bb bb ff")
        + background[at + 8 : at + 12]
        + bytes(255 - v for v in background[at + 12 : at + 15])
        + b"\xff"
    )
    check(pixels == expected, "cursor scanout (two inks, transparent and invert)")
    do("HideCursor", 4, 23, struct.pack(">iiI", 12, 34, 0))
    check(not d.card.display()[9], "cursor hide")
    do("GetPower", 5, 25)
    check(d.get(P) == 3, "default power")
    for power in (0, 1, 2, 3):
        do("SetPower", 4, 25, be(power))
        do("GetPower", 5, 25)
        check(d.get(P) == power, "power readback")
    d.phase = "VBL"
    check(d.irq_enabled and len(d.irqs) == 1, "interrupt set")
    a, b, refcon, handler, *_ = d.irqs[0]
    for _ in range(3000):
        d.now += 20000
        d.card.tick(d.now)
        if d.card.irq(d.card.state):
            break
    else:
        raise RuntimeError("no IRQ within 60 ms of guest time")
    check(d.call(handler, a, b, refcon, 0) == 0 and not d.card.irq(d.card.state), "IRQ disposition")
    check(d.import_hits["VBL", "VSLDoInterruptService"] == 1, "VBL delivered to Video Services")
    check(sum(d.card.unknown(d.card.state, i) for i in range(10)) == 0, "unknown register counters")
    check(not d.card.rejects, f"device rejected {sum(d.card.rejects.values())} transfers")
    print(
        f"PASS: {len(seen)} mode IDs, {len(modes)} mode/depth/pixel probes, CLUT, gamma, hardware cursor, power, VBL; 0 rejects"
    )


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("media", type=Path, help="output directory of tools/extract-3dfx-driver.py")
    ap.add_argument("device", type=Path, help="C device with tests/vsa100-ndrv/fixture.c linked")
    ap.add_argument("output", type=Path, help="directory for TSV evidence")
    args = ap.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    rom = (args.media / "Voodoo5.rom").read_bytes()
    check(
        hashlib.sha256(rom).hexdigest() == "f838550f9ee59885d5d3cbabcd0f554688cbd2f1d7ab10f30be1f1403a489c0d",
        "unexpected ROM",
    )
    ndrv = (args.media / "Voodoo5.ndrv").read_bytes()
    device = Board(args.device.resolve(), ndrv, edid())
    check(device.access(6, 0, 4, False, 0) == int.from_bytes(b"Joy!", "little"), "project NDRV window")
    d = Driver(ndrv, device)
    modes = []
    try:
        run(d, modes)
    finally:
        save(
            args.output / "modes.tsv",
            (
                "id",
                "width",
                "height",
                "refresh_fixed",
                "timing_id",
                "bpp",
                "stride",
                "format",
                "client_address",
                "scanout_start",
                "result",
            ),
            modes,
        )
        save(
            args.output / "registers.tsv",
            ("operation", "bar", "offset", "direction", "width_bytes", "count", "first_value", "last_value"),
            [
                (phase, bar, hex(off), rw, size, count, hex(first), hex(last))
                for (phase, bar, off, rw, size), count in sorted(d.access.items())
                for first, last in [d.edges[phase, bar, off, rw, size]]
            ],
        )
        save(
            args.output / "framebuffer.tsv",
            ("operation", "direction", "width_bytes", "minimum_offset", "end_offset_exclusive", "transactions"),
            [
                (phase, rw, size, hex(lo), hex(hi), count)
                for (phase, rw, size), (lo, hi, count) in sorted(d.ranges.items())
            ],
        )
        save(
            args.output / "services.tsv",
            ("operation", "system_service", "calls"),
            [(*key, count) for key, count in sorted(d.import_hits.items())],
        )
        save(
            args.output / "rejects.tsv",
            ("bar", "offset", "width", "write", "rc", "count"),
            [(*key, count) for key, count in d.card.rejects.items()],
        )


if __name__ == "__main__":
    main()
