# Firmware

`openbios/` is Ptolemy's fork of [OpenBIOS](https://github.com/openbios/openbios), the free implementation of
IEEE 1275 Open Firmware, licensed GPL-2.0. The fork starts from upstream commit
`e5ac46dd24e6216c36aa80462af25457e7029440` (29 June 2026). Ptolemy is not affiliated with the OpenBIOS project.

## Changes from upstream

| File | Change |
|---|---|
| `Makefile.target`, `config/scripts/ptolemy-build-date.py` | The banner's build date comes from `SOURCE_DATE_EPOCH`, so builds are reproducible |
| `arch/ppc/qemu/init.c` | The board signature `PTOL`; a 1.25 GiB PCI memory window (the Radeon's 256 MiB VRAM BAR fits); the 7447A's L2 cache node; `altivec` and `data-streams` on the G4 cpu node, as Apple's firmware has them (Classic compares them with Gestalt) |
| `arch/ppc/qemu/init.c` | A second G4's cpu node (`reg` 1, `state` `stopped`) when the board reports two CPUs (`FW_CFG_NB_CPUS`); with one, the tree is as before |
| `drivers/macio.c` | The Screamer sound node Tiger's audio driver expects |
| `drivers/pmu.c` | The VIA handshake is left as Apple's firmware leaves it before the OS starts |
| `drivers/pci.c` | The RTL8139 Ethernet node is marked `built-in`, as Apple's firmware marks on-board Ethernet: Mac OS X makes it the primary interface, which Time Machine needs |
| `drivers/ide.c`, `drivers/ide.h`, `config/examples/ppc_config.xml` | Disks past 28-bit addresses (more than 137 GB): `CONFIG_IDE_LBA48` is on, the size comes from IDENTIFY DEVICE words 100–103, a 48-bit read is written to the drive once, as its tasklet (upstream wrote the task file a second time after it), and the `keylargo-ata` node has the `lba-48` property, without which Mac OS X's driver for it stays with 28 bits |
| `drivers/pci.c`, `drivers/pci_database.c` | The Radeon 9700 (`1002:4e44`, `ATY,R300`) gets the boot display FCode below |
| `drivers/ptolemy-radeon.fs`, `drivers/build.xml`, `arch/ppc/build.xml`, `arch/ppc/ppc.fs` | Boot display FCode for the Radeon model: a linear 32-bit framebuffer set up by the host, and the ATI identity properties Tiger's Radeon driver reads |
| `forth/admin/banner.fs` | The banner names the fork |
| `arch/ppc/qemu/init.c`, `forth/system/ciface.fs` | The start-up log names the fork, PtolemyBIOS (attribution kept); the client interface's `milliseconds` is defined once (the C one in `methods.c`), so the start no longer prints "milliseconds isn't unique" |
| `arch/ppc/qemu/init.c`, `arch/ppc/qemu/ofmem.c`, `drivers/macio.c`, `drivers/pci.c`, `libopenbios/bindings.c` | An experimental PowerPC 970MP/U3 board description for future G5 work; unused by Ptolemy 1.0 beta 3, which runs G3/G4 Macs only |
| `arch/build.xml`; 389 files removed | Reduced to what the PowerPC build reads: the other architectures (`arch/` and `include/arch/`), the other PowerPC boards, documentation, utilities and the drivers, file systems and Forth sources no PowerPC configuration builds. `arch/build.xml` includes `ppc` only. The ROM is byte for byte the same as before (every object of the build is) |

## Building the ROM

On Linux (tested on Ubuntu 24.04 with `powerpc-linux-gnu-gcc` 13.3.0, `toke` 1.0.2 from fcode-utils and `xsltproc`
with libxml 2.9.14):

```sh
sudo apt install gcc-powerpc-linux-gnu fcode-utils xsltproc make python3
cd firmware/openbios
config/scripts/switch-arch ppc
SOURCE_DATE_EPOCH=1792972800 make
```

The ROM is `obj-ppc/openbios-qemu.elf`. With that epoch and toolchain its SHA-256 is
`6fd4f3bf753324de355a465c87a9435548585be373b0d6f10d475d79cccaea91`, the ROM of Ptolemy 1.0 beta 3. Beta 2 carried
`288c1874bc849d5cad6c19ccc7ef4671582a79a1c26e445a44cecccd4f1c95a8`; beta 1 carried
`cf9e57a70b6c9df10a4019d5d5df64e537fa157fa88bd26fb041b6db73229bda`, before the cpu node's AltiVec properties.
The engine loads it with `--rom`; Ptolemy.app carries it as `openbios-ppc`.
