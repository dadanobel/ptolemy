# SPDX-License-Identifier: GPL-2.0-or-later
"""Thin binding to the same C device as the emulator."""

import ctypes as ct
from collections import Counter

U32 = ct.c_uint32
P32 = ct.POINTER(U32)
PTR = ct.c_void_p
UINT = ct.c_uint


class Board:
    def __init__(self, path, rom, edid):
        self.lib = ct.CDLL(str(path))

        def bind(name, types, restype=ct.c_int):
            fn = getattr(self.lib, name)
            fn.argtypes = types
            fn.restype = restype
            return fn

        self.state = ct.create_string_buffer(bind("case_size", [], ct.c_size_t)())
        self.ram = ct.create_string_buffer(32 << 20)
        self.rom = ct.create_string_buffer(rom)
        self.edid = ct.create_string_buffer(edid)
        init = bind("pt_vsa100_init", [PTR, PTR, ct.c_size_t, PTR, ct.c_size_t, PTR, ct.c_size_t])
        if init(self.state, self.ram, len(self.ram), self.rom, len(rom), self.edid, len(edid)) != 1:
            raise ValueError("device init failed")
        bind("pt_vsa100_boot_display", [PTR], None)(self.state)
        self.pci = bind("pt_vsa100_config", [PTR, UINT, UINT, ct.c_int, P32])
        self.io = bind("pt_vsa100_io", [PTR, UINT, UINT, ct.c_int, P32])
        self.mmio = bind("pt_vsa100_mmio", [PTR, UINT, U32, UINT, ct.c_int, P32])
        self.clock = bind("pt_vsa100_clock", [PTR, ct.c_uint64], None)
        self.mode = bind("case_mode", [PTR, P32], None)
        self.clut = bind("case_clut", [PTR, UINT], U32)
        self.irq = bind("pt_vsa100_irq_line", [PTR])
        self.unknown = bind("case_unknown", [PTR, UINT], ct.c_uint64)
        self.rgba = bind("pt_vsa100_rgba", [PTR, PTR, ct.c_size_t, ct.c_size_t])
        self.rejects = Counter()
        # Values assigned by the fixture's Open Firmware PCI host.
        for off, value in [
            (0x10, 0x80000000),
            (0x14, 0x90000000),
            (0x18, 0xA0000000),
            (0x30, 0xB0000001),
            (4, 3),
        ]:
            self.config(off, 2 if off == 4 else 4, True, value)

    def tick(self, t):
        self.clock(self.state, t)

    def display(self):
        modes = (U32 * 14)()
        self.mode(self.state, modes)
        return tuple(modes)

    def transfer(self, bar, offset, size, write, value):
        x = U32(value)
        args = (offset, size, write, ct.byref(x))
        if bar == "cfg":
            rc = self.pci(self.state, *args)
        elif bar == 2:
            rc = self.io(self.state, *args)
        else:
            rc = self.mmio(self.state, bar, *args)
        if rc != 1:
            self.rejects[bar, offset, size, write, rc] += 1
        return x.value

    def scanout(self):
        width, height = self.display()[:2]
        frame = ct.create_string_buffer(4 * width * height)
        if self.rgba(self.state, frame, len(frame), 4 * width) != 1:
            raise RuntimeError("scanout")
        return frame.raw

    def config(self, *args):
        return self.transfer("cfg", *args)

    access = transfer
