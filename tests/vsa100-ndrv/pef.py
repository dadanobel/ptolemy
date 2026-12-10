# SPDX-License-Identifier: GPL-2.0-or-later
"""Instantiate the PowerPC PEF sections used by the supplied 3dfx drivers."""

import struct


def u32(b, at):
    return struct.unpack_from(">I", b, at)[0]


def unpack_data(raw, length):
    p = 0
    out = bytearray()

    def varint():
        nonlocal p
        n = 0
        while True:
            v = raw[p]
            p += 1
            n = (n << 7) | (v & 127)
            if v < 128:
                return n

    while p < len(raw):
        op, n = divmod(raw[p], 32)
        p += 1
        if not n:
            n = varint()
        if op == 0:
            out.extend(bytes(n))
        elif op == 1:
            out.extend(raw[p : p + n])
            p += n
        elif op == 2:
            repeat = varint() + 1
            out.extend(raw[p : p + n] * repeat)
            p += n
        elif op in (3, 4):
            diff, repeat = varint(), varint()
            common = raw[p : p + n] if op == 3 else bytes(n)
            if op == 3:
                p += n
            for _ in range(repeat):
                out.extend(common + raw[p : p + diff])
                p += diff
            out.extend(common)
        else:
            raise ValueError(f"unknown PEF packed opcode {op}")
    if len(out) != length or p != len(raw):
        raise ValueError("PEF unpacked length")
    return out


class Image:
    def __init__(self, raw):
        if raw[:12] != b"Joy!peffpwpc":
            raise ValueError("expected a PowerPC PEF")
        self.sections = []
        for i in range(struct.unpack_from(">H", raw, 32)[0]):
            _, base, total, init, size, pos, kind = struct.unpack_from(">i5IB", raw, 40 + 28 * i)
            if pos + size > len(raw) or base or total > (32 << 20):
                raise ValueError("unexpected PEF bounds")
            body = raw[pos : pos + size]
            if kind == 4:
                self.loader = body
                continue
            data = unpack_data(body, init) if kind == 2 else bytearray(body)
            if len(data) > total:
                raise ValueError("section too large")
            data.extend(bytes(total - len(data)))
            self.sections.append(data)
        b = self.loader
        (
            _,
            _,
            self.init_sec,
            self.init_off,
            _,
            _,
            libs,
            symbols,
            self.nrel,
            self.relocs,
            strings,
            exports,
            power,
            count,
        ) = struct.unpack_from(">iIiIiI8I", b)
        self.imports = []
        self.libraries = [None] * symbols
        self.import_class = []
        for i in range(libs):
            name, _, _, n, start = struct.unpack_from(">5I", b, 56 + 24 * i)
            at = strings + name
            self.libraries[start : start + n] = [b[at : b.index(0, at)].decode("mac_roman")] * n
        for i in range(symbols):
            v = u32(b, 56 + 24 * libs + 4 * i)
            self.import_class.append((v >> 24) & 15)
            at = strings + (v & 0xFFFFFF)
            self.imports.append(b[at : b.index(0, at)].decode("mac_roman"))
        self.headers = 56 + 24 * libs + 4 * symbols
        self.exports = {}
        keys = exports + 4 * (1 << power)
        for i in range(count):
            n = u32(b, keys + 4 * i) >> 16
            sym, offset, sec = struct.unpack_from(">IIh", b, keys + 4 * count + 10 * i)
            at = strings + (sym & 0xFFFFFF)
            self.exports[b[at : at + n].decode("mac_roman")] = (sec, offset)

    def relocate(self, bases, imports):
        for k in range(self.nrel):
            sec, _, count, offset = struct.unpack_from(">HHII", self.loader, self.headers + 12 * k)
            ops = struct.unpack_from(f">{count}H", self.loader, self.relocs + offset)
            buf = self.sections[sec]
            p = imp = 0
            c, d = bases[:2]

            def add(x):
                nonlocal p
                struct.pack_into(">I", buf, p, (u32(buf, p) + x) & 0xFFFFFFFF)
                p += 4

            def apply(word):
                nonlocal p, imp, c, d
                op, arg = word >> 9, word & 511
                if op < 32:
                    p += 4 * ((word >> 6) & 255)
                    for _ in range(word & 63):
                        add(d)
                elif op in (0x20, 0x21, 0x22, 0x23, 0x24, 0x25):
                    for _ in range(arg + 1):
                        if op == 0x25:
                            add(imports[imp])
                            imp += 1
                        else:
                            if op not in (0x21, 0x24):
                                add(c)
                            if op != 0x20:
                                add(d)
                            if op in (0x22, 0x24):
                                p += 4
                elif 0x40 <= op <= 0x47:
                    p += (word & 4095) + 1
                elif op == 0x30:
                    add(imports[arg])
                    imp = arg + 1
                elif op == 0x31:
                    c = bases[arg]
                elif op == 0x32:
                    d = bases[arg]
                elif op == 0x33:
                    add(bases[arg])
                else:
                    raise ValueError(f"unimplemented PEF relocation {word:04x}")

            i = 0
            while i < len(ops):
                word = ops[i]
                if word & 0xFC00 == 0xA000:
                    i += 1
                    p = ((word & 1023) << 16) | ops[i]
                elif word >> 12 == 9:
                    n = ((word >> 8) & 15) + 1
                    if n > i:
                        raise ValueError("relocation repeat outside stream")
                    for _ in range((word & 255) + 1):
                        for earlier in ops[i - n : i]:
                            apply(earlier)
                else:
                    apply(word)
                i += 1
