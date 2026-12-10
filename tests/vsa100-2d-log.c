/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise both paths through the graphics device. Run with and without PT_VSA_2D_LOG=1. */
#include "pt_vsa100.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static PtVsa100 v;
static uint8_t ram[PT_VSA_RAM];

static void put(unsigned bar, unsigned address, uint32_t value) {
    assert(pt_vsa100_mmio(&v, bar, address, 4, 1, &value) == PT_VSA_OK);
}
int main(void) {
    const char *env = getenv("PT_VSA_2D_LOG");
    unsigned on = env && !strcmp(env, "1");
    uint32_t cmd = 3;
    assert(pt_vsa100_init(&v, ram, sizeof ram, NULL, 0, NULL, 0));
    assert(pt_vsa100_config(&v, 4, 4, 1, &cmd) == PT_VSA_OK);
    put(0, 0x10000c, 0x00100010);
    put(0, 0x100014, 0x00010010);
    put(0, 0x100064, 0x13);
    put(0, 0x100068, 0x00010001);
    put(0, 0x100070, 0xcc000105);
    put(0, 0x100070, 0xcc000105);
    assert(ram[0] == 0x13 && v.blt.modes == on);

    /* Packet type 2, mask bit 26 writes the 2D command register. */
    put(0, 0x80020, 2);
    put(0, 0x8002c, 0x2000);
    put(0, 0x80034, 0x1ffc);
    put(0, 0x8003c, 0x1ffc);
    put(0, 0x80024, 0x500);
    put(1, 0x2000, (1u << 29) | 2);
    put(1, 0x2004, 0xcc000105);
    put(0, 0x80028, 2);
    assert(pt_vsa100_service(&v, 1) == 1 && v.blt.modes == 2 * on);

    put(0, 0x100054, 0x00c10010);
    put(0, 0x10005c, 1);
    put(0, 0x100068, 0x00010005);
    put(0, 0x100070, 0xcc000003);
    assert(v.blt.modes == 2 * on);
    put(0, 0x100080, 0x33221100);
    put(0, 0x100080, 0x77665544);
    assert(ram[0] == 0x11 && ram[4] == 0x55 && v.blt.modes == 3 * on);
    put(0, 0x100014, 0x00020010); /* Unassigned destination format. */
    cmd = 0xcc000105;
    assert(pt_vsa100_mmio(&v, 0, 0x100070, 4, 1, &cmd) == PT_VSA_REJECT);
    assert(v.blt.modes == 4 * on);
    put(0, 0x100014, 0x00010010);
    for (unsigned op = 0; op < 256; op++)
        put(0, 0x100070, op << 24 | 0x105);
    assert(!v.blt.trace && v.blt.modes == 96 * on);
    puts("PASS VSA-100 2D trace: immediate fill, FIFO, host blit, reject, duplicates and limit");
}
