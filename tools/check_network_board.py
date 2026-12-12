#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the exact product PCI/BAR/I/O functions without HVF or a guest."""

from pathlib import Path
import re
import subprocess

r = Path(__file__).resolve().parents[1]
o = r / 'build/network'
o.mkdir(parents=True, exist_ok=True)
s = (r / 'src/firmware.c').read_text()
parts = [s[s.index('static PtVsa100 vsa_chip[2];'):s.index('static void vsa_present(uint64_t now);')]]
for name in [
    'pci_init',
    'relocate_bar',
    'voodoo_shows',
    'voodoo_move',
    'vsa_trace_new',
    'vsa_rec',
    'vsa_frame_hash',
    'vsa_rec_frames_check',
    'vsa_clock',
    'vsa_service',
    'vsa_call',
    'vsa_decode',
    'vsa_access',
    'pci_access',
    'radeon_configure',
    'isa_access',
    'network_access',
    'add_network_regions',
    'add_pci_io_region',
    'add_vsa_regions',
    'voodoo_access',
    'add_voodoo_region',
]:
    m = re.search(r'^static [^\n]*\b' + name + r'\([^;{}]*\)\s*\{', s, re.M)
    assert m, name
    end = s.index('{', m.start()) + 1
    depth = 1
    start = m.start()
    while depth:
        depth += (s[end] == '{') - (s[end] == '}')
        end += 1
    parts.append(s[start:end])
(o / 'network-board-functions.inc').write_text('\n'.join(parts) + '\n')
command = [
    'clang',
    '-std=c11',
    '-D_DARWIN_C_SOURCE',
    '-O1',
    '-g',
    '-Wall',
    '-Wextra',
    '-Werror',
    '-fsanitize=address,undefined',
    '-I' + str(r / 'include'),
    '-I' + str(r / 'src'),
    '-I' + str(o),
    str(r / 'tests/net-board.c'),
    str(r / 'src/net_rtl.c'),
    str(r / 'src/net_gem.c'),
    str(r / 'src/voodoo1.c'),
    str(r / 'src/vsa100.c'),
    str(r / 'src/vsa100_2d.c'),
    str(r / 'src/vsa100_3d.c'),
    str(r / 'src/vsa100_fifo.c'),
    str(r / 'src/vsa100_gpu.c'),
    str(r / 'src/vsa100_pair.c'),
    str(r / 'src/vsa100_pixel.c'),
    str(r / 'src/vsa100_texture.c'),
    str(r / 'src/platform.c'),
    str(r / 'src/board.c'),
    str(r / 'src/nvram.c'),
    '-pthread',
    '-o',
    str(o / 'test-board'),
]
subprocess.run(command, check=True)
run = subprocess.run([str(o / 'test-board')], text=True, capture_output=True)
print(run.stdout, end='')
print(run.stderr, end='')
run.check_returncode()
rejects = [line for line in run.stderr.splitlines() if line.startswith('voodoo5 reject:')]
expected = [
    'voodoo5 reject: chip=0 region=IO offset=000000b0 op=W origin=bar fn=0 bar=0 offset=000000b0 width=4 op=W data=01234567',
    'voodoo5 reject: chip=1 region=PCI offset=000000d8 op=R origin=config fn=1 offset=000000d8 width=4 op=R',
]
assert rejects == expected, rejects
print('PASS: two VSA rejections retain their chip, register, bus direction and original write data')

# Mutate the exact old failure: let network BARs overwrite Radeon config.
path = o / 'network-board-functions.inc'
saved = path.read_text()
assert 'if (bars[i].slot == 14)' in saved
try:
    path.write_text(saved.replace('if (bars[i].slot == 14)', 'if (1)'))
    bad = command.copy()
    bad[-1] = str(o / 'test-board-bad')
    subprocess.run(bad, check=True)
    result = subprocess.run([bad[-1]], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    assert result.returncode and '0x90000008' in result.stdout, result.stdout
    print('PASS: negative control rejects network BAR corruption of Radeon configuration')
finally:
    path.write_text(saved)

# A split physical I/O window must preserve its original PCI port offset.
try:
    assert '(void *)0x513' in saved
    path.write_text(saved.replace('(void *)0x513', 'NULL'))
    bad = command.copy()
    bad[-1] = str(o / 'test-board-bad-port')
    subprocess.run(bad, check=True)
    result = subprocess.run([bad[-1]], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    assert result.returncode and 'last_port==0x40' in ''.join(result.stdout.split()), result.stdout
    print('PASS: negative control rejects a shifted G5 PCI port aperture')
finally:
    path.write_text(saved)

# A doubleword access must step to the next word of the card's aperture.
try:
    pattern = 'bus.regions[vsa_region].base + offset + k'
    assert saved.count(pattern) == 1
    path.write_text(saved.replace(pattern, 'bus.regions[vsa_region].base + offset'))
    bad = command.copy()
    bad[-1] = str(o / 'test-board-bad-vsa-word')
    subprocess.run(bad, check=True)
    result = subprocess.run([bad[-1]], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    assert result.returncode and '0x67452301' in result.stdout, result.stdout
    print('PASS: negative control rejects both doubleword lanes routed to one VSA address')
finally:
    path.write_text(saved)
