#!/usr/bin/env python3
"""check-two-cards.py CONSOLE... - the PCI layout a run ended with, from the engine's console (stderr).

For a machine with the Radeon and the Voodoo5 on the bus (--voodoo5-second) Open Firmware and Mac OS place both cards'
BARs; the engine prints them when it stops ("radeon: BAR0 ...", "voodoo5: command ..."). A console passes when
  - the run reached those lines for every card its arguments name (a start-up fatal leaves none: u758zzm8g),
  - no BAR was rejected, the Voodoo5 saw no unknown access and both its functions decode memory,
  - every BAR lies in the PCI window 0x80000000-0xd0000000 and no two of them meet,
  - the Voodoo5's frame buffers share no 256 MiB quarter with the Radeon's aperture: 3dfx's 2D accelerator tells its
    own pixel maps by the top four address bits.
Sizes: the Radeon's aperture is twice --vram-mb (256 without it), its registers 64 KiB; the Voodoo5's BAR0 32 MiB and
BAR1 128 MiB a function, as its Mac driver leaves pciInit0. Exit 0: every console passes."""
import re
import sys

WINDOW = (0x80000000, 0xD0000000)


def check(text):
    bad = []
    args = (re.search(r'^ptolemy config: .* args: (.*)$', text, re.M) or [None, ''])[1].split()
    want_v5 = '--voodoo5' in args
    want_radeon = not want_v5 or '--voodoo5-second' in args
    vram = int(args[args.index('--vram-mb') + 1]) if '--vram-mb' in args[:-1] else 256
    spans = []  # (name, base, size)
    radeon = re.search(r'^radeon: BAR0 ([0-9a-f]{8}) BAR2 ([0-9a-f]{8})', text, re.M)
    v5 = re.search(r'^voodoo5: command (\w+)/(\w+), BAR0 (\w+)/(\w+), BAR1 (\w+)/(\w+), .*unknown accesses (\d+)', text, re.M)
    if want_radeon:
        if not radeon:
            bad.append('no "radeon: BAR0" line: the run did not reach its end with the Radeon on the bus')
        else:
            spans += [('radeon aperture', int(radeon[1], 16), 2 * vram << 20), ('radeon registers', int(radeon[2], 16), 0x10000)]
    if want_v5:
        if not v5:
            bad.append('no "voodoo5: command" line: the run did not reach its end with the Voodoo5 on the bus')
        else:
            if not all(int(c, 16) & 2 for c in v5.group(1, 2)):
                bad.append(f'a Voodoo5 function does not decode memory (command {v5[1]}/{v5[2]})')
            if v5[7] != '0':
                bad.append(f'Voodoo5 unknown accesses: {v5[7]}')
            for f in range(2):
                spans += [(f'voodoo5 fn {f} BAR0', int(v5[3 + f], 16) & ~15, 32 << 20), (f'voodoo5 fn {f} BAR1', int(v5[5 + f], 16) & ~15, 128 << 20)]
    if 'Rejected PCI BAR' in text:
        bad.append('a BAR assignment was rejected')
    for i, (name, base, size) in enumerate(spans):
        if base < WINDOW[0] or base + size > WINDOW[1]:
            bad.append(f'{name} {base:08x}+{size:x} is outside the PCI window')
        for other, b, s in spans[i + 1:]:
            if base < b + s and b < base + size:
                bad.append(f'{name} {base:08x}+{size:x} meets {other} {b:08x}+{s:x}')
    quarters = {q for name, base, size in spans if name == 'radeon aperture' for q in range(base >> 28, (base + size - 1 >> 28) + 1)}
    for name, base, size in spans:
        if name.endswith('BAR1') and quarters & set(range(base >> 28, (base + size - 1 >> 28) + 1)):
            bad.append(f'{name} {base:08x} shares a 256 MiB quarter with the Radeon aperture')
    return bad, ', '.join(f'{n} {b:08x}' for n, b, s in spans)


if __name__ == '__main__':
    failed = 0
    for path in sys.argv[1:]:
        bad, seen = check(open(path, errors='replace').read())
        failed += bool(bad)
        print(f'{path}: {"FAIL" if bad else "PASS"} ({seen or "no BARs"})')
        for line in bad:
            print('  ' + line)
    sys.exit(1 if failed or len(sys.argv) < 2 else 0)
