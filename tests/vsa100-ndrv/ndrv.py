#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the supplied display NDRV using OS 9 service contracts and a VSA-100 device."""

import ctypes
import hashlib
import math
import struct
from collections import Counter

from unicorn import Uc, UC_ARCH_PPC, UC_MODE_PPC32, UC_MODE_BIG_ENDIAN, UC_HOOK_CODE
from unicorn.ppc_const import (
    UC_PPC_REG_1,
    UC_PPC_REG_2,
    UC_PPC_REG_3,
    UC_PPC_REG_FPR1,
    UC_PPC_REG_LR,
    UC_PPC_REG_MSR,
    UC_PPC_REG_PC,
)
from pef import Image

CODE, DATA, MEM, RET, STUB, STACK = [0x100000 * i for i in (1, 2, 4, 5, 6, 7)]
BAR0, FB, PORT = 0x80000000, 0x90000000, 0xA0000000
CARD_ID = 0x123001
PARENT_ID = 0x123002
INIT, PB, P, TEMP = MEM, MEM + 0x100, MEM + 0x300, MEM + 0x1000
SIG = "e995ce98f90a6a089a38fd3a93895493ae1995d53fae2c4df949dc7bfe1e977b"
be = lambda value, width=4: (value & ((1 << (8 * width)) - 1)).to_bytes(width, "big")
signed = lambda value: ctypes.c_int32(value).value


def words(*values):
    return b"".join(be(v) for v in values)


class Driver:
    def __init__(self, data, card):
        if hashlib.sha256(data).hexdigest() != SIG:
            raise ValueError("unexpected Voodoo 5 NDRV. Supply the exact Open Firmware property")
        self.uc = u = Uc(UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN)
        self.card = card
        self.phase = "boot"
        self.access = Counter()
        self.ranges = {}
        self.edges = {}
        self.import_hits = Counter()
        self.completion = None
        self.irqs = []
        self.irq_enabled = False
        self.now = 0
        self.top = MEM + 0x10000
        self.services = set()
        self.props = {
            CARD_ID: {
                "name": b"3dfx,Voodoo5\0",
                "model": b"Voodoo5\0",
                "device_type": b"display\0",
                "vendor-id": be(0x121A),
                "device-id": be(9),
                "AAPL,address": words(BAR0, FB, PORT, 0xB0000000),
                "assigned-addresses": words(
                    0x82005010,
                    0,
                    BAR0,
                    0,
                    256 << 20,
                    0xC2005014,
                    0,
                    FB,
                    0,
                    256 << 20,
                    0x81005018,
                    0,
                    PORT,
                    0,
                    4096,
                    0x82005030,
                    0,
                    0xB0000000,
                    0,
                    65536,
                ),
                "reg": words(
                    0x5000,
                    0,
                    0,
                    0,
                    0,
                    0x02005010,
                    0,
                    0,
                    0,
                    256 << 20,
                    0x42005014,
                    0,
                    0,
                    0,
                    256 << 20,
                    0x01005018,
                    0,
                    0,
                    0,
                    4096,
                    0x02005030,
                    0,
                    0,
                    0,
                    65536,
                ),
                "AAPL,slot-name": b"SLOT-10\0",
                "AAPL,interrupts": be(19),
                "interrupts": be(1),
                "driver-ist": words(1, 19, 0, 0, 0, 0),
                "address": be(FB),
                "linebytes": be(640),
                "width": be(640),
                "height": be(480),
                "depth": be(8),
            },
            PARENT_ID: {},
        }
        self.mods = {}
        self.entrynames = {CARD_ID: "3dfx,Voodoo5", PARENT_ID: "pci"}
        self.children = {}
        self.nextid = PARENT_ID + 1
        # Single-slot ExpMgr list used when the probed slave PCI function is absent.
        u.mem_map(0, 0x1000)
        for base in (CODE, DATA, MEM, RET, STUB, STACK):
            u.mem_map(base, 0x100000)
        self.put(0x2B6, MEM + 0x5000)
        self.put(MEM + 0x5000 + 564, MEM + 0x6000)
        img = Image(data)
        names = img.imports + ["host-interrupt-handler", "host-interrupt-enable", "host-interrupt-disable"]
        self.stubs = {STUB + 4 * i: n for i, n in enumerate(names)}
        imports = []
        for i, name in enumerate(names):
            tv = STUB + 0x10000 + 8 * i
            addr = STUB + 4 * i
            u.mem_write(tv, words(addr, 0))
            u.mem_write(addr, be(0x4E800020))
            imports.append(tv)
        self.default_irq = imports[-3:]
        img.relocate([CODE, DATA], imports)
        self.drv = DATA + img.exports["DoDriverIO"][1]
        for base, section in zip((CODE, DATA), img.sections):
            u.mem_write(base, bytes(section))
        u.hook_add(UC_HOOK_CODE, self.service, begin=STUB, end=STUB + 4 * len(imports))
        u.reg_write(UC_PPC_REG_MSR, u.reg_read(UC_PPC_REG_MSR) | 0x2000)
        for bar, base, size in [(0, BAR0, 256 << 20), (1, FB, 256 << 20), (2, PORT, 4096)]:
            u.mmio_map(base, size, self.mmio_read, bar, self.mmio_write, bar)
        u.mem_write(INIT, be(0xFFBD, 2) + self.regid(CARD_ID))
        u.mem_write(RET, be(0x48000000))

    def regid(self, number):
        return words(number, ~number, 0, 0)

    def get(self, address, size=4):
        return int.from_bytes(self.uc.mem_read(address, size), "big")

    def put(self, address, value, size=4):
        self.uc.mem_write(address, be(value, size))

    def cstr(self, address):
        raw = bytes(self.uc.mem_read(address, 256))
        return raw[: raw.index(0)].decode("mac_roman")

    def mmio_read(self, _, off, size, bar):
        self.now += 1000
        self.card.tick(self.now)
        value = self.card.access(bar, off, size, False, 0)
        self.observe(bar, off, size, "R", value)
        return int.from_bytes(be(value, size), "little")

    def mmio_write(self, _, off, size, raw, bar):
        value = int.from_bytes(be(raw, size), "little")
        self.observe(bar, off, size, "W", value)
        self.card.access(bar, off, size, True, value)

    def observe(self, bar, off, size, rw, value):
        if bar == 1:
            key = self.phase, rw, size
            if key not in self.ranges:
                self.ranges[key] = [off, off + size, 0]
            span = self.ranges[key]
            span[0] = min(span[0], off)
            span[1] = max(span[1], off + size)
            span[2] += 1
            return
        key = self.phase, str(bar), off, rw, size
        self.access[key] += 1
        if key not in self.edges:
            self.edges[key] = [value, value]
        else:
            self.edges[key][1] = value

    def service(self, u, addr, size, _):
        name = self.stubs[addr]
        self.import_hits[self.phase, name] += 1
        a, b, c, d, e, f = [u.reg_read(UC_PPC_REG_3 + k) for k in range(6)]
        ret = 0
        if name.startswith("ExpMgrConfig"):
            size = 1 if name.endswith("Byte") else 2 if name.endswith("Word") else 4
            if self.get(a) != CARD_ID:
                ret = -2538
            else:
                wr = "Write" in name
                value = self.card.config(b, size, wr, c if wr else 0)
                self.observe("cfg", b, size, "W" if wr else "R", c if wr else value)
                if not wr:
                    self.put(c, value, size)
        elif name.startswith("RegistryProperty"):
            node = self.get(a)
            key = self.cstr(b)
            props = self.props.get(node, {})
            if name in ("RegistryPropertyCreate", "RegistryPropertySet"):
                if node not in self.props or (key in props) == (name == "RegistryPropertyCreate"):
                    ret = -2538
                else:
                    props[key] = bytes(u.mem_read(c, d))
            elif key not in props:
                ret = -2538
            elif name == "RegistryPropertyGetSize":
                self.put(c, len(props[key]))
            elif name == "RegistryPropertyGet":
                raw = props[key][: self.get(d)]
                u.mem_write(c, raw)
                self.put(d, len(raw))
            elif name == "RegistryPropertyGetMod":
                self.put(c, self.mods.get((node, key), 0))
            elif name == "RegistryPropertySetMod":
                self.mods[node, key] = c
            elif name == "RegistryPropertyDelete":
                del props[key]
            else:
                raise ValueError(name)
        elif name == "RegistryEntryIDCopy":
            u.mem_write(b, bytes(u.mem_read(a, 16)))
        elif name == "RegistryEntryIDInit":
            u.mem_write(a, bytes(16))
        elif name == "RegistryEntryIDDispose":
            pass
        elif name == "RegistryCStrEntryToName":
            node = self.get(a)
            if node not in self.entrynames:
                ret = -2538
            else:
                u.mem_write(b, self.regid(PARENT_ID))
                u.mem_write(c, self.entrynames[node].encode() + b"\0")
                self.put(d, int(node == PARENT_ID), 1)
        elif name in ("RegistryCStrEntryCreate", "RegistryCStrEntryLookup"):
            node = self.get(a) if a else PARENT_ID
            key = self.cstr(b)
            if name == "RegistryCStrEntryCreate":
                result = self.nextid
                self.nextid += 1
                self.props[result] = {}
                self.entrynames[result] = key
                self.children[node, key] = result
            else:
                result = self.children.get((node, key))
            if result is None:
                ret = -2538
            else:
                u.mem_write(c, self.regid(result))
        elif name == "RegistryEntryDelete":
            self.props.pop(self.get(a), None)
        elif name == "PoolAllocateResident":
            ret = self.top
            self.top += (a + 15) & ~15
            if self.top > MEM + 0x100000:
                raise ValueError("allocation outside fixture heap")
        elif name == "PoolDeallocate":
            pass
        elif name == "BlockMove":
            u.mem_write(b, bytes(u.mem_read(a, c)))
        elif name == "CStrLen":
            ret = len(self.cstr(a))
        elif name == "CStrCopy":
            raw = self.cstr(b).encode("mac_roman") + b"\0"
            u.mem_write(a, raw)
        elif name in ("InstallInterruptFunctions", "GetInterruptFunctions"):
            if name == "InstallInterruptFunctions":
                self.irqs.append((a, b, c, d, e, f))
            else:
                for output, pointer in zip((c, d, e, f), (0, *self.default_irq)):
                    if output:
                        self.put(output, pointer)
        elif name.startswith("host-interrupt-"):
            if name.endswith("enable"):
                self.irq_enabled = True
            if name.endswith("disable"):
                ret = int(self.irq_enabled)
                self.irq_enabled = False
        elif name == "VSLNewInterruptService":
            service = 0x180 + len(self.services)
            self.services.add(service)
            self.put(c, service)
        elif name == "VSLDisposeInterruptService":
            self.services.discard(a)
        elif name == "VSLDoInterruptService":
            if a not in self.services:
                raise ValueError("unknown VSL service")
        elif name == "IOCommandIsComplete":
            self.completion = signed(b)
        elif name == "VSLPrepareCursorForHardwareCursor":
            if a != TEMP or self.get(b + 12) != 2 or self.get(b + 20) != 2:
                raise ValueError("unexpected cursor descriptor")
            w, h = self.get(b + 8), self.get(b + 4)
            if (w, h) != (64, 64):
                raise ValueError("unexpected cursor size")
            enc = self.get(b + 24)
            colors = [self.get(enc), self.get(enc + 4), self.get(b + 36), self.get(b + 40)]
            if sorted(colors) != [0, 1, 2, 3]:
                raise ValueError("invalid cursor encodings")
            packed = sum(x << (6 - 2 * i) for i, x in enumerate(colors))
            cmap, out = self.get(c + 12), self.get(c + 16)
            self.put(c + 4, h)
            self.put(c + 8, w)
            self.put(cmap + 6, 1, 2)
            for i, rgb in enumerate((0x333333, 0xBBBBBB)):
                r, g, bl = (rgb >> shift & 255 for shift in (16, 8, 0))
                u.mem_write(cmap + 8 + 8 * i, struct.pack(">4H", colors[i], 257 * r, 257 * g, 257 * bl))
            u.mem_write(out, bytes([packed]) * (w * h // 4))
            ret = 1
        elif name == "round":
            x = u.reg_read(UC_PPC_REG_FPR1)
            v = struct.unpack(">d", be(x, 8))[0]
            result = float(math.copysign(math.floor(abs(v) + 0.5), v))
            u.reg_write(UC_PPC_REG_FPR1, int.from_bytes(struct.pack(">d", result), "big"))
        elif name in ("DurationToAbsolute", "NanosecondsToAbsolute"):
            # On 32-bit CFM AbsoluteTime is an UnsignedWide structure returned through r3.
            value = (
                (signed(b) * 1000000 if signed(b) >= 0 else -signed(b) * 1000)
                if name == "DurationToAbsolute"
                else (b << 32) | c
            )
            self.put(a, value, 8)
            ret = a
        elif name == "DelayForHardware":
            self.now += (a << 32) | b
            self.card.tick(self.now)
        else:
            raise NotImplementedError(name)
        u.reg_write(UC_PPC_REG_3, ret & 0xFFFFFFFF)

    def call(self, tv, *args):
        for k, x in enumerate(args):
            self.uc.reg_write(UC_PPC_REG_3 + k, x)
        self.uc.reg_write(UC_PPC_REG_1, STACK + 0xF0000)
        self.uc.reg_write(UC_PPC_REG_2, self.get(tv + 4))
        self.uc.reg_write(UC_PPC_REG_LR, RET)
        self.uc.emu_start(self.get(tv), RET, count=10000000)
        if self.uc.reg_read(UC_PPC_REG_PC) != RET:
            raise RuntimeError(f"driver instruction budget at {self.uc.reg_read(UC_PPC_REG_PC):08x}")
        return signed(self.uc.reg_read(UC_PPC_REG_3))

    def command(self, name, code, selector=0, record=b""):
        self.phase = name
        self.uc.mem_write(P, record.ljust(128, b"\0"))
        self.uc.mem_write(PB, bytes(128))
        self.put(PB + 26, selector, 2)
        self.put(PB + 28, P)
        self.completion = None
        result = self.call(self.drv, 0, 77, INIT if code == 7 else PB, code, 1)
        if result:
            return result
        if self.completion is None:
            raise ValueError(f"{name}: missing completion")
        return self.completion
