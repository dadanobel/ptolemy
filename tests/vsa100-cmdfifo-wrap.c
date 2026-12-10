/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A hole-counting command FIFO driven the way Glide 3 drives it (fifo.c: FIFO_END_ADJUST, wrap by a JMP header written
 * 8 words before the end, the writer then restarts at the base): the reader must keep up across several laps. */
#include "pt_vsa100.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static PtVsa100 card;
static uint8_t memory[PT_VSA_RAM];
enum { M = 0x80000, FB = 0x18000, PAGES = 2, CAP = PAGES * 4096, END_ADJUST = 32 };
static uint32_t rd(unsigned bar, unsigned a) {
    uint32_t x = 0;
    assert(pt_vsa100_mmio(&card, bar, a, 4, 0, &x) == 1);
    return x;
}
static void put(unsigned bar, unsigned a, uint32_t x) {
    assert(pt_vsa100_mmio(&card, bar, a, 4, 1, &x) == 1);
}
int main(void) {
    uint32_t command = 3;
    assert(pt_vsa100_init(&card, memory, sizeof memory, NULL, 0, NULL, 0));
    assert(pt_vsa100_config(&card, 4, 4, 1, &command) == 1);
    put(0, M + 0x24, 0);
    put(0, M + 0x20, FB >> 12);
    put(0, M + 0x2c, FB);
    put(0, M + 0x30, 0);
    put(0, M + 0x34, FB - 4);
    put(0, M + 0x3c, FB - 4);
    put(0, M + 0x44, 0);
    put(0, M + 0x48, 0);
    put(0, M + 0x24, (PAGES - 1) | 0x100); /* enabled, frame buffer, hole counting */
    unsigned ptr = FB, written = 0, laps = 0;
    while (laps < 5) {
        if (ptr + 4 >= FB + CAP - END_ADJUST) { /* Glide: SET(*fifoPtr, fifoJmpHdr[0]) without advancing, then restart */
            put(1, ptr, 3u << 3 | FB << 4);
            ptr = FB;
            laps++;
        } else {
            put(1, ptr, 0); /* packet 0, NOP */
            ptr += 4;
            written++;
        }
        if (written % 64 == 0)
            pt_vsa100_service(&card, 1000);
    }
    while (pt_vsa100_service(&card, 1000))
        ;
    fprintf(stderr, "laps %u words %u: read %08x depth %u holes %u\n", laps, written, rd(0, M + 0x2c), rd(0, M + 0x44),
           rd(0, M + 0x48));
    assert(rd(0, M + 0x44) == 0 && rd(0, M + 0x48) == 0 && rd(0, M + 0x2c) == ptr);
    puts("CMDFIFO wrap: hole counting across 5 Glide-style laps passed");
}
