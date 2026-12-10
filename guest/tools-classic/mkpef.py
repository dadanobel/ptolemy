#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Builds Ptolemy Tools Classic from the linked object: a PEF container from its .text and .data, a Mixed Mode
routine descriptor in front of it, and that as resource 'INIT' 128 (system heap, locked) of a resource fork.

  mkpef.py tools.elf OUT.rsrc [OUT.pef]

The object is big-endian PowerPC ELF without relocations: tools.S computes every offset itself, and build.sh links it
with agent.c with both sections at address 0, so the C code's addresses of data labels are their offsets. Nothing but
code may come from the C file (no literals, no variables): any other section with contents stops the build. The labels of .data
say what the Code Fragment Manager has to fill in: imp_NAME a word for InterfaceLib's NAME, tv_NAME a transition
vector (code address, data address; tv_main is the fragment's main symbol), ptr_NAME a word that holds an address in
.data. The container is laid out as Apple's own PowerPC extensions on the Mac OS 9.2.2 CD are: code, data and loader
sections, one imported library, relocations of the data section only, no exports.
After writing, the script loads its own output the way the loader would and checks every word it relocated."""
import struct, sys

LIBRARY = b'InterfaceLib'


def elf(path):
    b = open(path, 'rb').read()
    assert b[:6] == b'\x7fELF\x01\x02' and struct.unpack_from('>H', b, 18)[0] == 20, 'not a 32-bit big-endian PowerPC object'
    shoff, = struct.unpack_from('>I', b, 32)
    shentsize, shnum, shstr = struct.unpack_from('>HHH', b, 46)
    sh = [struct.unpack_from('>10I', b, shoff + i * shentsize) for i in range(shnum)]
    name = lambda table, o: b[sh[table][4] + o:b.index(b'\0', sh[table][4] + o)].decode()
    index = {name(shstr, s[0]): i for i, s in enumerate(sh)}
    assert '.rela.text' not in index and '.rela.data' not in index, 'the object has relocations'
    for n, i in index.items():  # SHF_ALLOC sections other than the two would be lost: literals, variables
        assert n in ('.text', '.data') or not (sh[i][2] & 2 and sh[i][5]), 'section %s has contents' % n
    assert sh[index['.text']][3] == 0 and sh[index['.data']][3] == 0, 'both sections are linked at 0'
    body = lambda n: b[sh[index[n]][4]:sh[index[n]][4] + sh[index[n]][5]]
    symtab = sh[index['.symtab']]
    symbols = {}
    for i in range(symtab[5] // 16):
        st_name, value, size, info, other, shndx = struct.unpack_from('>IIIBBH', b, symtab[4] + 16 * i)
        if shndx == index['.data']:
            symbols[name(symtab[6], st_name)] = value
    return body('.text'), body('.data'), symbols


def relocations(symbols):
    """(offset, kind, import name) in address order: I an import, T a transition vector, D a data address."""
    items = []
    for n, at in symbols.items():
        if n.startswith('imp_'):
            items.append((at, 'I', n[4:]))
        elif n.startswith('tv_'):
            items.append((at, 'T', None))
        elif n.startswith('ptr_'):
            items.append((at, 'D', None))
    return sorted(items)


def instructions(items):
    words, at, k = [0x6401], 0, 0  # the data section is section 1
    size = {'I': 4, 'T': 8, 'D': 4}
    op = {'I': 0x4a00, 'T': 0x4600, 'D': 0x4200}  # RelocImportRun, RelocTVector8, RelocBySectD: run length - 1
    while k < len(items):
        offset, kind, _ = items[k]
        assert offset >= at and not offset & 3, 'relocated words overlap or are not aligned'
        while offset > at:  # RelocIncrPosition: up to 4096 bytes
            step = min(offset - at, 4096)
            words.append(0x8000 | (step - 1))
            at += step
        run = 1
        while k + run < len(items) and items[k + run][1] == kind and items[k + run][0] == offset + run * size[kind]:
            run += 1
        words.append(op[kind] | (run - 1))
        at += run * size[kind]
        k += run
    return words


def container(text, data, symbols):
    items = relocations(symbols)
    imports = [n for _, kind, n in items if kind == 'I']
    words = instructions(items)
    strings, offsets = bytearray(), []
    for s in [LIBRARY] + [n.encode() for n in imports]:
        offsets.append(len(strings))
        strings += s + b'\0'
    strings += bytes(-len(strings) % 4)
    library = struct.pack('>IIIIIBBH', offsets[0], 0, 0, len(imports), 0, 0, 0, 0)
    table = b''.join(struct.pack('>I', 2 << 24 | o) for o in offsets[1:])  # class 2: a transition vector
    header = struct.pack('>HHII', 1, 0, len(words), 0)
    relo = 56 + len(library) + len(table) + len(header)
    stro = relo + 2 * len(words)
    stro += stro % 4 and 2  # the strings start on a word
    hasho = stro + len(strings)
    loader = struct.pack('>iIiIiIIIIIIIII', 1, symbols['tv_main'], -1, 0, -1, 0, 1, len(imports), 1, relo, stro, hasho, 0, 0)
    loader += library + table + header + struct.pack('>%dH' % len(words), *words)
    loader += bytes(stro - len(loader)) + strings + bytes(4)  # one empty hash slot
    out = bytearray(struct.pack('>4s4s4sIIIIIHHI', b'Joy!', b'peff', b'pwpc', 1, 0, 0, 0, 0, 3, 2, 0))
    place = 40 + 3 * 28
    sections = []
    for body, kind, align, total in ((text, 0, 2, len(text)), (data, 1, 3, len(data)), (loader, 4, 0, 0)):
        place += -place % 16
        out += struct.pack('>iIIIIIBBBB', -1, 0, total, total, len(body), place, kind, 1, align, 0)
        sections.append((place, body))
        place += len(body)
    for at, body in sections:
        out += bytes(at - len(out)) + body
    return bytes(out), items, imports


def load(pef, code_at=0x10000000, data_at=0x20000000, import_at=0x30000000):
    """The loader's work on the container, written from the format alone (not from container()): the relocated data."""
    assert pef[:12] == b'Joy!peffpwpc'
    sec = [struct.unpack_from('>iIIIIIBBBB', pef, 40 + 28 * k) for k in range(struct.unpack_from('>H', pef, 32)[0])]
    part = lambda s: pef[s[5]:s[5] + s[4]]
    code, data, loader = part(sec[0]), bytearray(part(sec[1])), part(sec[2])
    main_section, main_offset, _, _, _, _, nlib, nsym, nrel, relo, stro, _, _, _ = struct.unpack_from('>iIiIiIIIIIIIII', loader, 0)
    cstr = lambda o: loader[stro + o:loader.index(b'\0', stro + o)].decode()
    names = [cstr(struct.unpack_from('>I', loader, 56 + 24 * nlib + 4 * k)[0] & 0xffffff) for k in range(nsym)]
    section, _, count, first = struct.unpack_from('>HHII', loader, 56 + 24 * nlib + 4 * nsym)
    assert nrel == 1 and section == 1 and main_section == 1
    at = imp = 0
    add = lambda o, v: struct.pack_into('>I', data, o, (struct.unpack_from('>I', data, o)[0] + v) & 0xffffffff)
    for w in struct.unpack_from('>%dH' % count, loader, relo + first):
        n = (w & 0x1ff) + 1
        if w >> 9 == 0x32:
            assert w & 0x1ff == 1
        elif w >> 12 == 8:
            at += (w & 0xfff) + 1
        elif w >> 9 == 0x25:
            for _ in range(n):
                add(at, import_at + 8 * imp)
                at, imp = at + 4, imp + 1
        elif w >> 9 == 0x23:
            for _ in range(n):
                add(at, code_at), add(at + 4, data_at)
                at += 8
        elif w >> 9 == 0x21:
            for _ in range(n):
                add(at, data_at)
                at += 4
        else:
            raise ValueError('relocation %04x' % w)
    return code, bytes(data), names, main_offset


def check(pef, text, data, symbols):
    code, loaded, names, main = load(pef)
    word = lambda b, o: struct.unpack_from('>I', b, o)[0]
    assert code == text and main == symbols['tv_main'] and len(loaded) == len(data)
    touched, k = set(), 0
    for at, kind, name in relocations(symbols):
        if kind == 'I':
            assert names[k] == name and word(loaded, at) == 0x30000000 + 8 * k, name
            k += 1
        elif kind == 'T':
            assert word(loaded, at) == 0x10000000 + word(data, at) < 0x10000000 + len(text), 'vector outside the code'
            assert word(loaded, at + 4) == 0x20000000
            touched.add(at + 4)
        else:
            assert word(loaded, at) == 0x20000000 + word(data, at) < 0x20000000 + len(data)
        touched.add(at)
    assert all(loaded[o:o + 4] == data[o:o + 4] for o in range(0, len(data), 4) if o not in touched), 'a stray relocation'
    return len(names)


def resource(pef):
    """'INIT' 128: the routine descriptor (procedure information 0: pascal, no parameters; PowerPC; flags 7: the
    container follows at offset 32, is to be prepared, and is native) and the container."""
    return struct.pack('>HBBIBBh', 0xaafe, 7, 0, 0, 0, 0, 0) + struct.pack('>IBBHIII', 0, 0, 1, 7, 32, 0, 0) + pef


def fork(body, kind=b'INIT', number=128, attributes=0x50):
    data = struct.pack('>I', len(body)) + body
    types = struct.pack('>h4sHH', 0, kind, 0, 10) + struct.pack('>hhII', number, -1, attributes << 24, 0)
    resmap = bytes(24) + struct.pack('>HH', 28, 28 + len(types)) + types
    return struct.pack('>IIII', 256, 256 + len(data), len(data), len(resmap)) + bytes(240) + data + resmap


if __name__ == '__main__':
    text, data, symbols = elf(sys.argv[1])
    pef, items, imports = container(text, data, symbols)
    n = check(pef, text, data, symbols)
    open(sys.argv[2], 'wb').write(fork(resource(pef)))
    if len(sys.argv) > 3:
        open(sys.argv[3], 'wb').write(pef)
    print('code %d bytes, data %d, %d imports from %s, %d relocated places: checked' % (len(text), len(data), n, LIBRARY.decode(), len(items)))
