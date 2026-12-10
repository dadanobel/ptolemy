/* SPDX-License-Identifier: GPL-2.0-or-later
 * The window's Media commands never write to an image: every kind of image that is used as it is (pt_block_media)
 * is attached the way firmware.c attaches it, read through the SCSI model and offered a write; its SHA-256, size and
 * modification time are the same afterwards. The fixtures are made here, read-only on disk (mode 0400). */
#include "block.h"
#include "scsi.h"
#include "pt_sha256.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    BLOCKS = 4096 /* 2 MiB: whole 2048-byte sectors */
};
static uint8_t image[BLOCKS * 512], got[2048];
static char dir[] = "/tmp/pt-media-readonly-XXXXXX";

static void entry(unsigned n, uint32_t start, uint32_t blocks, const char *name, const char *type) {
    uint8_t *e = image + n * 512;
    memcpy(e, "PM", 2);
    pt_write_be(e + 4, 4, 2);
    pt_write_be(e + 8, 4, start);
    pt_write_be(e + 12, 4, blocks);
    strcpy((char *)e + 16, name);
    strcpy((char *)e + 48, type);
}
/* The file of the given name and length, with what the caller left in image; returns its path. */
static const char *fixture(const char *name, size_t bytes, char path[256]) {
    snprintf(path, 256, "%s/%s", dir, name);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0400);
    assert(fd >= 0 && write(fd, image, bytes) == (ssize_t)bytes && !close(fd));
    return path;
}
static void fill(void) {
    for (unsigned i = 0; i < sizeof image; i++)
        image[i] = (uint8_t)((i * 2654435761u) >> 13);
    memset(image, 0, 4096); /* nothing a format could be taken for */
    memset(image + 32768, 0, 8);
    memset(image + sizeof image - 512, 0, 4);
}
static void sum(const char *path, uint8_t sha[32], struct stat *st) {
    static uint8_t all[sizeof image + 4096];
    PtSha256 h;
    int fd = open(path, O_RDONLY);
    ssize_t n = fd < 0 ? -1 : pread(fd, all, sizeof all, 0); /* /dev/fd/N shares the file's position */
    assert(n >= 0 && !fstat(fd, st) && !close(fd));
    pt_sha256_init(&h);
    pt_sha256_update(&h, all, (size_t)n);
    pt_sha256_final(&h, sha);
}
static int command(PtScsi *s, const uint8_t *c, unsigned n, uint8_t *out, unsigned bytes) {
    assert(!pt_scsi_command(s, c, n));
    for (unsigned i = 0; i < 50000; i++) {
        int k = pt_scsi_read(s, out, bytes);
        if (k != -EAGAIN)
            return k;
        usleep(100);
    }
    assert(!"the read timed out");
    return 0;
}
/* Attaches path as firmware.c does for kind, reads the 512 bytes at offset through the model into got, checks that
 * the medium says it is write-protected and that a write is refused, and that the file is what it was. */
static void attach(const char *path, int kind, uint64_t offset, uint64_t size) {
    uint8_t before[32], after[32];
    struct stat was, is;
    sum(path, before, &was);
    assert(pt_block_media(path) == kind && kind != PT_MEDIA_ATTACH);
    int optical = kind == PT_MEDIA_OPTICAL;
    PtBlock *b = optical ? pt_block_open_optical(path, NULL) : pt_block_open(path, 0, NULL), *old;
    assert(b && pt_block_size(b) == size);
    PtScsi *s = calloc(1, sizeof *s);
    assert(s);
    pt_scsi_init(s, optical);
    assert(!pt_scsi_media(s, b, 1, &old) && !old);
    s->unit_attention = 0;
    unsigned sector = optical ? 2048 : 512;
    uint8_t read[10] = {0x28}, write[10] = {0x2a}, sense[6] = {0x1a, 0, 8, 0, 24}, data[2048];
    pt_write_be(read + 2, 4, offset / sector);
    read[8] = write[8] = 1;
    assert(command(s, read, 10, data, sector) == (int)sector && !s->status);
    memcpy(got, data + offset % sector, 512);
    s->phase = PT_SCSI_DONE;
    assert(command(s, sense, 6, data, 24) == 24 && (data[2] & 0x80) && "MODE SENSE: write-protected");
    s->phase = PT_SCSI_DONE;
    assert(!pt_scsi_command(s, write, 10) && s->status == 2 && s->key == 7 && s->asc == 0x27 && "DATA PROTECT");
    PtBlockRequest r = {.buffer = data, .size = sector, .operation = PT_BLOCK_WRITE};
    assert(pt_block_submit(b, &r) == EROFS);
    assert(!pt_block_close(b));
    free(s);
    sum(path, after, &is);
    assert(!memcmp(before, after, 32) && was.st_size == is.st_size && was.st_mtime == is.st_mtime &&
           (is.st_mode & 0777) == 0400 && "not a byte of the image changed");
}
int main(void) {
    char path[256];
    assert(mkdtemp(dir));
    /* A Toast HFS disc, as build/corpus/Game_Demos.toast is laid out: a driver descriptor with 512-byte blocks, a
     * two-block partition map, the HFS partition at block 37 - not on a sector boundary. Goes to the CD/DVD drive as
     * it is: the guest finds the partition by the map, and the volume's "BD" where the map says. */
    fill();
    memcpy(image, "ER\x02\x00", 4);
    pt_write_be(image + 4, 4, BLOCKS);
    entry(1, 1, 2, "MRKS", "Apple_partition_map");
    entry(2, 37, BLOCKS - 37, "Toast 4.1.3 Partition", "Apple_HFS");
    memcpy(image + 37 * 512 + 1024, "BD", 2);
    attach(fixture("Games.toast", sizeof image, path), PT_MEDIA_OPTICAL, 512, sizeof image);
    assert(!memcmp(got, "PM", 2) && pt_read_be(got + 8, 4) == 1 && !strcmp((char *)got + 48, "Apple_partition_map"));
    attach(path, PT_MEDIA_OPTICAL, 1024, sizeof image);
    assert(pt_read_be(got + 8, 4) == 37 && !strcmp((char *)got + 48, "Apple_HFS"));
    attach(path, PT_MEDIA_OPTICAL, 37 * 512 + 1024, sizeof image);
    assert(!memcmp(got, "BD", 2));
    assert(!unlink(path));
    /* The same disk under a name that is not a disc's: a read-only disk, as it is. */
    attach(fixture("Games.img", sizeof image, path), PT_MEDIA_DISK, 37 * 512 + 1024, sizeof image);
    assert(!memcmp(got, "BD", 2));
    assert(!unlink(path));
    /* A bare HFS+ volume, an odd number of blocks: a disk as it is under any name; with a disc's name and whole
     * sectors, a disc - behind the partition map pt_block_open_optical puts before it (tests/optical.c). */
    fill();
    memcpy(image + 1024, "H+", 2);
    attach(fixture("Volume.dmg", sizeof image - 512, path), PT_MEDIA_DISK, 1024, sizeof image - 512);
    assert(!memcmp(got, "H+", 2));
    assert(!unlink(path));
    attach(fixture("Volume.cdr", sizeof image - 512, path), PT_MEDIA_DISK, 1024, sizeof image - 512);
    /* The way a whole external disk comes (experimental): a tool hands back the open device, as authopen does once
     * the user has allowed it, and the disk is opened by that descriptor's name. Here the tool is a script and the
     * device this file. A tool that hands nothing back, or is not there, gives no disk. */
    const char *hands[] = {"python3", "-c",
                           "import os, socket, sys\n"
                           "socket.send_fds(socket.socket(fileno=1), [b'.'], [os.open(sys.argv[1], os.O_RDONLY)])",
                           path, NULL},
               *refuses[] = {"false", NULL}, *missing[] = {"/nonexistent/pt-tool", NULL};
    char handed[32];
    int fd = pt_block_descriptor(hands);
    assert(fd >= 0 && pt_block_descriptor(refuses) < 0 && pt_block_descriptor(missing) < 0);
    snprintf(handed, sizeof handed, "/dev/fd/%d", fd);
    memset(got, 0, sizeof got);
    attach(handed, PT_MEDIA_DISK, 1024, sizeof image - 512);
    assert(!memcmp(got, "H+", 2) && !close(fd));
    assert(!unlink(path));
    memcpy(image + 1024, "HX", 2);
    assert(pt_block_media(fixture("Volume.img", sizeof image, path)) == PT_MEDIA_DISK && !unlink(path));
    memcpy(image + 1024, "BD", 2); /* HFS */
    assert(pt_block_media(fixture("Volume.img", sizeof image, path)) == PT_MEDIA_DISK && !unlink(path));
    memcpy(image + 1024, "H+", 2);
    attach(fixture("Volume.iso", sizeof image, path), PT_MEDIA_OPTICAL, 32768 + 1024, sizeof image + 32768);
    assert(!memcmp(got, "H+", 2));
    assert(!unlink(path));
    /* ISO 9660 in a file hdiutil would not know by its name. */
    fill();
    memcpy(image + 32768, "\001CD001", 6);
    attach(fixture("data.bin", sizeof image, path), PT_MEDIA_DISK, 32768, sizeof image);
    assert(!memcmp(got + 1, "CD001", 5));
    assert(!unlink(path));
    /* Not used as they are, so left to hdiutil: a UDIF trailer (even under a disc's name and in whole sectors), a
     * sparse image, a QCOW header, a file that is not whole blocks, one that starts like nothing known, a partition map's first
     * block alone, and a file that is not there. */
    fill();
    memcpy(image + 1024, "H+", 2);
    memcpy(image + sizeof image - 512, "koly", 4);
    assert(pt_block_media(fixture("Wrapped.toast", sizeof image, path)) == PT_MEDIA_ATTACH && !unlink(path));
    assert(pt_block_media(fixture("Wrapped.dmg", sizeof image, path)) == PT_MEDIA_ATTACH && !unlink(path));
    fill();
    memcpy(image, "QFI\xfb", 4); /* another machine's disk format, whatever follows */
    memcpy(image + 1024, "H+", 2);
    assert(pt_block_media(fixture("Other.img", sizeof image, path)) == PT_MEDIA_ATTACH && !unlink(path));
    fill();
    memcpy(image, "sprs", 4);
    assert(pt_block_media(fixture("Grows.sparseimage", sizeof image, path)) == PT_MEDIA_ATTACH && !unlink(path));
    fill();
    memcpy(image + 1024, "BD", 2);
    assert(pt_block_media(fixture("Odd.img", sizeof image - 100, path)) == PT_MEDIA_ATTACH && !unlink(path));
    fill();
    assert(pt_block_media(fixture("Noise.img", sizeof image, path)) == PT_MEDIA_ATTACH && !unlink(path));
    memcpy(image, "ER\x02\x00", 4);
    assert(pt_block_media(fixture("Half.img", sizeof image, path)) == PT_MEDIA_ATTACH && !unlink(path));
    assert(pt_block_media(path) == PT_MEDIA_ATTACH);
    assert(!rmdir(dir));
    puts("PASS: media read-only: a Toast HFS disc, raw Mac disks and ISO 9660 as they are, write-protected, with the "
         "same SHA-256 afterwards; a disk by a descriptor a tool hands back; UDIF, sparse and unknown images left to "
         "hdiutil");
}
