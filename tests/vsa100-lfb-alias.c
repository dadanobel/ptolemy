/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The linear frame buffer past the installed 32 MiB: reads and writes wrap instead of failing the bus cycle. */
#include "pt_vsa100.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static PtVsa100 card;
static uint8_t memory[PT_VSA_RAM];
static uint32_t rd(unsigned a) {
    uint32_t x = 0;
    assert(pt_vsa100_mmio(&card, 1, a, 4, 0, &x) == 1);
    return x;
}
static void put(unsigned a, uint32_t x) {
    assert(pt_vsa100_mmio(&card, 1, a, 4, 1, &x) == 1);
}
int main(void) {
    uint32_t command = 3;
    assert(pt_vsa100_init(&card, memory, sizeof memory, NULL, 0, NULL, 0));
    assert(pt_vsa100_config(&card, 4, 4, 1, &command) == 1);
    put(16, 0x11223344);
    assert(rd(PT_VSA_RAM + 16) == 0x11223344);
    put(PT_VSA_RAM + 0xfe0704, 0x01000000);
    assert(rd(0xfe0704) == 0x01000000);
    assert(card.unknown[PT_VSA_LFB] == 0);
    puts("VSA LFB: addresses past the installed 32 MiB wrap, no refused cycle");
}
