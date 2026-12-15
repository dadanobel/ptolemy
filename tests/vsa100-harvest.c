/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The harvest of a hole-counting command FIFO whose granules are lent (pt_vsa100_fifo_harvest) counts the words the
 * guest wrote from the frontier on, and no further than the reader. The state: a 1 MB ring at 0x18000, the guest
 * wrapped by a JMP well before the end and wrote the next lap up to the frontier, while the reader was still on the
 * packets just before that JMP; the depth short of those by a few words. The free part the depth leaves then took in
 * the words the JMP skipped, seemed to reach past the base, and the base onward was counted a second time; the reader
 * ran past the frontier into markers. */
#include "pt_vsa100.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static PtVsa100 card;
static uint8_t memory[PT_VSA_RAM];
enum { M = 0x80000, RING = 0x18000, PAGES = 256, CAP = PAGES * 4096 };
enum { RP = 3, MIN = 5, MAX = 7, DEPTH = 9, HOLES = 10 };
static void put(unsigned bar, unsigned a, uint32_t x) {
    assert(pt_vsa100_mmio(&card, bar, a, 4, 1, &x) == 1);
}
static void store(unsigned a, uint32_t x) {
    memcpy(card.ram + a, &x, 4);
}
static void state(unsigned jmp, unsigned rp, unsigned frontier, unsigned short_by) {
    uint32_t *r = &card.cmd[8];
    for (unsigned a = RING; a < RING + CAP; a += 4)
        store(a, pt_vsa100_fifo_mark(a));
    for (unsigned a = RING; a < frontier; a += 4) /* this lap: NOPs (packet 0) */
        store(a, 0);
    for (unsigned a = rp; a < jmp; a += 4) /* the lap before, not run yet */
        store(a, 0);
    store(jmp, 3u << 3 | RING << 4);
    r[RP] = rp, r[MIN] = r[MAX] = frontier, r[HOLES] = 0;
    r[DEPTH] = (jmp + 4 - rp) / 4 + (frontier - RING) / 4 - short_by;
}
int main(void) {
    uint32_t command = 3;
    assert(pt_vsa100_init(&card, memory, sizeof memory, NULL, 0, NULL, 0));
    assert(pt_vsa100_config(&card, 4, 4, 1, &command) == 1);
    put(0, M + 0x24, 0);
    put(0, M + 0x20, RING >> 12);
    put(0, M + 0x2c, RING);
    put(0, M + 0x30, 0);
    put(0, M + 0x34, RING - 4);
    put(0, M + 0x3c, RING - 4);
    put(0, M + 0x44, 0);
    put(0, M + 0x48, 0);
    put(0, M + 0x24, (PAGES - 1) | 0x100); /* enabled, frame buffer, hole counting */
    card.view.counted = 1;
    static const unsigned jmps[] = {0x117f94, 0x10fbc0, 0x108c40};
    for (unsigned j = 0; j < 3; j++)
        for (unsigned short_by = 0; short_by <= 16; short_by++) {
            unsigned jmp = jmps[j], rp = jmp - 0x20, frontier = 0x7d4f8;
            state(jmp, rp, frontier, short_by);
            uint32_t depth = card.cmd[8 + DEPTH];
            pt_vsa100_fifo_harvest(&card);
            if (card.cmd[8 + DEPTH] != depth || card.cmd[8 + MIN] != frontier) {
                fprintf(stderr, "jmp %x short by %u: depth %x -> %x, frontier %x -> %x\n", jmp, short_by, depth,
                        card.cmd[8 + DEPTH], frontier, card.cmd[8 + MIN]);
                assert(0);
            }
        }
    /* And the base counted when the reader is past it: the guest wrapped, the reader followed it there. */
    state(0x108c40, RING, RING, 0);
    card.cmd[8 + DEPTH] = 0;
    for (unsigned a = RING; a < RING + CAP; a += 4)
        store(a, pt_vsa100_fifo_mark(a));
    card.cmd[8 + MIN] = card.cmd[8 + MAX] = 0x108c44;
    for (unsigned a = RING; a < RING + 64; a += 4)
        store(a, 0);
    card.cmd[8 + RP] = RING;
    pt_vsa100_fifo_harvest(&card);
    assert(card.cmd[8 + DEPTH] == 16 && card.cmd[8 + MIN] == RING + 64);
    /* A header still to be written before the JMP when the guest goes on at the base, its word there trapped (the
     * base granule not lent): the words of the lap before are counted all the same, then the base. The count of the
     * trapped word wrapped at once and left them out; the reader waited behind them, then ran past aMin. */
    {
        unsigned jmp = 0x11530c, late = 0x10f2f0;
        uint32_t *r = &card.cmd[8];
        for (unsigned a = RING; a < RING + CAP; a += 4)
            store(a, pt_vsa100_fifo_mark(a));
        for (unsigned a = late + 4; a < jmp; a += 4)
            store(a, 0);
        store(jmp, 3u << 3 | RING << 4);
        r[RP] = r[MIN] = r[MAX] = late, r[HOLES] = 0, r[DEPTH] = 0;
        card.fifo[0].stuck = 0;
        pt_vsa100_fifo_harvest(&card); /* the header's word is still its marker */
        put(1, RING, 0);               /* trapped */
        pt_vsa100_fifo_harvest(&card);
        store(late, 0); /* the header */
        pt_vsa100_fifo_harvest(&card);
        if (r[DEPTH] != (jmp + 4 - late) / 4 + 1 || r[MIN] != RING + 4) {
            fprintf(stderr, "late header before the JMP: depth %x (want %x), aMin %x\n", r[DEPTH],
                    (jmp + 4 - late) / 4 + 1, r[MIN]);
            assert(0);
        }
    }
    /* The JMP one word before the end: the reader took it to the base, the guest wrote on from there. The last word
     * of the ring stays its marker and is not counted, however often the guest polls. */
    {
        unsigned jmp = RING + CAP - 8;
        uint32_t *r = &card.cmd[8];
        for (unsigned a = RING; a < RING + CAP; a += 4)
            store(a, pt_vsa100_fifo_mark(a));
        for (unsigned a = RING; a < RING + 32; a += 4)
            store(a, 0);
        r[RP] = RING, r[MIN] = r[MAX] = jmp + 4, r[HOLES] = 0, r[DEPTH] = 0;
        card.fifo[0].stuck = 0;
        for (unsigned k = 0; k < 4; k++, card.polls++)
            pt_vsa100_fifo_harvest(&card);
        if (r[DEPTH] != 8 || r[MIN] != RING + 32) {
            fprintf(stderr, "JMP before the last word: depth %x (want 8), aMin %x\n", r[DEPTH], r[MIN]);
            assert(0);
        }
    }
    /* The reader runs a JMP, the last word counted; the guest writes the next lap past where the JMP was before a
     * harvest. The words from the base are counted once, not those past the old JMP a second time. */
    {
        unsigned jmp = 0x114160, end = jmp + 0x100;
        uint32_t *r = &card.cmd[8];
        for (unsigned a = RING; a < RING + CAP; a += 4)
            store(a, pt_vsa100_fifo_mark(a));
        store(jmp, 3u << 3 | RING << 4);
        r[RP] = jmp, r[MIN] = r[MAX] = jmp + 4, r[HOLES] = 0, r[DEPTH] = 1;
        card.fifo[0].stuck = 0, card.fifo[0].fault = 0, card.fifo[0].call = 0;
        while (pt_vsa100_service(&card, 1))
            ;
        assert(r[RP] == RING && r[DEPTH] == 0 && !card.fifo[0].fault);
        for (unsigned a = RING; a < end; a += 4) /* no-ops */
            store(a, 0);
        pt_vsa100_fifo_harvest(&card);
        if (r[DEPTH] != (end - RING) / 4 || r[MIN] != end) {
            fprintf(stderr, "a lap past the JMP: depth %x (want %x), aMin %x\n", r[DEPTH], (end - RING) / 4, r[MIN]);
            assert(0);
        }
    }
    puts("vsa100-harvest: the harvest stops at the reader passed");
}
