# SPDX-License-Identifier: GPL-2.0-or-later
"""Run the unchanged Voodoo 5 Mac display driver with both PCI functions present."""

import argparse
import ctypes as ct
import struct
from collections import Counter
from pathlib import Path

from board import Board, PTR, UINT, U32, P32
from ndrv import (
    Driver,
    CARD_ID,
    PARENT_ID,
    P,
    RET,
    TEMP,
    UC_PPC_REG_3,
    UC_PPC_REG_PC,
    UC_PPC_REG_LR,
    be,
    words,
    signed,
)
from glide_probe import FILES, Libraries, PixelMismatch
from monitor import edid

SLAVE = PARENT_ID + 1
BASES = (0xC0000000, 0xD0000000, 0xA0001000)
NAME = "3dfx,Voodoo5,Slave1"


class Pair(ct.Structure):
    _fields_ = [("chips", PTR * 2), ("next", UINT)]


class TwoCards:
    def __init__(self, lib, ndrv, slave_cmd):
        self.m = Board(lib, ndrv, edid())
        self.s = Board(lib, b"", b"")
        self.lib = self.m.lib
        self.state = self.m.state
        self.ram = self.m.ram
        self.unknown = self.m.unknown
        self.display = self.m.display
        self.rejects = Counter()
        self.trace = Counter()
        self.counts = Counter()
        self.pending = {}
        self.command_log = []
        self.phase = "OpenFirmware"
        if self.s.lib.pt_vsa100_init(self.s.state, self.s.ram, len(self.s.ram), None, 0, None, 0) != 1:
            raise RuntimeError("secondary init")
        self.pair = Pair()
        self.p = ct.byref(self.pair)

        def bind(name, args, restype=ct.c_int):
            f = getattr(self.lib, "pt_vsa100_pair_" + name)
            f.argtypes, f.restype = [PTR, *args], restype
            return f

        if bind("attach", [PTR, PTR])(self.p, self.m.state, self.s.state) != 1:
            raise RuntimeError("pair attach")
        self.pci = bind("config", [UINT, UINT, UINT, ct.c_int, P32])
        self.mmio = bind("mmio", [UINT, UINT, U32, UINT, ct.c_int, P32])
        self.clock = bind("clock", [ct.c_uint64], None)
        self.pump = bind("service", [UINT], UINT)
        self.rgba = bind("rgba", [PTR, ct.c_size_t, ct.c_size_t])
        self.maps = []
        self.rebuild()
        for off, value in zip((0x10, 0x14, 0x18, 4), (*BASES, slave_cmd)):
            self.transfer(1, "cfg", off, 2 if off == 4 else 4, True, value)

    def rebuild(self):
        self.maps = []
        for fn in range(2):

            def get(off):
                v = U32()
                if self.pci(self.p, fn, off, 4, False, ct.byref(v)) != 1:
                    raise RuntimeError(f"PCI decode field {off:#x}")
                return v.value

            cmd, proto = get(4), get(0x48)
            sizes = (128, 256, 512, 1024, 64, 32, 16, 8, 4)
            for bar, off in enumerate((0x10, 0x14, 0x18)):
                kind = 1 if bar == 2 else 2
                if not cmd & kind:
                    continue
                n = 256 << ((proto >> 8) & 3) if bar == 2 else sizes[(proto >> (4 * bar)) & 15] << 20
                base = get(off) & ~(n - 1)
                self.maps.append((fn, bar, base, base + n))

    def transfer(self, fn, bar, off, size, write, value):
        v = U32(value)
        args = (off, size, write, ct.byref(v))
        if bar == "cfg":
            rc = self.pci(self.p, fn, *args)
        else:
            rc = self.mmio(self.p, fn, bar, *args)
        if rc != 1:
            self.rejects[fn, bar, off, size, write, rc] += 1
        self.counts[self.phase, fn, bar, "W" if write else "R"] += 1
        if fn and (bar == "cfg" or (bar == 0 and off < 256)):
            key = self.phase, bar, off, "W" if write else "R", size
            self.trace[key] += 1
            self.pending[key] = v.value
        if bar == "cfg" and off == 4:
            self.command_log.append(
                (
                    self.phase,
                    fn,
                    "W" if write else "R",
                    v.value,
                    hex(self.pc()) if hasattr(self, "pc") else "-",
                )
            )
        if bar == "cfg" and write and off in (4, 0x10, 0x14, 0x18, 0x48):
            self.rebuild()
        return v.value

    def config(self, *args):
        return self.transfer(0, "cfg", *args)

    def access(self, bar, *args):
        off, size, write, value = args
        window = (0x80000000, 0x90000000, 0xA0000000, *BASES)[bar]
        addr = window + off
        matches = [
            (fn, b, start)
            for fn, b, start, end in self.maps
            if (b == 2) == (bar % 3 == 2) and start <= addr and addr + size <= end
        ]
        if not matches:
            raise RuntimeError(f"no PCI decode at {addr:#x} apertures={self.maps}")
        if len(matches) > 1:
            raise RuntimeError(f"PCI overlapping decodes at {addr:#x}: {matches}")
        fn, b, start = matches[0]
        return self.transfer(fn, b, addr - start, size, write, value)

    def tick(self, now):
        self.clock(self.p, now)

    def scanout(self):
        w, h = self.display()[:2]
        data = ct.create_string_buffer(w * h * 4)
        if self.rgba(self.p, data, len(data), w * 4) != 1:
            raise RuntimeError("pair scanout")
        return data.raw


class DualDriver(Driver):
    def __init__(self, ndrv, card):
        super().__init__(ndrv, card)
        card.pc = lambda: self.uc.reg_read(UC_PPC_REG_LR)
        self.fault = None
        regs = [0x5100, 0, 0, 0, 0]
        assigned = []
        for i, (key, base, length) in enumerate(
            zip(
                (0x02005110, 0x02005114, 0x01005118),
                BASES,
                (256 << 20, 256 << 20, 4096),
            )
        ):
            regs.extend((key, 0, 0, 0, length))
            assigned.extend((key | (0xC0000000 if i == 1 else 0x80000000), 0, base, 0, length))
            self.uc.mmio_map(base, length, self.mmio_read, 3 + i, self.mmio_write, 3 + i)
        self.props[SLAVE] = {
            "name": NAME.encode() + b"\0",
            "vendor-id": be(0x121A),
            "device-id": be(9),
            "AAPL,slot-name": self.props[CARD_ID]["AAPL,slot-name"],
            "reg": words(*regs),
            "assigned-addresses": words(*assigned),
            "AAPL,address": words(*BASES),
            "slave-id": be(1),
        }
        self.entrynames[SLAVE] = NAME
        self.nextid = SLAVE + 1
        self.children[PARENT_ID, ":" + NAME] = SLAVE
        self.children[PARENT_ID, NAME] = SLAVE
        self.registry = Counter()

    def mmio_read(self, u, off, size, bar):
        self.card.phase = self.phase
        try:
            return super().mmio_read(u, off, size, bar)
        except RuntimeError as err:
            self.fault = f"{err} PPC={u.reg_read(UC_PPC_REG_PC):08x} LR={u.reg_read(UC_PPC_REG_LR):08x}"
            u.emu_stop()
            return 0

    def mmio_write(self, u, off, size, raw, bar):
        self.card.phase = self.phase
        try:
            return super().mmio_write(u, off, size, raw, bar)
        except RuntimeError as err:
            self.fault = f"{err} PPC={u.reg_read(UC_PPC_REG_PC):08x} LR={u.reg_read(UC_PPC_REG_LR):08x}"
            u.emu_stop()

    def call(self, tv, *args):
        try:
            return super().call(tv, *args)
        finally:
            if self.fault:
                raise RuntimeError(self.fault) from None

    def service(self, u, addr, size, ud):
        self.card.phase = self.phase
        name = self.stubs[addr]
        a, b, c = [u.reg_read(UC_PPC_REG_3 + i) for i in range(3)]
        node = (
            self.get(a)
            if a and name.startswith(("ExpMgrConfig", "RegistryCStr", "RegistryProperty"))
            else 0
        )
        if name == "RegistryEntryDelete":
            target = self.get(a)
            print("DELETE", target, self.entrynames.get(target))
            super().service(u, addr, size, ud)
            self.children = {k: v for k, v in self.children.items() if v != target}
            return
        target_reg = self.props.get(node, {}).get("reg", b"")
        if name.startswith("ExpMgrConfig") and int.from_bytes(target_reg[:4], "big") == 0x5100:
            width = 1 if name.endswith("Byte") else 2 if name.endswith("Word") else 4
            write = "Write" in name
            value = self.card.transfer(1, "cfg", b, width, write, c if write else 0)
            if not write:
                self.put(c, value, width)
            u.reg_write(UC_PPC_REG_3, 0)
            return
        if name.startswith("RegistryProperty"):
            key = self.cstr(b)
        elif name in ("RegistryCStrEntryLookup", "RegistryCStrEntryCreate"):
            key = self.cstr(b)
            if name.endswith("Create") and (node, key) in self.children:
                raise RuntimeError("driver tried to create an existing OF node: " + key)
        else:
            return super().service(u, addr, size, ud)
        super().service(u, addr, size, ud)
        self.registry[self.phase, name, node, key, signed(u.reg_read(UC_PPC_REG_3))] += 1
        if name.endswith("Create") and "Slave" in key:
            print("CREATE", self.get(c))

    def command(self, name, *args):
        self.card.phase = name
        rc = super().command(name, *args)
        print("NDRV", name, rc, self.card.display()[:6], flush=True)
        if rc:
            raise RuntimeError(f"{name} OSErr {rc}")
        return rc


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("media", type=Path)
    ap.add_argument("device", type=Path)
    ap.add_argument("output", type=Path)
    ap.add_argument(
        "--verify-old-overlap",
        action="store_true",
        help="Reproduce the old OF initial Command=3 on function 1",
    )
    ap.add_argument("--glide", choices=["2", "3"])
    args = ap.parse_args()
    ndrv = (args.media / "Voodoo5.ndrv").read_bytes()
    card = TwoCards(args.device.resolve(), ndrv, 3 if args.verify_old_overlap else 2)
    d = DualDriver(ndrv, card)
    try:
        d.command("Initialize", 7)
        created = d.children.get((PARENT_ID, NAME))
        if created in (None, SLAVE) or d.props.get(created, {}).get("slave-id") != be(1):
            raise RuntimeError("NDRV did not replace the secondary registry node")
        if card.pending.get(("Initialize", "cfg", 0, "R", 4)) != 0x0009121A:
            raise RuntimeError("NDRV did not read the secondary PCI identity")
        try:
            d.command("Open", 0)
        except RuntimeError:
            if (
                args.verify_old_overlap
                and d.fault
                and d.fault.startswith("PCI overlapping decodes at 0xa0000010:")
                and "PPC=001084f8" in d.fault
            ):
                print("REPRODUCED", d.fault)
                return 0
            raise
        if args.verify_old_overlap:
            raise RuntimeError("the expected conflict was not observed")
        if not all(card.counts["Open", 1, bar, direction] for bar in (0, 2) for direction in ("R", "W")):
            raise RuntimeError("NDRV did not access secondary MMIO and I/O during Open")
        if not card.display()[5]:
            raise RuntimeError("Open did not enable scanout")
        d.command("NextMode", 5, 17, be(0xFFFFFFFE))
        mode = d.get(P + 4)
        d.command("SwitchMode", 4, 10, struct.pack(">HIH", 129, mode, 0))
        d.command("CurrentMode", 5, 10)
        if d.get(P, 2) != 129 or d.get(P + 2) != mode:
            raise RuntimeError("CurrentMode differs from SwitchMode")
        address = d.get(P + 8) + 256
        gamma = struct.pack(">6H", 0, 0, 0, 1, 256, 8)
        d.uc.mem_write(TEMP, gamma + bytes(range(256)))
        d.command("SetIdentityGamma", 4, 4, be(TEMP))
        d.phase = "QuickDraw pixel"
        # PPC sth r4,0(r3); lhz r3,0(r3); blr. OS 9 16-bit direct pixels are xRGB1555.
        d.uc.mem_write(RET + 0x80, words(RET + 0x100, 0))
        d.uc.mem_write(RET + 0x100, words(0xB0830000, 0xA0630000, 0x4E800020))
        for color, expected in (
            (0x7C00, bytes.fromhex("ff0000ff")),
            (0x001F, bytes.fromhex("0000ffff")),
        ):
            result = d.call(RET + 0x80, address, color)
            rgba = card.scanout()[512:516]
            print(
                "PAIR_SCANOUT_PIXEL",
                hex(color),
                rgba.hex(),
                hex(address),
                card.display(),
                card.ram[card.display()[3] + 256 : card.display()[3] + 258].hex(),
                hex(result),
            )
            # A five-bit channel can reach 0xf8 by left alignment or 0xff by bit replication.
            if (
                result != color
                or rgba[3] != 255
                or any(
                    (sample < 248 if want else sample != 0) for sample, want in zip(rgba[:3], expected[:3])
                )
            ):
                raise RuntimeError("published framebuffer pixel did not reach combined scanout")
        if args.glide:
            d.phase = card.phase = "Glide" + args.glide
            libs = Libraries(d)
            libs.pump = lambda _, budget: card.pump(card.p, budget)
            for name, label, sha in FILES:
                if label == "3DfxHrdwResMgr" or label.endswith(args.glide + ".x"):
                    libs.load(args.media, name, label, sha)
            args.output.mkdir(parents=True, exist_ok=True)
            status = args.output / ("glide" + args.glide + "-status.txt")
            status.write_text("incomplete\n")
            try:
                libs.start(args.glide, args.output)
            except PixelMismatch as error:
                status.write_text("frame mismatch\n")
                print("FRAME MISMATCH", error)
                return 1
            status.write_text("pass\n")
        return 0
    finally:
        for fn in range(2):
            registers = []
            for off in range(0x80, 0x98, 4):
                v = U32()
                card.pci(card.p, fn, off, 4, False, ct.byref(v))
                registers.append(f"{off:02x}={v.value:08x}")
            print("SLI_AA_PCI", fn, *registers)
        if card.rejects or any(card.unknown(b.state, i) for b in (card.m, card.s) for i in range(10)):
            raise RuntimeError(f"two-chip model rejected accesses: {card.rejects}")
        for q in card.command_log:
            print("COMMAND", *q)
        print("DEVICE_REJECT", list(card.rejects.items())[:40])
        for k, v in card.counts.items():
            print("PCI", *k, v)
        for k, v in card.trace.items():
            print("SLAVE", *k, v, hex(card.pending[k]))
        for k, v in d.registry.items():
            if k[2] >= SLAVE or "Entry" in k[1] or "slave" in k[3].lower():
                print("REGISTRY", *k, v)


if __name__ == "__main__":
    raise SystemExit(main())
