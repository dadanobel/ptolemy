/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A rejected copy must not be reported as a completed blit. */
#include "frontend.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static void wr(PtRadeon *d, unsigned a, uint32_t v) {
    uint8_t b[4];
    for (unsigned i = 0; i < 4; i++)
        b[i] = (uint8_t)(v >> (8 * i));
    assert(!pt_radeon_mmio(d, a, b, 4, 1));
}
int main(void) {
    static uint8_t ram[4096];
    PtRadeonConfig c = {.ram = {ram, sizeof ram, NULL}};
    PtRadeon *d;
    assert(!pt_radeon_create(&d, &c));
    wr(d, 0x146c, 3u | 6u << 8 | 0xccu << 16 | 2u << 24);
    wr(d, 0x16cc, 0xffffffff);
    wr(d, 0x15d4, 0);
    wr(d, 0x1408, 256);
    wr(d, 0x15b0, 256);
    wr(d, 0x1434, 0);
    wr(d, 0x1438, 0);
    {
        OpticsFrontendStats empty; /* no rows, no columns (the GL driver's empty part of an upload): nothing, no refusal */
        wr(d, 0x15ac, 0x1000);
        wr(d, 0x1404, 0x2000);
        wr(d, 0x143c, 0u << 16 | 1780u);
        wr(d, 0x143c, 3u << 16 | 0u);
        optics_frontend_stats(d, &empty);
        assert(!empty.blits && !empty.blit_bytes && !empty.blits_refused);
    }
    for (unsigned bad = 0; bad < 2; bad++) {
        wr(d, 0x15ac, bad ? 0x1000 : 0x40000000);
        wr(d, 0x1404, bad ? 0x40000000 : 0x2000);
        OpticsFrontendStats before, after;
        optics_frontend_stats(d, &before);
        wr(d, 0x143c, 1u << 16 | 1u);
        optics_frontend_stats(d, &after);
        assert(after.blits == before.blits && after.blit_bytes == before.blit_bytes);
        assert(after.blits_refused == before.blits_refused + 1);
    }
    wr(d, 0x15ac, 0x1000);
    wr(d, 0x1404, 0x2000);
    wr(d, 0x143c, 1u << 16 | 1u);
    OpticsFrontendStats stats;
    optics_frontend_stats(d, &stats);
    assert(stats.blits == 1 && stats.blit_bytes == 4);
    /* The kext's form of a rectangle: X and DST_HEIGHT, then SRC_Y, DST_Y and DST_WIDTH start it. */
    uint8_t px[4] = {1, 2, 3, 4}, got[4];
    assert(optics_frontend_gpu_write(d, 0x1000 + 2 * 256 + 3 * 4, px, 4));
    wr(d, 0x1414, 3);
    wr(d, 0x141c, 5);
    wr(d, 0x1410, 1);
    wr(d, 0x1418, 2);
    wr(d, 0x1420, 7);
    wr(d, 0x140c, 1);
    optics_frontend_stats(d, &stats);
    assert(stats.blits == 2 && stats.blits_refused == 2);
    assert(optics_frontend_gpu_read(d, 0x2000 + 7 * 256 + 5 * 4, got, 4) && !memcmp(got, px, 4));
    /* The X_Y forms (Tiger's RV250 driver flushes its screen so): SRC_X_Y, DST_X_Y, then DST_WIDTH_HEIGHT starts it. */
    uint8_t py[4] = {5, 6, 7, 8};
    assert(optics_frontend_gpu_write(d, 0x1000 + 4 * 256 + 6 * 4, py, 4));
    wr(d, 0x1590, 6u << 16 | 4u);
    wr(d, 0x1594, 9u << 16 | 1u);
    wr(d, 0x1598, 1u << 16 | 1u);
    optics_frontend_stats(d, &stats);
    assert(stats.blits == 3);
    assert(optics_frontend_gpu_read(d, 0x2000 + 1 * 256 + 9 * 4, got, 4) && !memcmp(got, py, 4));
    /* Destination clipping (GMC bit 3): only what lies inside SC_TOP_LEFT/SC_BOTTOM_RIGHT (exclusive) is written. */
    uint8_t two[8] = {9, 9, 9, 9, 10, 11, 12, 13}, zero[4] = {0}, after[8];
    assert(optics_frontend_gpu_write(d, 0x1000 + 5 * 256, two, 8));
    wr(d, 0x146c, 3u | 6u << 8 | 0xccu << 16 | 2u << 24 | 8u);
    wr(d, 0x16ec, 3u << 16 | 21u);
    wr(d, 0x16f0, 4u << 16 | 22u);
    wr(d, 0x1590, 0u << 16 | 5u);
    wr(d, 0x1594, 20u << 16 | 3u);
    wr(d, 0x1598, 2u << 16 | 1u);
    optics_frontend_stats(d, &stats);
    assert(stats.blits == 4 && stats.blits_refused == 2);
    assert(optics_frontend_gpu_read(d, 0x2000 + 3 * 256 + 20 * 4, after, 8) && !memcmp(after, zero, 4) &&
           !memcmp(after + 4, two + 4, 4));
    /* SRC_ENDIAN swaps at the bus: a VRAM source is read as stored (the RV250 driver's screen flush has it 2). */
    uint8_t q[4] = {1, 2, 3, 4};
    assert(optics_frontend_gpu_write(d, 0x1000 + 6 * 256, q, 4));
    wr(d, 0x146c, 3u | 6u << 8 | 0xccu << 16 | 2u << 24);
    wr(d, 0x15d4, 2);
    wr(d, 0x1590, 0u << 16 | 6u);
    wr(d, 0x1594, 30u << 16 | 3u);
    wr(d, 0x1598, 1u << 16 | 1u);
    assert(optics_frontend_gpu_read(d, 0x2000 + 3 * 256 + 30 * 4, got, 4) && !memcmp(got, q, 4));
    wr(d, 0x15d4, 0);
    pt_radeon_close(d);
    puts("PASS: failed source/destination do not increment completed blits; a DST_WIDTH, an X_Y and a clipped rectangle are copied, a VRAM source unswapped");
    return 0;
}
