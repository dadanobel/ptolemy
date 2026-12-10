/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The ROM's ATA driver on a disk past 28-bit addresses. The build extracts the driver's own functions from the fork
 * (firmware/openbios/drivers/ide.c) into ata-lba48-rom.inc; its channel here is the ATA model, its disk a new sparse
 * file of 200 GiB. A 48-bit read is one command, written once, by LBA; the device's interrupt stays off. */
#include "devices-test.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
#include "ide.h"
_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "the data port's bytes are fields as they are");
#define __le16_to_cpu(x) (x)
#define __le32_to_cpu(x) (x)
#define __le64_to_cpu(x) (x)
#define CONFIG_IDE_LBA48 1 /* config/examples/ppc_config.xml: the build checks that it says so */
#define IDE_DPRINTF(...) \
    do {                 \
    } while (0)
#define udelay(us) usleep((us) > 100 ? 100 : (us))
static int ob_ide_atapi_request_sense(struct ide_drive *drive) {
    (void)drive;
    return 1;
}
#include "ata-lba48-rom.inc"

#define SECTORS 0x19000000ull /* 200 GiB */
#define FAR 0x10000005ull /* past 2^28 */

static PtAta *model;
static unsigned commands, last, masked, by_lba;
static unsigned char inb(struct ide_channel *chan, unsigned port) {
    uint8_t v;
    (void)chan;
    assert(port <= 8 && !pt_ata_mmio(model, port == IDEREG_CONTROL ? 0x160 : port * 16, &v, 1, 0));
    return v;
}
static void outb(struct ide_channel *chan, unsigned char v, unsigned port) {
    (void)chan;
    if (port == IDEREG_COMMAND) {
        commands++;
        last = v;
        masked = model->control & IDECON_NIEN;
        by_lba = model->select & IDEHEAD_LBA;
    }
    assert(port <= 8 && !pt_ata_mmio(model, port == IDEREG_CONTROL ? 0x160 : port * 16, &v, 1, 1));
}
static void insw(struct ide_channel *chan, unsigned port, unsigned char *to, unsigned words) {
    (void)chan;
    assert(port == IDEREG_DATA);
    for (unsigned i = 0; i < words; i++)
        assert(!pt_ata_mmio(model, 0, to + 2 * i, 2, 0));
}
int main(void) {
    char path[] = "/tmp/pt-ata-rom-XXXXXX", small_path[] = "/tmp/pt-ata-rom-small-XXXXXX";
    int fd = mkstemp(path), small_fd = mkstemp(small_path);
    assert(fd >= 0 && small_fd >= 0 && !ftruncate(fd, (off_t)(SECTORS * 512)) && !ftruncate(small_fd, 1 << 20));
    static uint8_t far[1024], low[300 * 512], got[300 * 512];
    for (unsigned i = 0; i < sizeof low; i++)
        low[i] = (uint8_t)(i * 2654435761u >> 9);
    for (unsigned i = 0; i < sizeof far; i++)
        far[i] = (uint8_t)(i * 40503u >> 5);
    assert(pwrite(fd, far, sizeof far, (off_t)(FAR * 512)) == sizeof far);
    assert(pwrite(fd, low, sizeof low, 1000 * 512) == sizeof low);
    PtBlock *b = pt_block_open(path, 0, NULL), *small = pt_block_open(small_path, 0, NULL);
    assert(b && small && (model = calloc(1, sizeof *model)));
    static struct ide_channel chan = {.obide_inb = inb, .obide_outb = outb, .obide_insw = insw};
    struct ide_drive *drive = &chan.drives[0];
    drive->channel = &chan; /* as the driver's initialisation and probe leave a disk */
    drive->bs = 512;
    drive->type = ide_type_ata;
    (void)ob_ide_atapi_request_sense(drive);

    /* The large disk: the driver takes the 48-bit feature set and the size from words 100-103. */
    pt_ata_init(model, b, NULL, NULL, NULL);
    assert(!ob_ide_identify_drive(drive));
    assert(drive->addressing == ide_lba48 && drive->sectors == SECTORS && drive->max_sectors == 65535);
    /* Past 2^28: READ SECTORS EXT, once. */
    commands = 0;
    assert(!ob_ide_read_ata(drive, FAR, got, 2) && commands == 1 && last == WIN_READ_EXT && masked && by_lba);
    assert(!memcmp(got, far, sizeof far));
    /* Below 2^28 but more sectors than a 28-bit command counts: READ SECTORS EXT too. */
    commands = 0;
    assert(!ob_ide_read_ata(drive, 1000, got, 300) && commands == 1 && last == WIN_READ_EXT);
    assert(!memcmp(got, low, sizeof low));
    /* A short read below 2^28 stays the 28-bit READ SECTORS. */
    commands = 0;
    assert(!ob_ide_read_ata(drive, 1001, got, 4) && commands == 1 && last == WIN_READ && masked && by_lba);
    assert(!memcmp(got, low + 512, 4 * 512));
    /* The last sector is read; past the end nothing is asked of the disk. */
    assert(!ob_ide_read_ata(drive, SECTORS - 1, got, 1));
    commands = 0;
    assert(ob_ide_read_ata(drive, SECTORS - 1, got, 2) && !commands);

    /* A disk that fits 28 bits: as before, and what would need 48 bits is refused without a command. */
    pt_ata_init(model, small, NULL, NULL, NULL);
    assert(!ob_ide_identify_drive(drive));
    assert(drive->addressing == ide_lba28 && drive->sectors == 2048 && drive->max_sectors == 255);
    commands = 0;
    assert(ob_ide_read_ata(drive, 0, got, 300) && !commands);
    assert(!ob_ide_read_ata(drive, 2047, got, 1) && commands == 1 && last == WIN_READ);

    assert(!pt_block_close(b) && !pt_block_close(small));
    free(model);
    assert(!close(fd) && !close(small_fd) && !unlink(path) && !unlink(small_path));
    puts("PASS: ROM ATA driver on the model: IDENTIFY with the 48-bit size, READ SECTORS EXT past 2^28 and for long "
         "reads as one command, 28-bit reads and a small disk as before");
}
