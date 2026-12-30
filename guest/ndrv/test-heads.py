#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Usage: python3 guest/ndrv/test-heads.py src/display_ndrv.inc   (needs pip install unicorn)
# Several screens: two instances of the display NDRV on two child nodes share the card's interrupt set. Checks their
# geometry (hypercall 7), the parent's properties, the members they take, the chained handlers and the hypercalls' head.
import re, struct, sys
from unicorn import *
from unicorn.ppc_const import *
src = open(sys.argv[1]).read()
b = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-f]{2})', src.split('{', 1)[1]))
U32 = lambda o: struct.unpack_from('>I', b, o)[0]
secs = [struct.unpack_from('>iIIIIIB', b, 40 + 28 * s) for s in range(3)]
code = b[secs[0][5]:secs[0][5] + secs[0][4]]; data = b[secs[1][5]:secs[1][5] + secs[1][4]]
C, M, S, MOCK, STACK, REGS = 0x100000, 0x400000, 0x500000, 0x600000, 0x700000, 0xF0000000
D = [0x200000, 0x300000]
mu = Uc(UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN)
for base in (C, M, S, MOCK, STACK, *D): mu.mem_map(base, 0x100000)
mu.mem_map(REGS, 0x10000)
W = lambda a, v: mu.mem_write(a, struct.pack('>I', v)); R = lambda a: struct.unpack('>I', mu.mem_read(a, 4))[0]
mu.mem_write(C, code)
names = ['VSLPrepareCursorForHardwareCursor', 'VSLNewInterruptService', 'VSLDoInterruptService', 'RegistryPropertyGet',
         'GetInterruptFunctions', 'InstallInterruptFunctions', 'RegistryCStrEntryToName', 'RegistryPropertyDelete', 'enabler', 'stdhandler']
tv = {}
for i, n in enumerate(names):
    stub = MOCK + 0x100 * i; mu.mem_write(stub, struct.pack('>I', 0x4e800020)); W(MOCK + 0x8000 + 8 * i, stub)
    tv[stub] = n; tv[n] = MOCK + 0x8000 + 8 * i
for d in D:
    mu.mem_write(d, data); W(d, C); W(d + 4, d)
    for i, n in enumerate(names[:6]): W(d + 136 + 4 * i, tv[n])
    W(d + 320, tv['RegistryCStrEntryToName']); W(d + 324, tv['RegistryPropertyDelete'])
PARENT = 0x99
props = {(0x11, 'ptolemy,head'): [0], (0x12, 'ptolemy,head'): [1],
         (PARENT, 'AAPL,address'): [0xE0000000, REGS],
         (PARENT, 'assigned-addresses'): [0x82000010, 0, 0x98000000, 0, 0x08000000, 0x82000018, 0, 0x90000000, 0, 0x10000],
         (PARENT, 'driver-ist'): [0xABCD0000, 1, 0xABCD0000, 2, 0xABCD0000, 3]}
geo = {0: [0x98008000, 4096, 1024, 768, 32], 1: [0x99000000, 5120, 1280, 800, 32]}
members, regs, enabled, vbl, ops, deleted = {}, {0x40: 0, 0x44: 0}, [], [], [], []
def cstr(a):
    s = b''
    while (c := bytes(mu.mem_read(a, 1))) != b'\0': s += c; a += 1
    return s.decode()
def hook(uc, addr, size, _):
    n = tv.get(addr)
    if not n: return
    r = [uc.reg_read(UC_PPC_REG_3 + k) for k in range(6)]; ret = 0
    if n == 'RegistryPropertyGet':
        v = props.get((R(r[0]), cstr(r[1])))
        if v is None: ret = -2538
        else:
            for k, x in enumerate(v): W(r[2] + 4 * k, x)
            W(r[3], 4 * len(v))
    elif n == 'RegistryCStrEntryToName': W(r[1], PARENT); mu.mem_write(r[2], b'ATY,Ptolemy\0'); mu.mem_write(r[3], b'\0')
    elif n == 'RegistryPropertyDelete': assert R(r[0]) == PARENT and cstr(r[1]) == 'AAPL,boot-display'; deleted.append(1)
    elif n == 'VSLNewInterruptService': W(r[2], 0x5000 + R(r[0]))
    elif n == 'GetInterruptFunctions':
        ref, h = members.get(r[1], (0, tv['stdhandler'])); W(r[2], ref); W(r[3], h); W(r[4], tv['enabler']); W(r[5], 0)
    elif n == 'InstallInterruptFunctions': members[r[1]] = (r[2], r[3])
    elif n == 'enabler': enabled.append(r[1])
    elif n == 'VSLDoInterruptService': vbl.append(r[0])
    uc.reg_write(UC_PPC_REG_3, ret & 0xffffffff)
def mmio(uc, access, addr, size, value, _):
    off = addr - REGS
    if access == UC_MEM_WRITE:
        v = value & 0xffffffff
        if off == 0x44: regs[0x44] &= ~v
        else: regs[off] = v
    else: uc.mem_write(addr, struct.pack('<I', regs.get(off, 0)))
mu.hook_add(UC_HOOK_CODE, hook, begin=MOCK, end=MOCK + 0x1000)
mu.hook_add(UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE, mmio, begin=REGS, end=REGS + 0xffff)
def hypercall(uc, pc, size, _):
    op = uc.reg_read(UC_PPC_REG_3); a = uc.reg_read(UC_PPC_REG_4); head = op >> 8; ops.append((op & 255, head)); ret = 0
    if op & 255 == 7:
        for k, x in enumerate(geo[head]): W(a + 4 * k, x)
    elif op & 255 == 3: ret = geo[head][0]
    uc.reg_write(UC_PPC_REG_3, ret); uc.reg_write(UC_PPC_REG_PC, pc + 4)
for o in range(0, len(code), 4):
    if struct.unpack_from('>I', code, o)[0] == 0x00005043: mu.hook_add(UC_HOOK_CODE, hypercall, begin=C + o, end=C + o)
def call(tvaddr, *args):
    entry, toc = R(tvaddr), R(tvaddr + 4)
    for k, a in enumerate(args): mu.reg_write(UC_PPC_REG_3 + k, a)
    mu.reg_write(UC_PPC_REG_2, toc); mu.reg_write(UC_PPC_REG_1, STACK + 0x80000); mu.reg_write(UC_PPC_REG_LR, S)
    mu.emu_start(entry, S); return mu.reg_read(UC_PPC_REG_3)
def interrupt():  # IONDRVInterruptAction
    i = 1
    while i <= 3:
        ref, h = members.get(i, (0, None))
        if h is None: return i
        if call(h, 0xABCD0000, i, ref, 1) != 0xffffffff: return i
        i += 1
for order in ((0, 1), (1, 0)):
    members.clear(); enabled.clear(); regs.update({0x40: 0, 0x44: 0})
    for d in D: mu.mem_write(d + 328, bytes(0x10000))
    for h in order:
        mu.mem_write(M, struct.pack('>H4I', 7, 0x11 + h, 0, 0, 0))
        assert call(D[h], 0, 0, M, 7, 0) == 0 and call(D[h], 0, 0, M, 0, 0) == 0
        pb, cmd = M + 0x100, M + 0x200; mu.mem_write(cmd, bytes(0x20)); mu.mem_write(cmd + 0x1a, struct.pack('>HI', 10, pb))
        assert call(D[h], 0, 0, cmd, 5, 0) == 0
        assert R(pb + 8) == 0xE0000000 + geo[h][0] - 0x98000000, hex(R(pb + 8))  # the parent's mapping
    assert [members[i + 1][0] for i in (0, 1)] == [D[h] for h in order] and regs[0x40] == 0x201
    for bit in (1, 0x200, 0x201):
        vbl.clear(); regs[0x44] = bit; interrupt(); assert regs[0x44] == 0
        assert sorted(vbl) == [0x5011 + h for h in (0, 1) if bit >> (9 * h) & 1], vbl
    ops.clear(); mu.mem_write(cmd + 0x1a, struct.pack('>HI', 23, pb)); mu.mem_write(pb, struct.pack('>3I', 5, 6, 1))
    for h in (0, 1): assert call(D[h], 0, 0, cmd, 4, 0) == 0
    assert ops == [(2, 0), (2, 1)]
    call(D[1], 0, 0, M, 1, 0); assert regs[0x40] == 1
assert deleted
print('PASS')
