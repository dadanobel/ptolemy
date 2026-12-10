/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The 2D operations the frontend hands to the reference engine (blit_reference): each is run through the device's
 * registers and, with the same register writes, through gui2d.c on a whole-surface shadow in absolute coordinates.
 * The surfaces must come out identical - that checks the move to the origin (clip rectangles, brush phase). */
#include "frontend.h"
#include "gui2d.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
enum { BASE = 0x1000, BYTES = 0x6000 };
static PtRadeon *d;
static PtGui2d shadow_state;
static uint8_t shadow[BASE + BYTES];
static void wr(unsigned a, uint32_t v) {
    uint8_t b[4];
    PtGui2dRect dirty;
    for (unsigned i = 0; i < 4; i++)
        b[i] = (uint8_t)(v >> (8 * i));
    assert(!pt_radeon_mmio(d, a, b, 4, 1));
    (void)pt_gui2d_write(&shadow_state, (PtGui2dMemory){shadow, sizeof shadow, 1}, a, v, &dirty);
}
static void same(const char *what) {
    static uint8_t got[BYTES];
    static uint64_t blits;
    OpticsFrontendStats s;
    assert(optics_frontend_gpu_read(d, BASE, got, BYTES));
    if (memcmp(got, shadow + BASE, BYTES)) {
        for (unsigned i = 0; i < BYTES; i++)
            if (got[i] != shadow[BASE + i]) {
                fprintf(stderr, "%s: byte %#x is %02x, the reference engine has %02x\n", what, BASE + i, got[i],
                        shadow[BASE + i]);
                break;
            }
        assert(!"surfaces differ");
    }
    optics_frontend_stats(d, &s);
    assert(s.blits == blits + 1 && !s.blits_refused); /* executed, by one path or the other */
    blits = s.blits;
}
int main(void) {
    static uint8_t ram[4096];
    PtRadeonConfig c = {.ram = {ram, sizeof ram, NULL}};
    assert(!pt_radeon_create(&d, &c));
    pt_gui2d_init(&shadow_state, NULL, 0);
    for (unsigned i = 0; i < BYTES; i++)
        shadow[BASE + i] = (uint8_t)(i * 37 + (i >> 8) * 11 + 5);
    assert(optics_frontend_gpu_write(d, BASE, shadow + BASE, BYTES));
    wr(0x15ac, 0x1000); /* SRC_OFFSET, SRC_PITCH, DST_OFFSET, DST_PITCH: 32-bit surfaces 64 pixels wide */
    wr(0x15b0, 256);
    wr(0x1404, 0x3000);
    wr(0x1408, 256);
    wr(0x16cc, 0xffffffff);
    /* The fast path's own copy, as a control that the shadow follows the device. */
    wr(0x146c, 3u | 6u << 8 | 3u << 12 | 0xccu << 16 | 2u << 24);
    wr(0x1434, 2u << 16 | 3);
    wr(0x1438, 4u << 16 | 5);
    wr(0x143c, 6u << 16 | 20);
    same("copy");
    /* PATINVERT with a solid brush: a raster operation the fast path has no code for. */
    wr(0x146c, 3u | 13u << 4 | 6u << 8 | 0x5au << 16);
    wr(0x147c, 0x00ff8040);
    wr(0x1438, 7u << 16 | 9);
    wr(0x143c, 5u << 16 | 13);
    same("PATINVERT");
    /* An 8x8 mono pattern, clipped: the brush phase and the clip rectangle are in surface coordinates. */
    wr(0x146c, 3u | 8u | 0u << 4 | 6u << 8 | 0xf0u << 16);
    wr(0x1480, 0x8142a5c3);
    wr(0x1484, 0x0ff01e78);
    wr(0x1478, 0x11223344);
    wr(0x147c, 0xa0b0c0d0);
    wr(0x1474, 3u | 2u << 8);
    wr(0x16ec, 9u << 16 | 11);
    wr(0x16f0, 15u << 16 | 31);
    wr(0x1438, 6u << 16 | 7);
    wr(0x143c, 12u << 16 | 30);
    same("pattern with clipping");
    /* SRCINVERT from memory under a write mask, clipped on the left and at the top. */
    wr(0x146c, 3u | 8u | 6u << 8 | 3u << 12 | 0x66u << 16 | 2u << 24);
    wr(0x16cc, 0x00ffff00);
    wr(0x16ec, 3u << 16 | 4);
    wr(0x16f0, 40u << 16 | 60);
    wr(0x1434, 1u << 16 | 2);
    wr(0x1438, 1u << 16 | 1);
    wr(0x143c, 10u << 16 | 25);
    same("SRCINVERT with a write mask");
    /* A source colour key: pixels equal to the key are not copied. */
    wr(0x16cc, 0xffffffff);
    wr(0x146c, 3u | 6u << 8 | 3u << 12 | 0xccu << 16 | 2u << 24);
    wr(0x15c4, shadow[0x1000 + 3 * 256 + 4 * 4] << 24 | shadow[0x1000 + 3 * 256 + 4 * 4 + 1] << 16 |
                       shadow[0x1000 + 3 * 256 + 4 * 4 + 2] << 8 | shadow[0x1000 + 3 * 256 + 4 * 4 + 3]);
    wr(0x15cc, 0xffffffff);
    wr(0x15c0, 1u << 24 | 5);
    wr(0x16cc, 0x7fffffff); /* a mask, so the fast path leaves the copy to the reference engine */
    wr(0x1434, 3u << 16 | 2);
    wr(0x1438, 12u << 16 | 20);
    wr(0x143c, 4u << 16 | 8);
    same("source colour key");
    /* PATCOPY with a solid brush under a write mask, DP_SRC_SOURCE left at memory and SRC_OFFSET outside the memory:
     * the source is not read (Mac OS 9's ATI Accelerator, u758zzk6). */
    wr(0x15c0, 0);
    wr(0x15d4, 2); /* SRC_ENDIAN left by an earlier copy */
    wr(0x15ac, 0x12220020);
    wr(0x15b0, 0);
    wr(0x146c, 3u | 13u << 4 | 6u << 8 | 3u << 12 | 0xf0u << 16 | 2u << 24);
    wr(0x147c, 0x00c0ffee);
    wr(0x16cc, 0x00ffffff);
    wr(0x1438, 9u << 16 | 3);
    wr(0x143c, 7u << 16 | 21);
    same("PATCOPY with an unused source");
    wr(0x15d4, 0);
    /* u758zzk8c, MacBench Publishing Graphics: GMC 52f036d2 exactly (DST pitch/offset, source pitch/offset from the
     * default, colour compare off, write mask off), SRC_ENDIAN 2 and a stale write mask. */
    wr(0x15d4, 2);
    wr(0x16cc, 0x00ffffff);
    wr(0x16e0, 0x12220020);
    wr(0x146c, 0x52f036d2);
    wr(0x147c, 0x00123456);
    wr(0x15c0, 0x03000505); /* the compare the accelerator left (select 3, NE), written after GMC: bit 28 disables it */
    wr(0x1438, 9u << 16 | 3);
    wr(0x143c, 7u << 16 | 21);
    same("PATCOPY as MacBench sends it");
    pt_radeon_close(d);
    puts("PASS: raster operations, pattern brush, clipping, write mask and colour key and a fill with an unused source match the reference engine");
    return 0;
}
