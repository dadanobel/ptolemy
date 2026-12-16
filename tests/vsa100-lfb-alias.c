/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The linear frame buffer past the installed 32 MiB: reads and writes wrap instead of failing the bus cycle, unless
 * the address is a line of the tiled aperture inside the memory (a desktop at 0x1ec0000, pitch 4096). */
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
    assert(rd(3 * PT_VSA_RAM + 16) == 0x11223344); /* past the tiled aperture's lines in memory: wraps */
    put(3 * PT_VSA_RAM + 0xfe0704, 0x01000000); /* u609's offset, past every tiled line of the default config */
    assert(rd(0xfe0704) == 0x01000000);
    assert(card.unknown[PT_VSA_LFB] == 0);
    /* lfbMemoryConfig: tiles from 0x1ec0000, 4096-byte lines, 20 tiles a row. */
    uint32_t tile = 0x145ec0, word = 0;
    assert(pt_vsa100_mmio(&card, 0, 0x0c, 4, 1, &tile) == 1);
    memset(memory + 0x3c000, 0x5a, 256);
    put(0x203c054, 0xcafef00d); /* line 380 of the desktop */
    assert(rd(0x203c054) == 0xcafef00d);
    for (unsigned i = 0; i < 256; i++)
        assert(memory[0x3c000 + i] == 0x5a);
    unsigned y = (0x203c054 - 0x1ec0000) / 4096, x = (0x203c054 - 0x1ec0000) % 4096;
    memcpy(&word, memory + 0x1ec0000 + (y / 32 * 20 + x / 128) * 4096 + y % 32 * 128 + x % 128, 4);
    assert(word == 0xcafef00d);
    puts("VSA LFB: addresses past the installed 32 MiB wrap, no refused cycle; tiled lines past 32 MiB stay tiled");
}
