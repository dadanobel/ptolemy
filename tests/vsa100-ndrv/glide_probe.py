#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the original Mac Voodoo 5 Glide library, resource manager and NDRV."""

import argparse
import hashlib
import math
import csv
import ctypes as ct
import struct
from pathlib import Path

from ndrv import (
    Driver,
    CARD_ID,
    INIT,
    P,
    UC_PPC_REG_2,
    UC_PPC_REG_PC,
    UC_HOOK_CODE,
    UC_PPC_REG_3,
    UC_PPC_REG_LR,
    STUB,
    TEMP,
    words,
    be,
)
from unicorn.ppc_const import UC_PPC_REG_FPR1, UC_PPC_REG_1
from pef import Image
from board import Board
from frame_check import check_frame
from fifo_trace import transfers
from monitor import edid

FILES = [
    (
        "3dfx Graphics Accelerator",
        "3DfxHrdwResMgr",
        "c1aca4a6d862089645d5a5ba4993db76ae023b593c43ccad5965aeb640d0ea78",
    ),
    ("3dfx GlideLib3.x", "3DfxGlideLib3.x", "d07d18319b4a18d3e3ef5ecc2ea9f6bedd7a6db867e659b01a37763c04b31c74"),
    ("3dfx GlideLib2.x", "3DfxGlideLib2.x", "a3ebe84f7f6fcdbccc6e22e6eecd4f3f3e2289bb69e449a6c5ea0649ed8ac293"),
]


class Boundary(RuntimeError):
    pass


class PixelMismatch(RuntimeError):
    pass


class Libraries:
    def __init__(self, d):
        self.d = d
        self.pointer = d.card.lib.case_read_pointer
        self.pointer.argtypes = [ct.c_void_p]
        self.pointer.restype = ct.c_uint32
        self.pump = d.card.lib.pt_vsa100_service
        self.pump.argtypes = [ct.c_void_p, ct.c_uint]
        self.pump.restype = ct.c_uint
        original_tick = d.card.tick

        def tick(t):
            original_tick(t)
            self.pump(d.card.state, 32)

        d.card.tick = tick
        self.exports = {}
        self.traps = {}
        self.next = 0x07000000
        d.uc.mem_map(self.next, 1 << 20)
        d.uc.hook_add(UC_HOOK_CODE, self.system_call, begin=self.next, end=self.next + 0x10000)
        self.modules = []

        self.connections = {}
        self.zone = 0x08000000
        self.d.props[CARD_ID]["driver-ref"] = be(self.d.get(INIT, 2), 2)
        self.device = TEMP + 0x300
        gd = TEMP + 0x400
        self.d.put(self.device, gd)
        self.d.put(gd, self.d.get(INIT, 2), 2)
        self.d.put(gd + 20, 0xB901, 2)
        self.d.uc.mem_map(self.zone, 0x800000)
        self.alloc = self.zone + 0x8000
        self.allocations = {}
        self.mem_err = 0
        self.files = set()
        self.res_error = 0
        self.resources = {}
        self.iters = {}
        self.cache_modes = {}
        self.resource_file = 0
        self.d.put(0x2A6, self.zone + 4096)
        self.d.put(0x2AA, self.zone)

    def linked(self, lib, name):
        if (lib, name) in self.exports:
            return self.exports[lib, name]
        if lib in ("NameRegistryLib", "DriverServicesLib", "MathLib"):
            for addr, service in self.d.stubs.items():
                if service == name:
                    return STUB + 0x10000 + 2 * (addr - STUB)
        index = len(self.traps)
        pc = self.next + 4 * index
        tv = self.next + 0x10000 + 8 * index
        self.traps[pc] = lib, name
        self.d.uc.mem_write(pc, be(0x4E800020))
        self.d.uc.mem_write(tv, words(pc, 0))
        return tv

    def load(self, path, short, label, sha):
        raw = (path / (short + ".data")).read_bytes()
        if hashlib.sha256(raw).hexdigest() != sha:
            raise ValueError("unexpected " + short + " binary")
        x = Image(raw)
        base = 0x1000000 + len(self.modules) * 0x400000
        bases = [base, base + 0x100000]
        if len(x.sections) != 2 or set(x.import_class) != {2}:
            raise ValueError("unexpected sections or import classes")
        self.d.uc.mem_map(base, 0x300000)
        self.d.uc.mem_write(base + 0x200000, raw)
        targets = [self.linked(lib, sym) for lib, sym in zip(x.libraries, x.imports)]
        x.relocate(bases, targets)
        for dest, section in zip(bases, x.sections):
            self.d.uc.mem_write(dest, bytes(section))
        for sym, (sec, offset) in x.exports.items():
            self.exports[label, sym] = bases[sec] + offset
        init = bases[x.init_sec] + x.init_off
        self.modules.append((short, label, base, len(raw), init))
        sec, off = struct.unpack_from(">iI", x.loader)
        self.connections[base + 0x200000] = (
            len(raw),
            len(self.modules),
            0 if sec == -1 else bases[sec] + off,
            label,
        )
        if label == "3DfxGlideLib3.x":

            def diagnostic(uc, pc, size, _):
                ptr = uc.reg_read(UC_PPC_REG_3)
                print("driver diagnostic", repr(self.d.cstr(ptr)))

            self.d.uc.hook_add(UC_HOOK_CODE, diagnostic, begin=base + 0x16CDC, end=base + 0x16CDC)
        print(
            short,
            "sha256",
            sha,
            "imports",
            len(x.imports),
            "exports",
            len(x.exports),
            "init",
            hex(self.d.get(init) - base),
        )
        print(
            "import libraries",
            ", ".join(f"{lib}={x.libraries.count(lib)}" for lib in dict.fromkeys(x.libraries)),
        )

    def system_call(self, u, addr, size, _):
        lib, name = self.traps[addr]
        lr = u.reg_read(UC_PPC_REG_LR)
        frame = next(
            (
                f"{label}+{lr - base:#x}"
                for _, label, base, _, _ in self.modules
                if base <= lr < base + 0x100000
            ),
            hex(lr),
        )
        a, b, c, e = [u.reg_read(UC_PPC_REG_3 + i) for i in range(4)]
        if name not in ("pow", "dec2num", "num2dec"):
            print("system", lib, name, frame, *(hex(v) for v in (a, b, c, e)))
        ret = 0
        if name == "GetZone":
            ret = self.zone
        elif name == "GetMemFragment":
            label = bytes(u.mem_read(c + 1, self.d.get(c, 1))).decode()
            con = self.connections.get(a)
            if con is None or con[0] != b or con[3] != label or e not in (1, 2):
                raise Boundary("unrecognized CFM fragment lookup")
            out, entry = [u.reg_read(UC_PPC_REG_3 + i) for i in (4, 5)]
            if out:
                self.d.put(out, con[1])
            if entry:
                self.d.put(entry, con[2])
        elif name == "FindFolder" and b.to_bytes(4, "big") in (b"pref", b"extn"):
            self.d.put(e, 1, 2)
            self.d.put(u.reg_read(UC_PPC_REG_3 + 4), 42 if b.to_bytes(4, "big") == b"pref" else 43)
        elif name == "PBGetCatInfoSync":
            fnameptr = self.d.get(a + 18)
            parent = self.d.get(a + 48)
            fname = bytes(u.mem_read(fnameptr + 1, self.d.get(fnameptr, 1)))
            if parent not in (42, 43) or self.d.get(a + 28, 2):
                raise Boundary("unmapped catalog query")
            exists = (
                fname in self.files
                if parent == 42
                else fname.decode("mac_roman") in [mod[0] for mod in self.modules]
            )
            self.d.put(a + 30, 0, 1)
            ret = 0 if exists else -43
            self.d.put(a + 16, ret, 2)
            print("catalog", parent, fname, ret)
        elif name == "FSMakeFSSpec":
            if a & 0xFFFF != 1 or b != 42:
                raise Boundary("unmapped directory in File Manager")
            fname = bytes(u.mem_read(c + 1, self.d.get(c, 1)))
            if len(fname) > 63:
                raise Boundary("unexpected HFS name")
            u.mem_write(e, be(a, 2) + be(b) + bytes([len(fname)]) + fname)
            ret = 0 if fname in self.files else -43
            print("Preferences file", fname.decode("mac_roman"), ret)
        elif name in ("FSpCreateResFile", "FSpOpenResFile"):
            filename = bytes(u.mem_read(a + 7, self.d.get(a + 6, 1)))
            if self.d.get(a, 2) != 1 or self.d.get(a + 2) != 42 or filename != b"3dfx prefs":
                raise Boundary("unmapped resource file")
            if name == "FSpCreateResFile":
                self.files.add(filename)
                self.res_error = 0
            else:
                ret = 42 if filename in self.files else -1
                self.res_error = 0 if ret == 42 else -43
                if ret == 42:
                    self.resource_file = 42
        elif name == "UseResFile":
            self.resource_file = a & 0xFFFF
        elif name == "CloseResFile":
            self.resource_file = 0
        elif name == "ResError":
            ret = self.res_error
        elif name == "Get1Resource":
            ret = self.resources.get((self.resource_file, a, b & 65535), 0)
            self.res_error = 0 if ret else -192
        elif name == "AddResource":
            if self.resource_file != 42 or a not in self.allocations:
                raise Boundary("invalid AddResource")
            self.resources[self.resource_file, b, c & 65535] = a
            self.res_error = 0
        elif name in ("UpdateResFile", "ChangedResource"):
            self.res_error = 0
        elif name in ("HLock", "HUnlock"):
            if a not in self.allocations:
                raise Boundary("unknown movable handle")
        elif name == "GetHandleSize":
            ret = self.allocations[a]
        elif name in ("RegistryEntryIterateCreate", "RegistryPropertyIterateCreate"):
            target = a if name == "RegistryEntryIterateCreate" else b
            entries = (
                list(self.d.props)
                if name == "RegistryEntryIterateCreate"
                else list(self.d.props.get(self.d.get(a), {}))
            )
            cookie = 0x500 + len(self.iters)
            self.iters[cookie] = iter(entries)
            self.d.put(target, cookie)
        elif name == "RegistryEntrySearch":
            key, ptr, length = [u.reg_read(UC_PPC_REG_3 + i) for i in (4, 5, 6)]
            key = self.d.cstr(key)
            expected = bytes(u.mem_read(ptr, length)) if ptr else None
            found = next(
                (
                    node
                    for node in self.iters[self.d.get(a)]
                    if key in self.d.props[node] and (expected is None or self.d.props[node][key] == expected)
                ),
                None,
            )
            print("registry search", key, expected, found)
            self.d.put(e, int(found is None), 1)
            if found:
                u.mem_write(c, self.d.regid(found))
        elif name == "RegistryPropertyIterate":
            prop = next(self.iters[self.d.get(a)], None)
            self.d.put(c, int(prop is None), 1)
            if prop:
                u.mem_write(b, prop.encode() + b"\0")
        elif name == "RegistryPropertyIterateDispose":
            del self.iters[self.d.get(a)]
        elif name in ("pow", "floor", "exp"):
            args = [
                struct.unpack(">d", be(u.reg_read(UC_PPC_REG_FPR1 + i), 8))[0]
                for i in range(2 if name == "pow" else 1)
            ]
            result = getattr(math, name)(*args)
            u.reg_write(UC_PPC_REG_FPR1, int.from_bytes(struct.pack(">d", result), "big"))
        elif name == "num2dec":
            precision = self.d.get(a + 2, 2)
            if self.d.get(a, 1) != 0 or not 1 <= precision <= 32:
                raise Boundary("unsupported decimal format")
            x = struct.unpack(">d", be(u.reg_read(UC_PPC_REG_FPR1), 8))[0]
            if not math.isfinite(x):
                raise Boundary("non-finite decimal requested")
            digits, exponent = format(abs(x), f".{precision - 1}e").split("e")
            digits = digits.replace(".", "").encode()
            u.mem_write(
                e,
                bytes([int(math.copysign(1, x) < 0), 0])
                + be(int(exponent) - len(digits) + 1, 2)
                + bytes([len(digits)])
                + digits,
            )
        elif name == "dec2num":
            sign = -1 if self.d.get(a, 1) else 1
            exp = int.from_bytes(u.mem_read(a + 2, 2), "big", signed=True)
            text = bytes(u.mem_read(a + 5, self.d.get(a + 4, 1))).decode()
            if not text.isdigit():
                raise Boundary("non-finite decimal requested")
            x = sign * float(text + "e" + str(exp))
            u.reg_write(UC_PPC_REG_FPR1, int.from_bytes(struct.pack(">d", x), "big"))
        elif name == "Gestalt" and a == int.from_bytes(b"cput", "big"):
            self.d.put(b, 0x0112)
        elif name in ("DMGetDisplayMode", "DMSetDisplayMode"):
            if a != self.device:
                raise Boundary("unknown display")
            block = TEMP + 0xB00
            if name == "DMGetDisplayMode":
                rec = b
                op = 5
            else:
                rec = e
                op = 4
                if not rec or self.d.get(rec, 2) not in (128, 129, 130) or self.d.get(rec + 2) != b:
                    raise Boundary("unsupported display-mode request")
                self.d.put(c, self.d.get(rec, 2))
            self.d.put(block + 26, 10, 2)
            self.d.put(block + 28, rec)
            for k, val in enumerate((0, 0, block, op, 4)):
                u.reg_write(UC_PPC_REG_3 + k, val)
            u.reg_write(UC_PPC_REG_2, self.d.get(self.d.drv + 4))
            u.reg_write(UC_PPC_REG_PC, self.d.get(self.d.drv))
            return
        elif name == "PBControlSync":
            if self.d.get(a + 24, 2) != self.d.get(INIT, 2):
                raise Boundary("unknown driver-ref")
            print("NDRV control", self.d.get(a + 26, 2), self.d.get(self.d.get(a + 28)))
            for k, val in enumerate((0, 0, a, 4, 4)):
                u.reg_write(UC_PPC_REG_3 + k, val)
            u.reg_write(UC_PPC_REG_2, self.d.get(self.d.drv + 4))
            u.reg_write(UC_PPC_REG_PC, self.d.get(self.d.drv))
            return
        elif name == "DMGetFirstScreenDevice":
            ret = self.device
        elif name == "DMGetNextScreenDevice":
            if a != self.device:
                raise Boundary("unknown GDevice")
            ret = 0
        elif name == "TestDeviceAttribute":
            if a != self.device or b >= 16:
                raise Boundary("unknown GDevice attribute")
            ret = (self.d.get(self.d.get(a) + 20, 2) >> b) & 1
        elif name in ("SetProcessorCacheMode", "FlushProcessorCache"):
            if a != 0xFFFFFFFF or not (0x90000000 <= b <= b + c <= 0xA0000000):
                raise Boundary("unexpected cache range")
            if name == "SetProcessorCacheMode":
                self.cache_modes[b, c] = e
        elif name == "GetCurrentProcess":
            u.mem_write(a, words(0, 0x30001))
        elif name == "SystemZone":
            ret = self.d.get(0x2A6)
        elif name == "SetZone":
            self.zone = a
        elif name in (
            "NewPtr",
            "NewPtrClear",
            "NewPtrSys",
            "NewPtrSysClear",
            "NewHandle",
            "NewHandleClear",
            "NewHandleSys",
            "NewHandleSysClear",
        ):
            length = (a + 15) & ~15
            if length < 1 or self.alloc + length + 16 > 0x08800000:
                self.mem_err = -108
            else:
                ret = self.alloc
                self.alloc += length
                if "Handle" in name:
                    self.d.put(self.alloc, ret)
                    ret = self.alloc
                    self.alloc += 16
                self.allocations[ret] = length
                self.mem_err = 0
        elif name in ("DisposePtr", "DisposeHandle"):
            if a and a not in self.allocations:
                raise Boundary("unknown allocation")
            self.allocations.pop(a, None)
        elif name == "MemError":
            ret = self.mem_err
        elif name == "BlockMoveData":
            u.mem_write(b, bytes(u.mem_read(a, c)))
        else:
            sp = u.reg_read(UC_PPC_REG_1)
            while 0x700000 <= sp < 0x7F0000:
                sp = self.d.get(sp)
                if not sp:
                    break
                caller = self.d.get(sp + 8)
                print(
                    "frame",
                    next(
                        (
                            f"{mod}+{caller - base:#x}"
                            for _, mod, base, _, _ in self.modules
                            if base <= caller < base + 0x100000
                        ),
                        hex(caller),
                    ),
                )
            raise Boundary(f"{lib}.{name} from {frame}")
        u.reg_write(UC_PPC_REG_3, ret & 0xFFFFFFFF)

    def start(self, version, output, width8=False):
        for i, (short, label, base, length, init) in enumerate(self.modules):
            name = label.encode("ascii")
            self.d.uc.mem_write(TEMP + 0x100, bytes([len(name)]) + name)
            # CFragSystem7InitBlock for a memory-resident container.
            self.d.uc.mem_write(
                TEMP, words(1, 1, 1 + i, 0, base + 0x200000, length, 0x01000000, TEMP + 0x100, 0)
            )
            rc = self.d.call(init, TEMP)
            print("CFM init", label, rc)
            if rc != 0:
                raise Boundary(f"{label} returned {rc} during CFM initialization")

        for _, label, _, _, _ in self.modules[1:]:
            if not label.endswith(version + ".x"):
                continue
            self.d.call(self.exports[label, "grGlideInit"])
            print("grGlideInit returned", label)
        for _, label, _, _, _ in self.modules[1:]:
            if not label.endswith(version + ".x"):
                continue
            self.d.call(self.exports[label, "grSstSelect"], 0)
            w, h, stride, _, _, _ = self.d.card.display()[:6]
            if self.d.command("CurrentMode", 5, 10) != 0:
                raise Boundary("screen lookup")
            fb = self.d.get(P + 8)
            window, gdh, pmaphandle, pmap = TEMP + 0x600, self.device, TEMP + 0x780, TEMP + 0x800
            gd = self.d.get(gdh)
            self.d.put(pmaphandle, pmap)
            self.d.put(gd + 22, pmaphandle)
            self.d.uc.mem_write(gd + 34, struct.pack(">4h", 0, 0, h, w))
            self.d.put(pmap, fb)
            self.d.put(pmap + 4, 0x8000 | stride, 2)
            self.d.uc.mem_write(pmap + 6, struct.pack(">4h", 0, 0, h, w))
            self.d.put(pmap + 30, 16, 2)
            self.d.put(pmap + 32, 32, 2)
            self.d.put(pmap + 34, 3, 2)
            self.d.put(pmap + 36, 8, 2)
            self.d.put(window + 2, pmaphandle)
            self.d.put(window + 6, 0xC000, 2)
            self.d.uc.mem_write(window + 16, struct.pack(">4h", 0, 0, h, w))
            handle = self.d.call(self.exports[label, "grSstWinOpen"], window, 7, 0, 0, 0, 2, 1)
            print("grSstWinOpen", label, hex(handle & 0xFFFFFFFF))
            if handle == 0:
                raise Boundary(label + " returned a null window/context")
            self.d.phase = "Glide-draw"

            def fx(name, *args):
                print("invoke", name)
                r = self.d.call(self.exports[label, name], *args)
                self.pump(self.d.card.state, 256)
                return r

            fx("grCullMode", 0)
            if version == "3":
                for param, offset in ((1, 0), (4, 8), (0x40, 12)):
                    fx("grVertexLayout", param, offset, 1)
            fx("grTexCombine", 0, 1, 0, 1, 0, 0, 0)
            fx("grColorCombine", 3, 8, 0, 1, 0)
            tinfo, tex = TEMP + 0xD00, TEMP + 0xD20

            tbase = fx("grTexMinAddress", 0)
            fx("grTexFilterMode", 0, 0, 0)
            fx("grTexClampMode", 0, 1, 1)
            ps = []
            for i, (x, y, ss, tt) in enumerate(
                ((64.0, 64.0, 0.0, 0.0), (320.0, 64.0, 256.0, 0.0), (64.0, 320.0, 0.0, 256.0))
            ):
                p = TEMP + 0xE00 + 128 * i
                if version == "3":
                    vertex = (x, y, 1.0, ss, tt)
                else:
                    vertex = (x, y, 0.0, 255.0, 255.0, 255.0, 0.0, 255.0, 1.0, ss, tt, 1.0, 0.0, 0.0, 1.0)
                self.d.uc.mem_write(p, struct.pack(">" + str(len(vertex)) + "f", *vertex))
                ps.append(p)
            rows = []
            packets = []
            cases = [
                ("green", 2, (0x07E0,) * 4),
                ("red", 2, (0xF800,) * 4),
                (
                    "quad4",
                    4,
                    (
                        0xF800,
                        0x001F,
                        0xFFE0,
                        0x07FF,
                        0x07E0,
                        0xFFFF,
                        0xF81F,
                        0xF800,
                        0x001F,
                        0xFFE0,
                        0x07E0,
                        0x07FF,
                        0xFFFF,
                        0xF81F,
                        0xF800,
                        0x001F,
                    ),
                ),
                ("quad2", 2, (0xF800, 0x001F, 0x07E0, 0xFFFF)),
            ]
            if width8:
                palette = (0xF800, 0x001F, 0x07E0, 0xFFFF, 0xF81F, 0x07FF, 0xFFE0, 0)
                labels = tuple(palette[(x + 3 * y) % 8] for y in range(8) for x in range(8))
                cases = [("green", 8, (0x07E0,) * 64), ("ids", 8, labels)]
            for tag, n, colors in cases:
                before = self.pointer(self.d.card.state)
                fx("grBufferClear", 0, 255, 0xFFFF)
                level = (n.bit_length() - 1) if version == "3" else 8 - (n.bit_length() - 1)
                self.d.uc.mem_write(tinfo, words(level, level, 0 if version == "3" else 3, 10, tex))
                data = colors
                self.d.uc.mem_write(tex, struct.pack(">" + str(len(data)) + "H", *data))
                fx("grTexDownloadMipMap", 0, tbase, 3, tinfo)
                fx("grTexSource", 0, tbase, 3, tinfo)
                fx("grDrawTriangle", *ps)
                fx("grBufferSwap", 1)
                fx("grFlush" if version == "3" else "grSstIdle")
                for _ in range(5):
                    self.d.now += 17000000
                    self.d.card.tick(self.d.now)
                packets.extend(
                    (tag, *v) for v in transfers(self.d.card.ram, before, self.pointer(self.d.card.state))
                )
                rows.append(check_frame(output, "glide" + version + "-" + tag, self.d.card.scanout(), colors))
            with (output / ("glide" + version + "-frames.tsv")).open("w", newline="") as f:
                tab = csv.writer(f, delimiter="\t", lineterminator="\n")
                tab.writerow(
                    (
                        "frame",
                        "pixels",
                        "different",
                        "actual_rgba_sha256",
                        "expected_rgba_sha256",
                        "first_x_y_actual_expected",
                    )
                )
                tab.writerows(rows)
            with (output / ("glide" + version + "-packets.tsv")).open("w", newline="") as f:
                tab = csv.writer(f, delimiter="\t", lineterminator="\n")
                tab.writerow(
                    (
                        "frame",
                        "fifo_offset",
                        "header",
                        "space",
                        "destination",
                        "payload_words",
                        "destination_vram_bytes",
                    )
                )
                tab.writerows(packets)
            counters = [self.d.card.unknown(self.d.card.state, i) for i in range(10)]
            print("unknown counters", counters, "rejected transfers", sum(self.d.card.rejects.values()))
            if self.d.card.rejects or any(counters):
                raise Boundary("device rejected transfers")
            if any(row[2] for row in rows):
                raise PixelMismatch("full-frame comparison failed")
            print("PASS", label, "both full frames and device counters")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("media", type=Path)
    ap.add_argument("device", type=Path)
    ap.add_argument("--glide", choices=["2", "3"], default="3")
    ap.add_argument("--width8", action="store_true", help="run only the two 8x8 width controls")
    ap.add_argument("output", type=Path)
    args = ap.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    status = args.output / ("glide" + args.glide + "-status.txt")
    status.write_text("running\n")
    ndrv = (args.media / "Voodoo5.ndrv").read_bytes()
    d = Driver(ndrv, Board(args.device.resolve(), ndrv, edid()))
    for cmd, op in [("Initialize", 7), ("Open", 0)]:
        if d.command(cmd, op) != 0:
            raise RuntimeError(cmd)
    libs = Libraries(d)
    for name, label, sha in FILES:
        if label == "3DfxHrdwResMgr" or label.endswith(args.glide + ".x"):
            libs.load(args.media, name, label, sha)
    try:
        libs.start(args.glide, args.output, args.width8)
    except PixelMismatch as error:
        status.write_text("frame mismatch\n")
        print("FAIL", error)
        return 1
    except RuntimeError as boundary:
        print("device rejects", d.card.rejects.most_common(15))
        print("unknown counters", [d.card.unknown(d.card.state, i) for i in range(10)])
        status.write_text("incomplete\n")
        print("BLOCKED", boundary)
        return 2
    status.write_text("pass\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
