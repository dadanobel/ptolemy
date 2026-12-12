/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A Radeon 7500's command queue and sequence numbers as Mac OS X 10.0.3's and 10.1's ATIRadeon use them
 * (PT_RADEON_ID=5157): the free entries in each of CP_CSQ_CNTL's three byte counts (10.1 reads 7:0, 10.0.3 15:8), and
 * SCRATCH_REG0 written back through the PCI GART whose page table is at AIC_PT_BASE (0x01d8) - one page at 0x06000000,
 * as 10.1 sets it up. */
#include "frontend.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static PtRadeon *d;
static uint32_t reg(unsigned a, int write, uint32_t v) {
    uint8_t b[4];
    for (unsigned i = 0; i < 4; i++)
        b[i] = (uint8_t)(v >> (8 * i));
    assert(!pt_radeon_mmio(d, a, b, 4, write));
    return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
}
int main(void) {
    static uint8_t ram[3 * 4096];
    PtRadeonConfig c = {.ram = {ram, sizeof ram, NULL}};
    setenv("PT_RADEON_ID", "5157", 1);
    assert(!pt_radeon_create(&d, &c));
    reg(0x0740, 1, 7u << 28); /* start_promo4_engine(7) */
    uint32_t idle = reg(0x0740, 0, 0);
    assert(idle >> 28 == 7 && (idle & 0xff) >= 6 && (idle >> 8 & 0xff) == (idle & 0xff) &&
           (idle >> 16 & 0xff) == (idle & 0xff));
    reg(0x1000, 1, 0x00000578); /* a header alone waits in the queue: one entry fewer in every count */
    assert((reg(0x0740, 0, 0) & 0xffffff) == (idle & 0xffffff) - 0x010101);
    reg(0x1004, 1, 0x1234);
    assert(reg(0x15e0, 0, 0) == 0x1234 && reg(0x0740, 0, 0) == idle);
    /* the page table at 0x1000: its first entry is the page at 0x2000 */
    ram[0x1001] = 0x20;
    reg(0x0148, 1, 0x03ff0000); /* MC_FB_LOCATION: 64 MB of video memory from 0 */
    reg(0x01d8, 1, 0x1000);
    reg(0x01dc, 1, 0x06000000);
    reg(0x01e0, 1, 0x06000fff);
    reg(0x01d0, 1, 1);
    reg(0x0774, 1, 0x06000000); /* SCRATCH_ADDR */
    reg(0x0770, 1, 1); /* SCRATCH_UMSK: register 0 */
    reg(0x1000, 1, 0x00000578);
    reg(0x1004, 1, 0xcafe0007);
    (void)pt_radeon_service(d, 1000000000);
    assert(ram[0x2000] == 0x07 && ram[0x2001] == 0x00 && ram[0x2002] == 0xfe && ram[0x2003] == 0xca);
    for (unsigned i = 0; i < 0x1000; i++) /* and nowhere the page at physical address 0 could name */
        assert(!ram[i]);
    pt_radeon_close(d);
    puts("PASS: Radeon 7500: CP_CSQ_CNTL's three counts, SCRATCH_REG0 written back through AIC_PT_BASE's table");
    return 0;
}
