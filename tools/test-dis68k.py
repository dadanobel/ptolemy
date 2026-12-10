#!/usr/bin/env python3
"""Compare the C decoder with Capstone 5.0.7/m68020. ROM is an optional private local input.
Usage: python3 tools/test-dis68k.py [--rom unpacked-4MiB-rom] [--random 10000000]
Motorola PRM deviations are re-evaluated from fields; no mnemonic or opcode family is skipped.
"""

import argparse
import collections
import ctypes
import os
from pathlib import Path
import random
import subprocess
import tempfile
from capstone import Cs, CS_ARCH_M68K, CS_MODE_BIG_ENDIAN, CS_MODE_M68K_020, __version__


def hexnum(x):
    return ("-$%x" % -x) if x < 0 else ("$%x" % x)


def number(data, pos, size, signed=False):
    return int.from_bytes(data[pos : pos + size], "big", signed=signed)


def address(data, pos, field, size, pc):
    """Independent PRM table 2-2. Returns consumed bytes and a replacement only for indexed/PC EAs."""
    if field < 40:
        return 0, None
    if field < 48 or field == 56:
        return 2, None
    if field == 57:
        return 4, None
    if field == 60:
        return (4 if size == 2 else 2), None
    if field == 58:
        return 2, "$%x(pc)" % ((pc + pos + number(data, pos, 2, True)) & 0xFFFFFFFF)
    if field >= 61:
        raise ValueError
    base = "pc" if field == 59 else "a%d" % (field & 7)
    e = number(data, pos, 2)
    reg = (
        ("a" if e & 0x8000 else "d") + str(e >> 12 & 7) + (".l" if e & 0x800 else ".w")
    )
    scale = (e >> 9) & 3
    if scale:
        reg += " * %d" % (2**scale)
    if not e & 256:
        disp = number(data, pos + 1, 1, True)
        label = (
            hexnum((pc + pos + disp) & 0xFFFFFFFF)
            if base == "pc"
            else (hexnum(disp) if disp else "")
        )
        return 2, "%s(%s, %s)" % (label, base, reg)
    bs, idx, bd, form = bool(e & 128), not e & 64, e >> 4 & 3, e & 7
    if (
        not bd
        or e & 8
        or form == 4
        or (not idx and form >= 4)
        or (not idx and bs and bd == 1)
    ):
        raise ValueError
    size_bd, size_od = (0, 0, 2, 4)[bd], (0, 0, 2, 4)[form & 3]
    before, after = [], []
    if size_bd:
        val = number(data, pos + 2, size_bd, True)
        before.append(
            hexnum((pc + pos + val) & 0xFFFFFFFF if base == "pc" and not bs else val)
        )
    if not bs:
        before.append(base)
    if idx:
        (after if form >= 5 else before).append(reg)
    if size_od:
        after.append(hexnum(number(data, pos + 2 + size_bd, size_od, True)))
    if form:
        before = ["[" + ", ".join(before) + "]"] + after
    return 2 + size_bd + size_od, "(" + ", ".join(before) + ")"


def oracle(cs, data, pc):
    result = next(cs.disasm_lite(data, pc, count=1), None)
    if result and result[2] != "dc.w":
        return result[1], result[2], result[3]
    return 2, "dc.w", "$%04x" % number(data, 0, 2)


def correction(cs, data, pc, raw):
    """Return a concrete independent expected result for each known difference, not a waiver."""
    n, m, args = raw
    op = number(data, 0, 2)
    hi = op >> 12
    field = op & 63
    sub = op >> 8
    ext = number(data, 2, 2)
    dc = (2, "dc.w $%04x" % op)
    if hi in (10, 15):  # A9F4/F200: OS trap policy
        return dc, "Mac traps"
    if m == "dc.w":
        return dc, "undefined"
    name = m.split(".")[0]
    err = []
    if op == 0x44FC:  # 44fc 1234: MOVE to CCR fetches a word; low byte affects CCR
        return (4, "move.w #$%x, ccr" % ext), "CCR word source"
    if name == "movec" and (ext & 4095) not in (
        0,
        1,
        2,
        0x800,
        0x801,
        0x802,
        0x803,
        0x804,
    ):
        return dc, "MOVEC generation"  # 4e7a0003: TC belongs to later MOVEC
    if name in (
        "cas",
        "cas2",
        "chk2",
        "cmp2",
        "moves",
        "divs",
        "divu",
        "muls",
        "mulu",
    ) or name.startswith("bf"):
        mask = 0
        if name == "cas":
            mask = 0xFE38  # 0ad0 0200: fixed zero fields
        if name == "cas2" and (ext | number(data, 4, 2)) & 0x0E38:
            return dc, "CAS2 reserved"
        if name in ("chk2", "cmp2", "moves"):
            mask = 0x7FF
        if op & 0xFF80 == 0x4C00:
            mask = 0x83F8
        if name.startswith("bf"):
            kind = op >> 8 & 7
            mask = 0x8000 | (0 if kind & 1 else 0x7000)
            if ext & 0x800 and ext & 0x600 or ext & 32 and ext & 24:
                return dc, "bit-field register reserved"
        if mask & ext:
            return dc, "reserved extension"
    if name == "sbcd" and op & 8:  # 8108: only a single instruction word
        return (2, "sbcd.b -(a%d), -(a%d)" % (op & 7, op >> 9 & 7)), "SBCD memory"
    if op & 0xF1F8 == 0xE030:  # e030 is ROXR.B D0,D0, not immediate.L
        return (2, "roxr.b d%d, d%d" % (op >> 9 & 7, op & 7)), "ROXR register"
    if name in ("unpk", "pack") and not ext:  # 8140 0000: adjustment is an operand
        args += ", #$0"
        err.append("PACK adjustment")
    # Use Capstone for the instruction surrounding a complex EA. Replace that EA with a
    # tagged absolute operand and put back its independently evaluated Motorola spelling and length.
    pos = 2
    if name in ("ori", "andi", "subi", "addi", "eori", "cmpi"):
        pos += 4 if m.endswith(".l") else 2
    if (
        sub == 8
        or name in ("movem", "cas", "chk2", "cmp2", "moves", "callm")
        or op & 0xFF80 == 0x4C00
        or name.startswith("bf")
    ):
        pos = 4
    fields = []
    if hi in (1, 2, 3):
        fields = [(field, False), ((op >> 3 & 56) | (op >> 9 & 7), True)]
    elif hi not in (6, 7, 10, 15) and field in (*range(48, 56), 58, 59):
        if hi == 14 and op >> 6 & 3 != 3:
            pass
        elif hi == 5 and op >> 6 & 3 == 3 and field >= 58:
            pass
        elif op & 0xFFF8 == 0x49C0 or op >= 0x4E40 and op < 0x4E80:
            pass
        else:
            fields = [(field, False)]
    revised = op
    chunks = bytearray(data[:pos])
    replaces = []
    try:
        for f, dst in fields:
            sz = {1: 0, 2: 2, 3: 1}.get(hi, 2 if m.endswith(".l") else 1)
            consumed, operand = address(data, pos, f, sz, pc)
            if operand is None:
                chunks.extend(data[pos : pos + consumed])
            else:
                key = 0x1ABC0000 + len(replaces)
                replaces.append(("$%x.l" % key, operand))
                chunks.extend(key.to_bytes(4, "big"))
                if dst:
                    revised = revised & ~0xFC0 | (7 << 6) | (1 << 9)
                else:
                    revised = revised & ~63 | 57
            pos += consumed
    except ValueError:
        return dc, "reserved EA"  # 4eb0 0155: IS=1, I/IS=101 is reserved
    if replaces:
        chunks[:2] = revised.to_bytes(2, "big")
        total, alt, args = oracle(cs, bytes(chunks) + data[pos:], pc)
        if alt == "dc.w" or any(key not in args for key, _ in replaces):
            return (n, (m + " " + raw[2]).strip()), "unadjusted"
        n = total + pos - len(chunks)
        for key, operand in replaces:
            args = args.replace(key, operand)
        err.append(
            "indexed/PC EA"
        )  # 1030 1234: Capstone omits scale at nonzero displacement
    if name in ("btst", "bset", "bclr", "bchg"):
        m = name + (
            ".l" if field < 8 else ".b"
        )  # 0110 uses a byte at (a0), 0800 uses all 32 register bits
        if field == 60 and op & 256:
            args = "d%d, #$%x" % (op >> 9 & 7, ext & 255)
            n = 4
        if sub == 8 and name == "bset" and 255 < ext <= 511:
            args = (
                "#$%x" % ext + args[args.index(",") :]
            )  # 08c5 01af, PRM p. 4-58, field spans 8:0
        err.append("bit operand size")
    if name.startswith("bf"):  # e8d0 0820: dynamic offset and width name data registers
        offset, width = ext >> 6 & 31, ext & 31
        bits = "{%s:%s}" % (
            ("d%d" % offset if ext & 0x800 else str(offset)),
            ("d%d" % width if ext & 32 else str(width or 32)),
        )
        import re

        args = re.sub(r"\{[^}]*\}", bits, args)
        err.append("bit-field registers")
    if op & 0xFFC0 == 0x4C40 and not ext & 1024 and ext >> 12 & 7 != ext & 7:
        m = ("divsl" if ext & 0x800 else "divul") + ".l"
        args = args.rsplit(", ", 1)[0] + ", d%d:d%d" % (ext & 7, ext >> 12 & 7)
        err.append("long divide remainder")  # 4c41 0001: 32/32 produces D1:D0
    if op & 0xFFC0 == 0x4C40 and ext & 1024 and ext >> 12 & 7 == ext & 7:
        m = ("divs" if ext & 0x800 else "divu") + ".l"
        args = args.rsplit(", ", 1)[0] + ", d%d:d%d" % (ext & 7, ext & 7)
        err.append(
            "64-bit dividend, shared registers"
        )  # 4c54 6c06; preserve dividend width
    return (n, (m + " " + args).strip()), "+".join(err) or "unadjusted"


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--rom", type=Path)
    ap.add_argument("--random", type=int, default=10000000)
    opt = ap.parse_args()
    if __version__ != "5.0.7":
        ap.error("comparison fixtures require Capstone 5.0.7")
    root = Path(__file__).resolve().parents[1]
    cs = Cs(CS_ARCH_M68K, CS_MODE_M68K_020 | CS_MODE_BIG_ENDIAN)
    with tempfile.TemporaryDirectory() as temp:
        so = Path(temp) / "decoder.so"
        subprocess.run(
            [
                os.getenv("CC", "cc"),
                "-std=c11",
                "-O2",
                "-shared",
                "-fPIC",
                "-I" + str(root / "include"),
                str(root / "src/dis68k.c"),
                "-o",
                str(so),
            ],
            check=True,
        )
        decode = ctypes.CDLL(str(so)).pt_dis68k
        decode.argtypes = [
            ctypes.c_char_p,
            ctypes.c_size_t,
            ctypes.c_uint32,
            ctypes.c_char_p,
            ctypes.c_size_t,
        ]
        decode.restype = ctypes.c_uint
        buf = ctypes.create_string_buffer(300)
        counts = collections.Counter()
        samples = {}
        bad = 0

        def check(b, pc, group):
            nonlocal bad
            n = decode(b, len(b), pc, buf, len(buf))
            text = buf.value.decode()
            raw = oracle(cs, b, pc)
            counts[group] += 1
            if (n, text) != (raw[0], (raw[1] + " " + raw[2]).strip()):
                want, reason = correction(cs, b, pc, raw)
                if (n, text) != want:
                    bad += 1
                    key = (want[1].split()[0], text.split()[0] if text else "", reason)
                    samples.setdefault(
                        key, (b[: max(n, want[0], 2)].hex(), n, text, want, raw)
                    )
                else:
                    counts["adjusted: " + reason] += 1
            return n

        extensions = [
            bytes(22),
            bytes.fromhex("123456789abcdef0") * 3,
            bytes.fromhex("115200044829") * 4,
        ]
        for op in range(65536):
            prefix = op.to_bytes(2, "big")
            for ext in extensions:
                check(prefix + ext, 0x1000, "opcode sweep")
        rand = random.Random(0x68020030)
        for _ in range(opt.random):
            check(rand.randbytes(24), 0x1000, "random")
        if opt.rom:
            data = opt.rom.read_bytes()
            if len(data) < 3 * 1024 * 1024 + 24:
                raise SystemExit(
                    "expected an unpacked ROM with at least 3 MiB plus lookahead"
                )
            # Linear sweep anchored at byte 0. Includes data; no claim of executed FPU instructions.
            off = 0
            while off < 3 * 1024 * 1024:
                used = check(data[off : off + 24], 0xFFC00000 + off, "ROM")
                off += used or 2
        for key, num in sorted(counts.items()):
            print(key, num)
        for key, row in sorted(samples.items()):
            print("unclassified", key, row)
        print("Unclassified mismatches:", bad)
        return int(bool(bad))


if __name__ == "__main__":
    raise SystemExit(main())
