/* SPDX-License-Identifier: GPL-2.0-or-later
 * The ATA disk beyond 28-bit addresses: IDENTIFY DEVICE with the 48-bit Address feature set and the full size, the
 * EXT commands (PIO, MULTIPLE, DMA, VERIFY) past sector 2^28, 16-bit counts and the HOB read-back - and a small disk,
 * which stays the 28-bit drive it was. The disk is a new sparse file of 200 GiB: it takes the few blocks written. */
#include "devices-test.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SECTORS 0x19000000ull /* 200 GiB */
#define FAR 0x10000005ull /* past 2^28: in 28 bits it would be sector 5 */

static uint8_t ram[0x60000];
static unsigned ar(PtAta *a, unsigned off) {
    uint8_t v;
    assert(!pt_ata_mmio(a, off, &v, 1, 0));
    return v;
}
static void await(PtAta *a, int drq) {
    for (unsigned k = 0; k < 100000; k++) {
        pt_ata_service(a);
        if (drq ? (a->status & 8) || (a->status & 1) : !a->busy && !a->queued)
            return;
        usleep(50);
    }
    assert(!"ATA completion timeout");
}
/* A 48-bit command as a host writes it: each register twice, the high-order byte first. */
static void ext(PtAta *a, unsigned cmd, unsigned count, uint64_t lba) {
    aw(a, 0x60, 0x40);
    aw(a, 0x20, (uint8_t)(count >> 8));
    aw(a, 0x30, (uint8_t)(lba >> 24));
    aw(a, 0x40, (uint8_t)(lba >> 32));
    aw(a, 0x50, (uint8_t)(lba >> 40));
    aw(a, 0x20, (uint8_t)count);
    aw(a, 0x30, (uint8_t)lba);
    aw(a, 0x40, (uint8_t)(lba >> 8));
    aw(a, 0x50, (uint8_t)(lba >> 16));
    aw(a, 0x70, (uint8_t)cmd);
}
/* A channel program for bytes of RAM at address, out of it or into it: descriptors of up to 32 KiB, then STOP. */
static void program(PtDma *d, unsigned address, unsigned bytes, int input) {
    unsigned at = 0x100;
    for (unsigned n; bytes; bytes -= n, address += n, at += 16) {
        n = bytes > 0x8000 ? 0x8000 : bytes;
        desc(ram, at, n, (input ? 0x2000 : 0) | (n == bytes ? 0x1030 : 0), address, 0);
    }
    desc(ram, at, 0, 0x7000, 0, 0);
    start(d, 0x100);
}
static void identify(PtAta *a, uint8_t id[512]) {
    aw(a, 0x70, 0xec);
    for (unsigned k = 0; k < 512; k += 2)
        assert(!pt_ata_mmio(a, 0, id + k, 2, 0));
}
static void pattern(uint8_t *p, unsigned n, unsigned seed) {
    for (unsigned i = 0; i < n; i++)
        p[i] = (uint8_t)((i + seed) * 2654435761u >> 9);
}
int main(void) {
    char path[] = "/tmp/pt-ata-lba48-XXXXXX", small_path[] = "/tmp/pt-ata-small-XXXXXX";
    int fd = mkstemp(path), small_fd = mkstemp(small_path);
    assert(fd >= 0 && small_fd >= 0 && !ftruncate(fd, (off_t)(SECTORS * 512)) && !ftruncate(small_fd, 1 << 20));
    static uint8_t out[300 * 512], in[300 * 512], id[512];
    PtBlock *b = pt_block_open(path, 1, NULL), *small = pt_block_open(small_path, 1, NULL);
    PtDma d;
    PtAta *a = calloc(1, sizeof *a);
    assert(b && small && a);
    pt_dma_init(&d, (PtRam){ram, sizeof ram, NULL}, NULL, NULL, NULL);

    /* A disk that fits 28 bits: no 48-bit feature set, its size in words 60-61, and the EXT commands are aborted. */
    pt_ata_init(a, small, &d, NULL, NULL);
    identify(a, id);
    assert(pt_read_le(id + 120, 4) == 2048 && !(pt_read_le(id + 166, 2) & 1 << 10) &&
           !(pt_read_le(id + 172, 2) & 1 << 10) && !pt_read_le(id + 200, 8));
    ext(a, 0x24, 1, 0);
    assert((a->status & 1) && a->error == 4);

    /* The large disk: 0FFFFFFFh in words 60-61, bit 10 of words 83 and 86, the sector count in words 100-103. */
    pt_ata_init(a, b, &d, NULL, NULL);
    identify(a, id);
    assert(pt_read_le(id + 120, 4) == 0x0fffffff && (pt_read_le(id + 166, 2) & 1 << 10) &&
           (pt_read_le(id + 172, 2) & 1 << 10) && pt_read_le(id + 200, 8) == SECTORS);
    assert((pt_read_le(id + 166, 2) & 0xc000) == 0x4000); /* word 83 is valid */

    /* HOB: the byte a register held before its last write, until the next register write. */
    ext(a, 0x42, 0x0102, 0x060504030201ull); /* past the end: an error, the registers stay */
    assert((a->status & 1) && a->error == 0x10);
    assert(ar(a, 0x20) == 2 && ar(a, 0x30) == 1 && ar(a, 0x40) == 2 && ar(a, 0x50) == 3);
    aw(a, 0x160, 0x80);
    assert(ar(a, 0x20) == 1 && ar(a, 0x30) == 4 && ar(a, 0x40) == 5 && ar(a, 0x50) == 6);
    aw(a, 0x10, 0);
    assert(ar(a, 0x20) == 2 && ar(a, 0x30) == 1);

    /* WRITE SECTORS EXT, two sectors past 2^28; they are in the file there, and sector 5 is untouched. */
    pattern(out, 1024, 1);
    ext(a, 0x34, 2, FAR);
    for (unsigned s = 0; s < 2; s++) {
        await(a, 1);
        assert((a->status & 0x89) == 8);
        for (unsigned k = 0; k < 512; k += 2)
            assert(!pt_ata_mmio(a, 0, out + s * 512 + k, 2, 1));
    }
    await(a, 0);
    assert(!(a->status & 1) && pread(fd, in, 1024, (off_t)(FAR * 512)) == 1024 && !memcmp(in, out, 1024));
    assert(pread(fd, in, 512, 5 * 512) == 512 && !in[0] && !memcmp(in, in + 1, 511));
    /* where the command ended: the next sector, in 48 bits, and no sector left */
    aw(a, 0x160, 0x80);
    assert(ar(a, 0x30) == 0x10 && !ar(a, 0x40) && !ar(a, 0x50) && !ar(a, 0x20));
    aw(a, 0x160, 0);
    assert(ar(a, 0x30) == 7 && !ar(a, 0x20) && ar(a, 0x60) == 0x40);

    /* READ SECTORS EXT reads them back; the 28-bit READ SECTORS of sector 5 reads zeros. */
    ext(a, 0x24, 2, FAR);
    for (unsigned s = 0; s < 2; s++) {
        await(a, 1);
        for (unsigned k = 0; k < 512; k += 2)
            assert(!pt_ata_mmio(a, 0, in + s * 512 + k, 2, 0));
    }
    assert(!memcmp(in, out, 1024) && !a->busy);
    ata_command(a, 0x20, 1, 5);
    await(a, 1);
    for (unsigned k = 0; k < 512; k += 2)
        assert(!pt_ata_mmio(a, 0, in + k, 2, 0));
    assert(!in[0] && !memcmp(in, in + 1, 511));

    /* Address bits 32-47 count: sector 2^32 + 5 is past the end, not sector 5. The last sector is there; the
     * one after it is not; a count of 0 is 65536 sectors. */
    ext(a, 0x24, 1, 0x100000005ull);
    assert((a->status & 1) && a->error == 0x10);
    ext(a, 0x42, 1, SECTORS - 1);
    assert(!(a->status & 1));
    ext(a, 0x42, 1, SECTORS);
    assert((a->status & 1) && a->error == 0x10);
    ext(a, 0x42, 0, SECTORS - 65536);
    assert(!(a->status & 1));
    ext(a, 0x42, 0, SECTORS - 65535);
    assert((a->status & 1) && a->error == 0x10);
    /* A command that crosses 2^24 sectors ends with the next address in all six bytes, the device register as it
     * was written (a 28-bit command keeps address bits 24-27 there). */
    ext(a, 0x42, 2, 0x11ffffffull);
    assert(!(a->status & 1) && ar(a, 0x30) == 1 && !ar(a, 0x40) && !ar(a, 0x50) && ar(a, 0x60) == 0x40);
    aw(a, 0x160, 0x80);
    assert(ar(a, 0x30) == 0x12 && !ar(a, 0x40) && !ar(a, 0x50));
    aw(a, 0x160, 0);

    /* WRITE DMA EXT and READ DMA EXT, 257 sectors (a count that needs its high byte) past 2^28, in two chunks. */
    pattern(ram + 0x1000, 257 * 512, 7);
    program(&d, 0x1000, 257 * 512, 0);
    ext(a, 0x35, 257, FAR + 100);
    await(a, 0);
    assert(!(a->status & 1) && pread(fd, in, 257 * 512, (off_t)((FAR + 100) * 512)) == 257 * 512 &&
           !memcmp(in, ram + 0x1000, 257 * 512));
    memset(ram + 0x21000, 0, 257 * 512);
    program(&d, 0x21000, 257 * 512, 1);
    ext(a, 0x25, 257, FAR + 100);
    await(a, 0);
    assert(!(a->status & 1) && !memcmp(ram + 0x21000, ram + 0x1000, 257 * 512));

    /* READ MULTIPLE EXT and WRITE MULTIPLE EXT: 16 sectors to a block after SET MULTIPLE MODE. */
    aw(a, 0x20, 16);
    aw(a, 0x70, 0xc6);
    assert(!(a->status & 1));
    pattern(out, 20 * 512, 3);
    ext(a, 0x39, 20, FAR + 1000);
    for (unsigned s = 0; s < 20; s += 16) {
        await(a, 1);
        for (unsigned k = 0; k < (s ? 4u : 16u) * 512; k += 2)
            assert(!pt_ata_mmio(a, 0, out + s * 512 + k, 2, 1));
    }
    await(a, 0);
    ext(a, 0x29, 20, FAR + 1000);
    for (unsigned s = 0; s < 20; s += 16) {
        await(a, 1);
        for (unsigned k = 0; k < (s ? 4u : 16u) * 512; k += 2)
            assert(!pt_ata_mmio(a, 0, in + s * 512 + k, 2, 0));
    }
    assert(!memcmp(in, out, 20 * 512) && !a->busy);

    /* The 28-bit commands still work on the large disk, below 2^28. */
    ata_command(a, 0x30, 1, 9);
    await(a, 1);
    for (unsigned k = 0; k < 512; k += 2)
        assert(!pt_ata_mmio(a, 0, out + k, 2, 1));
    await(a, 0);
    assert(pread(fd, in, 512, 9 * 512) == 512 && !memcmp(in, out, 512));

    assert(!pt_block_close(b) && !pt_block_close(small));
    free(a);
    assert(!close(fd) && !close(small_fd) && !unlink(path) && !unlink(small_path));
    puts("PASS: ATA LBA48: IDENTIFY words 60-61, 83, 86, 100-103; READ/WRITE SECTORS EXT, DMA EXT, MULTIPLE EXT and "
         "VERIFY EXT past sector 2^28; 16-bit counts; HOB; a small disk stays 28-bit");
}
