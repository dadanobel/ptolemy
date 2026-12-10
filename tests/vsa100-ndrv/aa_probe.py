#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Call the manufacturer's public grSstWinOpenExt and measure full-frame AA on its output."""

import argparse
import ctypes as ct
import csv
import gzip
from hashlib import sha256
from pathlib import Path
import struct

from board import PTR, U32, P32
from fsaa_oracle import textured_rgba
from glide_probe import FILES, Libraries
from pair_probe import DualDriver, TwoCards
from ndrv import P, TEMP, words

GLIDE = "3DfxGlideLib3.x"
FIELDS = (
    "render",
    "aa",
    "color",
    "color_stride",
    "aux",
    "aux_stride",
    "fbz",
    "left",
    "right",
    "alt_color",
    "alt_aux",
    "desktop",
    "overlay",
    "video",
    "pitch",
    "refused_reg",
    "refused_value",
    "fifo_fault",
    "swaps",
    "pending",
    "cfg80",
    "cfg90",
    "cfg94",
    "alt_overlay",
)


def quickdraw_window(d, gd_handle):
    w, h, stride = d.card.display()[:3]
    d.command("CurrentMode", 5, 10)
    window, handle, pixmap = TEMP + 0x600, TEMP + 0x780, TEMP + 0x800
    bounds = struct.pack(">4h", 0, 0, h, w)
    d.put(handle, pixmap)
    gd = d.get(gd_handle)
    d.put(gd + 22, handle)
    d.uc.mem_write(gd + 34, bounds)
    d.put(pixmap, d.get(P + 8))
    d.put(pixmap + 4, 0x8000 | stride, 2)
    d.uc.mem_write(pixmap + 6, bounds)
    d.uc.mem_write(pixmap + 30, struct.pack(">4H", 16, 32, 3, 8))
    d.put(window + 2, handle)
    d.put(window + 6, 0xC000, 2)
    d.uc.mem_write(window + 16, bounds)
    return window


def compare(output, name, actual, expected, coverage):
    if len(actual) != len(expected) or len(actual) != 640 * 480 * 4:
        raise ValueError("unexpected frame dimensions")
    regions = {0: [0, 0], 127: [0, 0], 255: [0, 0]}
    first = None
    for at in range(0, len(actual), 4):
        row = regions[coverage[at]]
        row[0] += 1
        if actual[at : at + 4] != expected[at : at + 4]:
            row[1] += 1
            if first is None:
                first = (
                    at // 4 % 640,
                    at // 4 // 640,
                    actual[at : at + 4].hex(),
                    expected[at : at + 4].hex(),
                )
    for suffix, frame in (("actual", actual), ("expected", expected)):
        (output / f"{name}-{suffix}.rgba.gz").write_bytes(gzip.compress(frame, mtime=0))
    actual_hash, expected_hash = sha256(actual).hexdigest(), sha256(expected).hexdigest()
    print("FRAME", name, actual_hash, expected_hash, regions, "first difference", first)
    return (name, actual_hash, expected_hash, *(n for k in (0, 127, 255) for n in regions[k]), first)


def run(media, device, out, samples):
    ndrv = (media / "Voodoo5.ndrv").read_bytes()
    c = TwoCards(device.resolve(), ndrv, 2)
    d = DualDriver(ndrv, c)
    snap = c.lib.case_aa_state
    snap.argtypes = [PTR, P32]
    snap.restype = None

    def snapshot(when):
        states = []
        for fn, b in enumerate((c.m, c.s)):
            values = (U32 * len(FIELDS))()
            snap(b.state, values)
            states.append(dict(zip(FIELDS, values)))
            print("STATE", when, fn, *[f"{k}={v:08x}" for k, v in states[-1].items()])
        return states

    d.command("Initialize", 7)
    d.command("Open", 0)
    # The screen PixMap passed to Glide below describes a 32-bit desktop.
    if c.display()[:3] != (640, 480, 2560):
        raise RuntimeError("unexpected initial desktop")
    libs = Libraries(d)
    libs.pump = lambda _, budget: c.pump(c.p, budget)
    for short, label, sha in FILES[:2]:
        libs.load(media, short, label, sha)
    for i, (_, label, base, length, init) in enumerate(libs.modules):
        data = label.encode("ascii")
        d.uc.mem_write(TEMP + 0x100, bytes([len(data)]) + data)
        d.uc.mem_write(TEMP, words(1, 1, i + 1, 0, base + 0x200000, length, 0x01000000, TEMP + 0x100, 0))
        if d.call(init, TEMP):
            raise RuntimeError("CFM init: " + label)

    def fx(name, *args):
        d.phase = name
        result = d.call(libs.exports[GLIDE, name], *args)
        c.pump(c.p, 256)
        return result

    fx("grGlideInit")
    fx("grSstSelect", 0)
    # Public Glide 3 queries, from the 3dfx SDK glide.h.
    for name, token in (("GR_NUM_BOARDS", 0x0F), ("GR_NUM_FB", 0x11), ("GR_NUM_TMU", 0x13)):
        ptr = TEMP + 0x1700
        d.put(ptr, 0xFFFFFFFF)
        returned = fx("grGet", token, 4, ptr)
        print(
            "CAPABILITY", name, "bytes", returned, "value", d.get(ptr) if returned == 4 else "unavailable"
        )
    ptr = fx("grGetString", 0xA0)
    if ptr:
        raw = bytes(d.uc.mem_read(ptr, 1024))
        print("GR_EXTENSION", raw[: raw.index(0)].decode("ascii"))
    window = quickdraw_window(d, libs.device)
    string = TEMP + 0x1800
    d.uc.mem_write(string, b"grSstWinOpenExt\0")
    extension = fx("grGetProcAddress", string)
    if not extension:
        print("UNAVAILABLE grSstWinOpenExt")
        return 2
    # Public grSstWinOpenExt ABI, Napalm Glide SDK g3ext.h/GrPixelFormat_t.
    pixfmt = {2: 6, 4: 9}[samples]
    handle = d.call(extension, window, 7, 0, 0, 0, pixfmt, 2, 1)
    print("WIN_OPEN_EXT", samples, hex(pixfmt), hex(extension), hex(handle & 0xFFFFFFFF))
    snapshot("open")
    if not handle:
        print("UNAVAILABLE pixel format", pixfmt)
        return 2
    if samples == 4:
        print("OPEN 4x accepted; a four-sample oracle for this driver configuration is required")
        return 3
    fx("grCullMode", 0)
    for param, offset in ((1, 0), (4, 8), (0x40, 12)):
        fx("grVertexLayout", param, offset, 1)
    fx("grTexCombine", 0, 1, 0, 1, 0, 0, 0)
    fx("grColorCombine", 3, 8, 0, 1, 0)
    tbase = fx("grTexMinAddress", 0)
    fx("grTexFilterMode", 0, 0, 0)
    fx("grTexClampMode", 0, 1, 1)
    tinfo, tex = TEMP + 0xD00, TEMP + 0xD20

    vertices = []
    for i, (x, y, s, t) in enumerate(((64, 64, 0, 0), (320, 64, 256, 0), (64, 320, 0, 256))):
        ptr = TEMP + 0xE00 + 128 * i
        d.uc.mem_write(ptr, struct.pack(">5f", x, y, 1, s, t))
        vertices.append(ptr)
    rows = []
    clean = True
    with (out / "frames.tsv").open("w", newline="") as table:
        writer = csv.writer(table, delimiter="\t", lineterminator="\n")
        writer.writerow(
            (
                "frame",
                "actual_sha256",
                "expected_sha256",
                "background",
                "bad_background",
                "edge",
                "bad_edge",
                "inside",
                "bad_inside",
                "first_x_y_actual_expected",
            )
        )
        fixtures = {
            "green": (0x07E0,) * 4,
            "red": (0xF800,) * 4,
            "quad4": (
                0xF800,
                31,
                0xFFE0,
                0x07FF,
                0x07E0,
                0xFFFF,
                0xF81F,
                0xF800,
                31,
                0xFFE0,
                0x07E0,
                0x07FF,
                0xFFFF,
                0xF81F,
                0xF800,
                31,
            ),
            "quad2": (0xF800, 31, 0x07E0, 0xFFFF),
        }
        for tag, colors in fixtures.items():
            fx("grBufferClear", 0, 255, 0xFFFF)
            level = 1 if len(colors) == 4 else 2
            d.uc.mem_write(tinfo, words(level, level, 0, 10, tex))
            d.uc.mem_write(tex, struct.pack(">" + str(len(colors)) + "H", *colors))
            fx("grTexDownloadMipMap", 0, tbase, 3, tinfo)
            fx("grTexSource", 0, tbase, 3, tinfo)
            fx("grDrawTriangle", *vertices)
            snapshot(tag + "-draw")
            fx("grBufferSwap", 1)
            fx("grFlush")
            for _ in range(5):
                d.now += 17000000
                d.card.tick(d.now)
            states = snapshot(tag + "-display")
            aa = states[0]["aa"]
            row = compare(
                out, tag, c.scanout(), textured_rgba(aa, colors), textured_rgba(aa, (0xFFFF,) * 4)
            )
            writer.writerow(row)
            table.flush()
            rows.append(row)
            if any(st["fifo_fault"] for st in states):
                print("STOP hardware FIFO fault")
                clean = False
                break
    counters = [[c.unknown(b.state, k) for k in range(10)] for b in (c.m, c.s)]
    print("DEVICE_REJECT", c.rejects, "UNKNOWN", counters)
    return int(
        not clean
        or len(rows) != 4
        or any(row[1] != row[2] for row in rows)
        or bool(c.rejects)
        or any(any(q) for q in counters)
    )


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("media", type=Path)
    p.add_argument("device", type=Path)
    p.add_argument("output", type=Path)
    p.add_argument("--samples", required=True, type=int, choices=(2, 4))
    args = p.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    status = args.output / "status.txt"
    status.write_text("incomplete\n")
    rc = run(args.media, args.device, args.output, args.samples)
    status.write_text(
        {0: "pass", 1: "frame or device failure", 2: "format unavailable", 3: "oracle unavailable"}[rc]
        + "\n"
    )
    return rc


if __name__ == "__main__":
    raise SystemExit(main())
