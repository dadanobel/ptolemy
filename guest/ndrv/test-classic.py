#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Usage: python3 guest/ndrv/test-classic.py src/display_ndrv_classic.inc   (needs pip install unicorn)
# Runs the display NDRV built for Mac OS 9 in unicorn against mocks of the Mac OS 9 libraries and of the engine's
# hypercall: the Device Manager's completion rule, the Time Manager VBL, the mode list, mode and depth switches, colour
# table, gray page, gamma and the hardware cursor. VSLPrepareCursorForHardwareCursor here is the contract of Mac OS
# 9.2.2's routine, read from its code: a cursor's colours must fit numColors, a pixel becomes the encoding given for its
# colour table entry, and the colours come back in the caller's ColorTable.
import re, struct, sys
from unicorn import *
from unicorn.ppc_const import *
src = open(sys.argv[1]).read()
b = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-f]{2})', src.split('{', 1)[1]))
secs = [struct.unpack_from('>iIIIIIB', b, 40 + 28 * s) for s in range(3)]
code = b[secs[0][5]:secs[0][5] + secs[0][4]]; data = b[secs[1][5]:secs[1][5] + secs[1][4]]
assert secs[1][2] > len(data) == 332 and data[8 + 44:8 + 48] == bytes([0, 0, 0, 6]), 'data section, runtime options'
C, D, M, S, MOCK, STACK, FB = 0x100000, 0x200000, 0x400000, 0x500000, 0x600000, 0x700000, 0x9800_0000
VRAM, SCREEN_AT, HOST_SCREEN = 0x0100_0000, 0x8000, 1472 << 16 | 924
mu = Uc(UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN)
for base in (C, D, M, S, MOCK, STACK):
    mu.mem_map(base, 0x100000)
mu.mem_map(FB, 2 * VRAM)
MMIO = 0xF000_0000; mu.mem_map(MMIO, 0x10000)  # BAR 2's logical address (AAPL,address below)
mu.mem_write(MMIO + 0xf8, struct.pack('<I', VRAM - 0x40_0000)); mu.mem_write(MMIO + 0x108, struct.pack('<I', VRAM))  # CONFIG_MEMSIZE, CONFIG_APER_SIZE
mu.mem_write(C, code); mu.mem_write(D, data)
W = lambda a, v: mu.mem_write(a, struct.pack('>I', v & 0xffffffff)); R = lambda a: struct.unpack('>I', mu.mem_read(a, 4))[0]
W16 = lambda a, v: mu.mem_write(a, struct.pack('>H', v & 0xffff)); R16 = lambda a: struct.unpack('>H', mu.mem_read(a, 2))[0]
W(D, C); W(D + 4, D)  # the DoDriverIO TVector
names = ['VSLPrepareCursorForHardwareCursor', 'VSLNewInterruptService', 'VSLDoInterruptService', 'RegistryPropertyGet',
         'GetInterruptFunctions', 'InstallInterruptFunctions', 'IOCommandIsComplete', 'InsXTime', 'PrimeTime']
tv = {}
for i, n in enumerate(names):  # each mock: a TVector to its own blr
    stub = MOCK + 0x100 * i; mu.mem_write(stub, struct.pack('>I', 0x4e800020)); W(MOCK + 0x8000 + 8 * i, stub); W(MOCK + 0x8004 + 8 * i, 0)
    tv[stub] = n; tv[n] = MOCK + 0x8000 + 8 * i
for k, n in ((12, 'rmA'), (13, 'rmB')):  # ATI's Resource Manager's two routines (Control 80h, 84h)
    stub = MOCK + 0x100 * k; mu.mem_write(stub, struct.pack('>I', 0x4e800020)); W(MOCK + 0x8000 + 8 * k, stub); W(MOCK + 0x8004 + 8 * k, 0)
    tv[stub] = n; tv[n] = MOCK + 0x8000 + 8 * k
for i, n in enumerate(names):
    W(D + (136 + 4 * i if i < 6 else 320 + 4 * (i - 6)), tv[n])
props = {'device-id': [0x4966], 'address': [FB], 'linebytes': [984 * 4], 'width': [984], 'height': [616], 'depth': [32],
         'AAPL,address': [FB, 0xF000_0000], 'assigned-addresses': [0x8200_0010, 0, FB, 0, 2 * VRAM,
                                                                   0x8200_0018, 0, 0x9000_0000, 0, 0x10000]}
log = []; engine = {'screen': HOST_SCREEN}; cursor = {}
def cstr(a):
    s = b''
    while True:
        c = mu.mem_read(a, 1)
        if c == b'\0': return s.decode()
        s += c; a += 1
def prepare(ref, desc, info):  # the cursor: (width, height, colours [(r, g, b)], pixels: colour index, 'T' or 'X')
    w, h, colours, pixels = cursor['w'], cursor['h'], cursor['colours'], cursor['pixels']
    major, height, width, depth, ncol, enc, special = R16(desc), R(desc + 4), R(desc + 8), R(desc + 12), R(desc + 20), R(desc + 24), R(desc + 32)
    log.append(('prepare', height, width, depth, ncol, special, hex(R(desc + 36)), hex(R(desc + 40))))
    if major > 1 or R16(info) > 1 or not special & 1 or ('X' in pixels and not special & 4): return 0
    if h > height or w > width or len(colours) > ncol: return 0
    cmap, out = R(info + 12), R(info + 16)
    W(info + 4, h); W(info + 8, w)
    for i, (r, g, bl) in enumerate(colours):
        e = R(enc + 4 * i); mu.mem_write(cmap + 8 + 8 * i, struct.pack('>4H', e & 0xffff, r * 257, g * 257, bl * 257))
    for i, p in enumerate(pixels):
        W(out + 4 * i, R(desc + 36) if p == 'T' else R(desc + 40) if p == 'X' else R(enc + 4 * p))
    return 1
def hook(uc, addr, size, _):
    if uc.mem_read(addr, 4) == b'\x00\x00\x50\x43':  # the engine's hypercall
        assert uc.reg_read(UC_PPC_REG_0) == 0x50544355
        op, a, w, h = (uc.reg_read(UC_PPC_REG_3 + k) for k in range(4))
        r = 1
        if op == 6 and engine['screen']: r = engine['screen']
        elif op == 3:
            log.append(('mode', a, w, h)); r = FB + SCREEN_AT + (VRAM if h != 32 else 0)
        elif op == 4:
            assert w == 0 and h == 256; engine['palette'] = struct.unpack('>256I', mu.mem_read(a, 1024)); log.append(('palette',)); r = 0
        elif op == 5:
            assert h == 256; engine['gamma'] = struct.unpack('>256I', mu.mem_read(a, 1024)); log.append(('gamma',)); r = 0
        elif op == 1:
            engine['cursor'] = (w, h, struct.unpack('>%dI' % (w * h), mu.mem_read(a, 4 * w * h)) if w * h else ()); log.append(('image', w, h)); r = 0
        elif op == 2:
            log.append(('position', a, w, h)); r = 0
        uc.reg_write(UC_PPC_REG_3, r); uc.reg_write(UC_PPC_REG_PC, addr + 4)
        return
    n = tv.get(addr)
    if not n: return
    r = [uc.reg_read(UC_PPC_REG_3 + k) for k in range(6)]
    ret = 0
    if n == 'RegistryPropertyGet':
        name = cstr(r[1]); v = props.get(name)
        if v is None: ret = -2538
        else:
            for k, x in enumerate(v): W(r[2] + 4 * k, x)
            W(r[3], 4 * len(v))
    elif n == 'VSLNewInterruptService':
        log.append(('vnew', R(r[0]), hex(r[1]))); W(r[2], 0x5151)
    elif n == 'VSLDoInterruptService':
        log.append(('vdo', hex(r[0])))
    elif n == 'IOCommandIsComplete':
        log.append(('complete', r[0], r[1] - (1 << 32) if r[1] >> 31 else r[1]))
    elif n == 'InsXTime':
        log.append(('instime', r[0]))
    elif n == 'PrimeTime':
        log.append(('prime', r[0], r[1] - (1 << 32)))
    elif n in ('rmA', 'rmB'):
        log.append((n, struct.unpack('>19I', mu.mem_read(r[0], 0x4c)), r[1], r[2]))
    elif n == 'VSLPrepareCursorForHardwareCursor':
        ret = prepare(r[0], r[1], r[2])
    else:
        raise SystemExit('unexpected call of ' + n)
    uc.reg_write(UC_PPC_REG_3, ret & 0xffffffff)
mu.hook_add(UC_HOOK_CODE, hook, begin=MOCK, end=MOCK + 0x1000)
for at in range(0, len(code), 4):  # and each hypercall instruction
    if code[at:at + 4] == b'\x00\x00\x50\x43':
        mu.hook_add(UC_HOOK_CODE, hook, begin=C + at, end=C + at)
def call(tvaddr, *args):
    entry, toc = R(tvaddr), R(tvaddr + 4)
    for k, a in enumerate(args): mu.reg_write(UC_PPC_REG_3 + k, a)
    mu.reg_write(UC_PPC_REG_2, toc); mu.reg_write(UC_PPC_REG_1, STACK + 0x80000); mu.reg_write(UC_PPC_REG_LR, S)
    mu.mem_write(S, struct.pack('>I', 0x48000000))  # b . : stop there
    mu.emu_start(entry, S)
    v = mu.reg_read(UC_PPC_REG_3)
    return v - (1 << 32) if v >> 31 else v
PB, P = M + 0x100, M + 0x200  # a parameter block (csCode at 0x1a, csParam at 0x1c) and its record
def request(code, cs, record=b'', kind=1, cid=77):
    """One control (4) or status (5) request. Not immediate: the result is what IOCommandIsComplete got."""
    mu.mem_write(P, bytes(64)); mu.mem_write(P, record); W16(PB + 0x1a, cs); W(PB + 0x1c, P)
    log.clear(); r = call(D, 0, cid, PB, code, kind)
    done = [e for e in log if e[0] == 'complete']
    if kind == 4:
        assert not done, 'an immediate request must not be completed'
        return r
    assert done == [('complete', cid, done[0][2])] and r == 0, (done, r)
    return done[0][2]
control = lambda cs, record=b'', **k: request(4, cs, record, **k)
status = lambda cs, record=b'', **k: request(5, cs, record, **k)

info = M; mu.mem_write(info, struct.pack('>H4I', 0xffcd, 0x11, 0x22, 0x33, 0x44))  # DriverInitInfo: refNum, RegEntryID
log.clear(); assert call(D, 0, 5, info, 7, 1) == 0 and log == [('complete', 5, 0)], log
log.clear(); assert call(D, 0, 6, PB, 0, 1) == 0
print('open:', log)
task = [e for e in log if e[0] == 'instime'][0][1]
assert log == [('mode', 984, 616, 8), ('mode', 984, 616, 32), ('gamma',), ('vnew', 0x11, '0x76626c20'), ('instime', task), ('prime', task, -16626),
               ('complete', 6, 0)], log
assert engine['gamma'] == tuple(i * 0x010101 for i in range(256))
rd = R(task + 6); descriptor = bytes(mu.mem_read(rd, 32)); tick = R(rd + 20)
assert bytes(mu.mem_read(task, 4)) == b'eada'
# Apple's own descriptor of its frame buffer driver's task, but for the TVector's address
assert descriptor == bytes.fromhex('aafe0700 00000000 00000000 0000b802 00010004') + struct.pack('>I', tick) + bytes(8)
assert R(tick + 4) == D and C < R(tick) < C + len(code)
log.clear(); call(tick, task); assert log == [('vdo', '0x5151'), ('prime', task, -16626)], log
assert control(7, b'\x01') == 0 and status(7) == 0 and mu.mem_read(P, 1) == b'\x01'
log.clear(); call(tick, task); assert log == [('prime', task, -16626)], 'VBL off: the task goes on, the service does not run'
assert control(7, b'\x00') == 0
log.clear(); assert call(D, 0, 7, PB, 0, 1) == 0 and log == [('complete', 7, 0)], 'a second open installs nothing'

# what the system asks first, some of it at interrupt level (immediate)
assert status(10, kind=4) == 0
assert struct.unpack('>HIHI', mu.mem_read(P, 12)) == (130, 100, 0, FB + SCREEN_AT), 'the engine\'s base, not "address"'
assert status(2) == 0 and R16(P) == 130 and R(P + 8) == FB + SCREEN_AT
assert status(4, struct.pack('>H', 128)) == 0 and R16(P + 6) == 1 and status(4, struct.pack('>H', 131)) == -50
assert status(5) == 0 and R(P + 8) == FB + SCREEN_AT
assert status(12) == 0 and struct.unpack('>HBBI', mu.mem_read(P, 8)) == (1, 0, 0, 0x47)
assert status(16) == 0 and struct.unpack('>HI', mu.mem_read(P, 6)) == (130, 100)
modes = {}; prev = 0xfffffffe
while True:
    assert status(17, struct.pack('>I', prev)) == 0
    prev = R(P + 4)
    if prev == 0xfffffffd: break
    modes[prev] = (R(P + 8), R(P + 12)); assert R16(P + 20) == 130 and R(P + 16) == 0 and len(modes) < 30
print('modes:', modes)
assert modes == {100: (984, 616), 101: (640, 480), 102: (800, 600), 103: (1024, 768), 106: (1280, 800), 107: (1440, 900),
                 111: (1280, 720), 112: (1360, 768), 118: (1472, 924)}
assert status(17, struct.pack('>I', 0)) == 0 and (R(P + 4), R(P + 8), R(P + 12)) == (100, 984, 616), 'the current mode'
assert status(17, struct.pack('>I', 105)) == -50, 'a mode that is not offered'
VP = M + 0x300
for mode, (w, h) in modes.items():
    assert status(13, struct.pack('>I', mode)) == 0 and (R(P + 8), R(P + 16)) == (0x6465636c, 7 if mode == 100 else 3)
    for depth, bits in ((128, 8), (129, 16), (130, 32)):
        assert status(18, struct.pack('>IHI', mode, depth, VP)) == 0
        row = 984 * 4 if (mode, bits) == (100, 32) else (w * bits // 8 + 255) // 256 * 256
        vp = struct.unpack('>IH4HHHIIIHHHHI', mu.mem_read(VP, 42))
        assert vp == (0 if bits == 32 else VRAM, row, 0, 0, h, w, 0, 0, 0, 72 << 16, 72 << 16, 0 if bits == 8 else 16, bits, 1 if bits == 8 else 3,
                      5 if bits == 16 else 8, 0), vp
        assert (R(P + 10), R(P + 14)) == (1, 0 if bits == 8 else 2), 'one page; clutType or directType'
assert status(18, struct.pack('>IHI', 100, 131, VP)) == -50 and status(18, struct.pack('>IHI', 119, 130, VP)) == -50

# mode and depth switches: the Mac's screen in 32 bits, then 640x480 in 8 bits (the other aperture)
assert control(10, struct.pack('>HIH', 130, 118, 0)) == 0 and ('mode', 1472, 924, 32) in log and R(P + 8) == FB + SCREEN_AT
assert status(17, struct.pack('>I', 0)) == 0 and (R(P + 4), R(P + 8), R(P + 12)) == (118, 1472, 924), 'the current mode'
assert control(5) == 0  # gray page: 1472 pixels a row of 5888 bytes
px = lambda x, y: R(FB + SCREEN_AT + y * 5888 + 4 * x)
assert [px(0, 0), px(1, 0), px(0, 1), px(1471, 923), px(1470, 923)] == [0, 0xffffffff, 0xffffffff, 0, 0xffffffff]
assert control(3, struct.pack('>IHH', VP, 0, 0)) == -17, 'cscSetEntries is for indexed depths'
assert control(8, struct.pack('>IHH', VP, 0, 0)) == 0
assert control(10, struct.pack('>HIH', 128, 101, 1)) == -50, 'page 1'
assert control(10, struct.pack('>HIH', 128, 105, 0)) == -50, '1600x1200 does not fit'
assert control(10, struct.pack('>HIH', 128, 101, 0)) == 0 and ('mode', 640, 480, 8) in log
base8 = FB + SCREEN_AT + VRAM  # every base address reported is the current framebuffer's
assert R(P + 8) == base8 and status(10) == 0 and struct.unpack('>HIHI', mu.mem_read(P, 12)) == (128, 101, 0, base8)
assert status(2) == 0 and R(P + 8) == base8 and status(5) == 0 and R(P + 8) == base8
for depth, offset in ((128, 0), (129, 0), (130, -VRAM)):  # InitGDevice: this base plus vpBaseOffset of the depth to come
    assert status(18, struct.pack('>IHI', 101, depth, VP)) == 0 and struct.unpack('>i', mu.mem_read(VP, 4))[0] == offset
mu.mem_write(VP, b''.join(struct.pack('>4H', 0, (255 - i) * 257, i * 257, 0x8080) for i in range(256)))
assert control(3, struct.pack('>IHH', VP, 0, 255)) == 0 and engine['palette'][3] == 0xfc0380, hex(engine['palette'][3])
mu.mem_write(VP, struct.pack('>4H', 7, 0x1111, 0x2222, 0x3333))
assert control(3, struct.pack('>IHH', VP, 0xffff, 0)) == 0 and engine['palette'][7] == 0x112233, 'by value'
mu.mem_write(VP, bytes(16)); assert status(3, struct.pack('>IHH', VP, 6, 1)) == 0
assert struct.unpack('>8H', mu.mem_read(VP, 16)) == (0, 0xf9f9, 0x0606, 0x8080, 0, 0x1111, 0x2222, 0x3333)
assert control(8, struct.pack('>IHH', VP, 0, 0)) == -17, 'cscDirectSetEntries is for direct depths'
assert control(5) == 0 and bytes(mu.mem_read(base8, 3)) == b'\0\xff\0'
assert bytes(mu.mem_read(base8 + 479 * 768 + 638, 2)) == b'\xff\0', '640 pixels a row of 768 bytes'
assert control(2, struct.pack('>H', 129)) == 0 and ('mode', 640, 480, 16) in log, 'cscSetMode: the depth of this mode'
assert control(5) == 0 and (R16(base8), R16(base8 + 2), R16(base8 + 1280)) == (0, 0xffff, 0xffff)
assert control(6, b'\x01') == 0 and mu.mem_read(P, 1) == b'\0', 'no luminance mapping in a direct depth'
assert control(16, struct.pack('>HI', 129, 101)) == 0 and status(16) == 0 and struct.unpack('>HI', mu.mem_read(P, 6)) == (129, 101)

# gamma: a table of one channel and 16-bit entries
G = M + 0x1000
mu.mem_write(G, struct.pack('>6H', 0, 0, 0, 1, 256, 16) + b''.join(struct.pack('>H', (255 - i) * 257) for i in range(256)))
assert control(4, struct.pack('>I', G)) == 0 and engine['gamma'][1] == 0xfefefe and engine['gamma'][255] == 0
assert status(8) == 0 and bytes(mu.mem_read(R(P), 14)) == struct.pack('>6H', 0, 0, 0, 3, 256, 8) + b'\xff\xfe'
assert control(4, struct.pack('>I', 0)) == 0 and engine['gamma'][200] == 0xc8c8c8, 'no table: linear'
assert status(20, struct.pack('>I', 0xfffffffe)) == 0 and R(P + 4) == 0xfffffffd

# the hardware cursor: an arrow of two colours, an inverting and a transparent pixel; then one of 3 colours
assert status(22) == 0 and R(P) == 1
assert status(23) == 0 and R(P + 12) == 0
cursor.update(w=16, h=16, colours=[(255, 255, 255), (0, 0, 0)], pixels=[1, 0, 'T', 'X'] + ['T'] * 252)
assert control(22, struct.pack('>I', 0xc0ffee)) == 0
assert ('prepare', 64, 64, 32, 256, 5, '0x0', '0xffffff') in log and ('image', 16, 16) in log, log
assert engine['cursor'][2][:5] == (0xff000000, 0xffffffff, 0, 0x00ffffff, 0), [hex(x) for x in engine['cursor'][2][:5]]
cursor.update(colours=[(1, 2, 3), (4, 5, 6), (250, 128, 7)], pixels=[2, 1, 0] + ['T'] * 253)
assert control(22, struct.pack('>I', 0xc0ffee)) == 0 and engine['cursor'][2][:3] == (0xfffa8007, 0xff040506, 0xff010203)
assert control(23, struct.pack('>iiI', -3, 20, 1), kind=4) == 0 and log == [('position', 0xfffffffd, 20, 1)]
assert status(23, kind=4) == 0 and struct.unpack('>iiII', mu.mem_read(P, 16)) == (-3, 20, 1, 1)
cursor.update(w=65)
assert control(22, struct.pack('>I', 0xc0ffee)) == -17 and ('image', 0, 0) in log, 'too wide: the system draws it'
assert status(23) == 0 and R(P + 12) == 0
cursor.update(w=16); assert control(22, struct.pack('>I', 0xc0ffee)) == 0 and status(23) == 0 and R(P + 12) == 1
assert control(10, struct.pack('>HIH', 130, 100, 0)) == 0 and status(23) == 0 and R(P + 12) == 0, 'set again after a switch'

# the rest: results are OSErr, power, sync and CLUT behaviour are kept
assert control(0) == -17 and control(9) == -17 and control(99) == -17 and control(1) == 0
assert status(9) == -18 and status(21) == -18 and status(27) == -18 and status(99) == -18
assert control(25, struct.pack('>I', 3)) == 0 and status(25) == 0 and R(P) == 3
assert control(29, struct.pack('>I', 1)) == 0 and status(29) == 0 and R(P) == 1
assert status(11, b'\xff') == 0 and mu.mem_read(P, 2) == b'\0\0'
assert control(11, b'\x07\x03') == 0 and status(11) == 0 and mu.mem_read(P, 1) == b'\x03'
# ATI's Resource Manager: the card in 4Ch bytes, as ATI's drivers give it; Control 80h and 84h are taken
assert status(0x80, struct.pack('>I', 0x4c)) == 0
r = struct.unpack('>19I', mu.mem_read(P, 0x4c))
assert struct.unpack('<I', mu.mem_read(MMIO + 0x148, 4))[0] == (FB + VRAM - 1) & 0xffff0000 | FB >> 16, 'MC_FB_LOCATION'
assert r == (0x4c, 1, FB, VRAM - 0x40_0000, 0, 0, FB, MMIO, 0, SCREEN_AT, FB + SCREEN_AT, 984 * 4, 32, 984, 616, 0, 0, 0x201,
             0x4966), [hex(x) for x in r]
assert status(0x80, struct.pack('>I', 0xc)) == 0 and R(P + 8) == FB and R(P + 0xc) == 0, 'a shorter record: only its words'
# after a mode change both routines get the record of the new mode, their refcon (84h: the index) and event 0, as
# ATI's drivers call them; without it ATI RAVE kept the old pitch (u731)
assert control(0x80, struct.pack('>II', tv['rmA'], 0x1234)) == 0
assert control(0x84, struct.pack('>5I', 0x14, tv['rmB'], 7, 0, 7)) == 0
assert control(10, struct.pack('>HIH', 129, 101, 0)) == 0
calls = [e for e in log if e[0] in ('rmA', 'rmB')]
want = (0x4c, 1, FB, VRAM - 0x40_0000, 0, 0, FB + VRAM, MMIO, 0, SCREEN_AT, FB + VRAM + SCREEN_AT, 1280, 16, 640, 480, 0, 0, 0x201, 0x4966)
assert calls == [('rmA', want, 0x1234, 0), ('rmB', want, 7, 0)], calls
assert control(0x80, struct.pack('>II', 0, 0)) == 0 and control(0x84, struct.pack('>5I', 0x14, 0, 7, 0, 7)) == 0
assert control(10, struct.pack('>HIH', 130, 100, 0)) == 0 and not [e for e in log if e[0] in ('rmA', 'rmB')], 'taken back'
assert control(0x84, struct.pack('>I', 0x10)) == -50 and status(0x81) == -18 and status(0xa1) == -18
log.clear(); assert call(D, 0, 9, PB, 6, 1) == 0 and log == [('complete', 9, -17)], 'kill I/O, as Apple\'s driver'
log.clear(); assert call(D, 0, 8, PB, 1, 1) == 0 and log == [('complete', 8, 0)]
log.clear(); call(tick, task); assert log == [('vdo', '0x5151')], 'closed: the task is not primed again'
log.clear(); assert call(D, 0, 8, PB, 0, 1) == 0 and log == [('prime', task, -16626), ('complete', 8, 0)], 'open again'
# a boot mode that is in the catalogue is listed once; without the Mac's screen the boot mode is the limit
def listed(screen):
    engine['screen'] = screen
    W(D + 20092, 0)  # struct Data's "opened": the next open is a first one again and asks the engine
    log.clear(); assert call(D, 0, 5, info, 9, 1) == 0 and call(D, 0, 6, PB, 0, 1) == 0 and ('mode', 1024, 768, 32) in log, log
    seen = []; prev = 0xfffffffe
    while True:
        assert status(17, struct.pack('>I', prev)) == 0
        prev = R(P + 4)
        if prev == 0xfffffffd: return seen
        seen.append((prev, R(P + 8), R(P + 12))); assert len(seen) < 30
props.update(linebytes=[4096], width=[1024], height=[768])
assert listed(HOST_SCREEN) == [(100, 1024, 768), (101, 640, 480), (102, 800, 600), (106, 1280, 800), (107, 1440, 900),
                               (111, 1280, 720), (112, 1360, 768), (118, 1472, 924)]
assert listed(0) == [(100, 1024, 768), (101, 640, 480), (102, 800, 600)]
assert listed(1) == [(100, 1024, 768), (101, 640, 480), (102, 800, 600)], 'an engine without the call answers 1'
print('PASS')
