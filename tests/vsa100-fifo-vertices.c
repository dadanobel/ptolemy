/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Observe the register pins between the command unpacker and the 3D engine.
 * Independent triangle, split strip, source chip select and partial wait (13.1). */
#include "pt_vsa100.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static PtVsa100 v;
static uint8_t ram[PT_VSA_RAM];
static struct {
    unsigned address, data;
} logbuf[160];
static unsigned calls, stall;
int pt_vsa100_mmio(PtVsa100 *unused, unsigned bar, uint32_t a, unsigned size, int wr, uint32_t *data) {
    (void)unused;
    assert(bar == 0 && size == 4 && wr);
    if (stall && calls == 3) {
        --stall;
        return PT_VSA_WAIT;
    }
    assert(calls < 160);
    logbuf[calls].address = a;
    logbuf[calls++].data = *data;
    return PT_VSA_OK;
}
int pt_vsa100_reject(PtVsa100 *u, unsigned r, uint32_t a, int wr) {
    (void)a;
    (void)wr;
    ++u->unknown[r];
    return PT_VSA_REJECT;
}
static void ctl(unsigned off, unsigned x) {
    assert(pt_vsa100_fifo_reg(&v, off, 4, 1, &x) == 1);
}
static void at(unsigned i, unsigned x) {
    for (unsigned j = 0; j < 4; j++)
        ram[4 * i + j] = (uint8_t)(x >> (8 * j));
}
static void setup(void) {
    pt_vsa100_fifo_reset(&v);
    v.ram = ram;
    calls = 0;
    stall = 0;
    ctl(0x20, 0);
    ctl(0x2c, 0);
    ctl(0x24, 0x500);
}
static void packed(void) {
    /* Packed ARGB plus Z and ST0, fan and cull, four vertices, two pad words. */
    setup();
    unsigned h = 3u | (4u << 6) | (0x27u << 10) | (3u << 22) | (1u << 28) | (2u << 29);
    at(0, h);
    for (unsigned i = 1; i < 27; i++)
        at(i, 1000 + i);
    ctl(0x28, 27);
    stall = 1;
    assert(pt_vsa100_fifo_service(&v, 10) == 0 && calls == 3 && v.cmd[0x44 / 4] == 27);
    assert(pt_vsa100_fifo_service(&v, 10) == 1 && calls == 29 && v.cmd[0x44 / 4] == 0);
    assert(logbuf[0].address == 0x200260 && logbuf[0].data == 0x30027);
    const unsigned regs[] = {0x264, 0x268, 0x26c, 0x280, 0x28c, 0x290};
    for (unsigned j = 0; j < 4; j++) {
        for (unsigned i = 0; i < 6; i++) {
            assert(logbuf[1 + j * 7 + i].address == 0x200000 + regs[i]);
            assert(logbuf[1 + j * 7 + i].data == 1001 + 6 * j + i);
        }
        assert(logbuf[7 + j * 7].address == (j % 3 == 0 ? 0x2002a4 : 0x2002a0));
    }
}
static void strip(unsigned cmd) {
    setup();
    at(0, 3u | (cmd << 3) | (2u << 6) | (3u << 10));
    for (unsigned i = 1; i <= 12; i++)
        at(i, i + 6);
    ctl(0x28, 13);
    assert(pt_vsa100_fifo_service(&v, 1) == 1 && calls == 15);
    for (unsigned j = 0; j < 2; j++) {
        for (unsigned i = 0; i < 4; i++)
            assert(logbuf[3 + j * 7 + i].address == 0x200270 + i * 4);
        assert(logbuf[7 + j * 7].address == ((cmd == 1 && j == 0) ? 0x2002a4 : 0x2002a0));
    }
}
int main(void) {
    packed();
    strip(1);
    strip(2);
    setup();
    at(0, 1u | (0x4a0u << 3) | (2u << 16));
    at(1, 1);
    at(2, 2);
    ctl(0x28, 3);
    assert(pt_vsa100_fifo_service(&v, 1) == 1 && calls == 2 && logbuf[0].address == 0x201280 &&
           logbuf[1].address == 0x201280);
    puts("CMDFIFO packet 3 vertex ordering and resume, chip selection passed");
}
