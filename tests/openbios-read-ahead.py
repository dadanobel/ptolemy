#!/usr/bin/env python3
"""Drive the actual OpenBIOS read helper with a deterministic ATA or optical medium."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = (root / "firmware/openbios/drivers/ide.c").read_text()
a = source.index("enum { IDE_WINDOW")
b = source.index("DECLARE_UNNAMED_NODE", a)
c = source.index("static int\nob_ide_boot_read(")
d = source.index("\n}", c) + 2
prefix = """
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
enum { ide_type_ata, optical, ide_chs, lba };
struct ide_drive { unsigned type, addressing, bs, max_sectors, sectors; };
static int bad = -1, alloc_ok = 1, calls;
static unsigned last_count;
static int ob_ide_read_sectors(struct ide_drive *d, unsigned long long blk,
                               unsigned char *buf, unsigned n) {
    calls++;
    last_count = n;
    if (!n || blk >= d->sectors || n > d->sectors - blk ||
        (bad >= 0 && blk <= (unsigned)bad && (unsigned)bad - blk < n)) return 1;
    for (unsigned i = 0; i < n; i++) memset(buf + i*d->bs, (unsigned char)(blk+i), d->bs);
    return 0;
}
static void *get_window(size_t size) { return alloc_ok ? malloc(size) : NULL; }
#define malloc get_window
"""
cases = """
#undef malloc
static void read_ok(struct ide_instance *s, unsigned n, unsigned count) {
    unsigned char data[32*2048];
    memset(data, 255, sizeof data);
    assert(!ob_ide_boot_read(s, n, data, count));
    for (unsigned i=0; i<count*s->drive->bs; i++)
        assert(data[i] == (unsigned char)(n + i / s->drive->bs));
    assert(count*s->drive->bs == sizeof data || data[count*s->drive->bs] == 255);
}
int main(void) {
    struct ide_drive drive = {ide_type_ata, lba, 512, 255, 256};
    struct ide_instance s = {.drive=&drive, .next=~0ULL};
    for (unsigned i=0; i<256; i++) read_ok(&s, i, 1);
    assert(calls == 17);
    printf("256 forward sectors, %d physical commands\\n", calls);
    calls=0; read_ok(&s, 40, 1); read_ok(&s, 41, 8); read_ok(&s, 49, 8);
    assert(calls == 2);
    read_ok(&s, 42, 1); assert(calls == 3 && last_count == 1); /* seek back */
    read_ok(&s, 80, 20); assert(last_count == 20); /* already batched */
    read_ok(&s, 250, 1); read_ok(&s, 251, 1); assert(last_count == 5);
    unsigned char one[512];
    assert(ob_ide_boot_read(&s, 256, one, 1));
    calls=0; read_ok(&s, 10, 1); bad=18; read_ok(&s, 11, 1);
    assert(calls == 3 && last_count == 1);
    assert(ob_ide_boot_read(&s, 18, one, 1)); bad=-1;
    free(s.window); s.window=NULL; s.cached=0; s.next=~0ULL; alloc_ok=0;
    read_ok(&s, 70, 1); read_ok(&s, 71, 1); assert(last_count == 1 && !s.window);
    alloc_ok=1; drive.max_sectors=2; read_ok(&s, 72, 1); assert(last_count == 2);
    drive.addressing=ide_chs; read_ok(&s, 73, 1); assert(last_count == 1);
    drive.type=optical; drive.bs=2048; read_ok(&s, 74, 1); assert(last_count == 1);
    free(s.window);
    puts("PASS: sequential/seek, multi-block, last sector, error fallback, low memory, limits and optical");
}
"""
with tempfile.TemporaryDirectory() as tmp:
    test, binary = Path(tmp) / "read.c", Path(tmp) / "read"
    test.write_text(prefix + source[a:b] + source[c:d] + cases)
    subprocess.run(["cc", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", str(test), "-o", str(binary)], check=True)
    subprocess.run([binary], check=True)
