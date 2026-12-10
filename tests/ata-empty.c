/* SPDX-License-Identifier: GPL-2.0-or-later
 * An ATA channel without a drive is a floating bus, not a disk that never answers: every task file register reads 7Fh
 * (DD7 pulled down at the host, the other lines high), nothing written is read back, a reset leaves no signature, a
 * command raises no interrupt and no BSY. With the CD-ROM drive on the cable the packet device's signature and its
 * abort of IDENTIFY DEVICE stay. MacTest Pro waited for ever on IDENTIFY DEVICE to the disk signature the empty channel
 * had (u758zzg1f). */
#include "devices-test.h"
#include "atapi.h"
#include <stdio.h>

static unsigned interrupts;
static void line(void *opaque, int level) {
    (void)opaque;
    interrupts += level != 0;
}
static unsigned ar(PtAta *a, unsigned off) {
    uint8_t v;
    assert(!pt_ata_mmio(a, off, &v, 1, 0));
    return v;
}
int main(void) {
    static uint8_t ram[4096];
    static PtAta a;
    static PtDma d;
    static PtScsi cd;
    pt_dma_init(&d, (PtRam){ram, sizeof ram, NULL}, NULL, NULL, NULL);
    pt_ata_init(&a, NULL, &d, line, NULL);
    for (int pass = 0; pass < 2; pass++) { /* as it comes up, and after a software reset */
        for (unsigned reg = 1; reg <= 7; reg++)
            assert(ar(&a, reg * 16) == 0x7f);
        assert(ar(&a, 0x160) == 0x7f); /* alternate status: BSY clear at once, no DRDY/DSC signature of a disk */
        uint8_t word[2];
        assert(!pt_ata_mmio(&a, 0, word, 2, 0) && word[0] == 0x7f && word[1] == 0x7f);
        aw(&a, 0x20, 0x55); /* the presence test of a driver: two registers, two patterns */
        aw(&a, 0x30, 0xaa);
        assert(ar(&a, 0x20) != 0x55 && ar(&a, 0x30) != 0xaa);
        aw(&a, 0x60, 0xa0);
        aw(&a, 0x70, 0xec); /* IDENTIFY DEVICE to nobody */
        for (int k = 0; k < 100; k++)
            pt_ata_service(&a);
        assert(ar(&a, 0x70) == 0x7f && !(ar(&a, 0x160) & 0x80) && !interrupts && !a.pending);
        aw(&a, 0x60, 0xb0); /* device 1 of nothing is nothing as well */
        assert(ar(&a, 0x70) == 0x7f);
        aw(&a, 0x160, 4); /* SRST */
        aw(&a, 0x160, 0);
    }
    pt_scsi_init(&cd, 1);
    pt_atapi_bind(&a, &cd); /* the CD-ROM drive alone on the cable */
    aw(&a, 0x60, 0xa0);
    assert(ar(&a, 0x20) == 1 && ar(&a, 0x30) == 1 && ar(&a, 0x40) == 0x14 && ar(&a, 0x50) == 0xeb);
    aw(&a, 0x70, 0xec);
    assert((ar(&a, 0x160) & 0x81) == 1 && ar(&a, 0x10) == 4 && ar(&a, 0x40) == 0x14 && ar(&a, 0x50) == 0xeb);
    assert(interrupts == 1); /* the abort is signalled */
    printf("PASS ATA: an empty channel floats (7Fh, no read-back, no signature, no interrupt); "
           "the packet device stays\n");
    return 0;
}
