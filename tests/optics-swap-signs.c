/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The signs of a frame's end that the frontend counts for the frame limiter's design: a page flip, a 2D copy onto the
 * picture on screen, a change of the 3D colour target, WAIT_UNTIL, and the vertical blank's acknowledge and polls.
 * What is none of these is not counted. */
#include "frontend.h"
#include <assert.h>
#include <stdio.h>
static void wr(PtRadeon *d, unsigned a, uint32_t v) {
    uint8_t b[4];
    for (unsigned i = 0; i < 4; i++)
        b[i] = (uint8_t)(v >> (8 * i));
    assert(!pt_radeon_mmio(d, a, b, 4, 1));
}
static uint32_t rd(PtRadeon *d, unsigned a) {
    uint8_t b[4];
    assert(!pt_radeon_mmio(d, a, b, 4, 0));
    return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
}
/* A 32-bit copy of w x h from VRAM offset from to (x, y) of the surface at VRAM offset to, 4096 bytes a row. */
static void copy(PtRadeon *d, uint32_t from, uint32_t to, unsigned x, unsigned y, unsigned w, unsigned h) {
    wr(d, 0x146c, 3u | 6u << 8 | 0xccu << 16 | 2u << 24); /* DP_GUI_MASTER_CNTL: own pitch and offset, SRCCOPY */
    wr(d, 0x16cc, 0xffffffff);
    wr(d, 0x15d4, 0);
    wr(d, 0x1408, 4096);
    wr(d, 0x15b0, 4096);
    wr(d, 0x15ac, from);
    wr(d, 0x1404, to);
    wr(d, 0x1590, 0); /* SRC_X_Y */
    wr(d, 0x1594, x << 16 | y); /* DST_X_Y */
    wr(d, 0x1598, w << 16 | h); /* DST_WIDTH_HEIGHT starts it */
}
int main(void) {
    static uint8_t ram[4096];
    PtRadeonConfig c = {.ram = {ram, sizeof ram, NULL}, .width = 640, .height = 480};
    PtRadeon *d;
    OpticsFrontendStats s;
    assert(!pt_radeon_create(&d, &c));
    uint32_t screen = rd(d, 0x224), base = rd(d, 0x148) << 16; /* CRTC_OFFSET; MC_FB_LOCATION: where VRAM starts */
    optics_frontend_stats(d, &s);
    assert(!s.flips && !s.screen_copies && !s.target_changes && !s.wait_untils && !s.vblank_acks);

    /* a copy onto the screen: counted, with its size; a small one (a cursor, a glyph) and one elsewhere are not */
    copy(d, base + 0x400000, base + screen, 10, 20, 320, 240);
    copy(d, base + 0x400000, base + screen, 0, 0, 16, 16);
    copy(d, base + 0x400000, base + 0x800000, 0, 0, 320, 240);
    optics_frontend_stats(d, &s);
    assert(s.blits == 3 && s.screen_copies == 1 && s.screen_copy_width == 320 && s.screen_copy_height == 240);

    /* a page flip is a new CRTC_OFFSET; the same value again is none */
    wr(d, 0x224, screen);
    wr(d, 0x224, 0x400000);
    wr(d, 0x224, 0x400000);
    wr(d, 0x224, screen);
    /* the colour target of either family */
    wr(d, 0x4e28, base + 0x400000);
    wr(d, 0x4e28, base + 0x400000);
    wr(d, 0x1c40, base + 0x400000);
    /* WAIT_UNTIL: every write, and which conditions were asked for */
    wr(d, 0x1720, 1u << 16);
    wr(d, 0x1720, 1u << 0);
    /* the vertical blank: its interrupt acknowledged, its registers polled */
    wr(d, 0x44, 1u << 0);
    wr(d, 0x44, 1u << 25); /* the software interrupt's acknowledge is not the blank's */
    (void)rd(d, 0x5c);
    (void)rd(d, 0x210);
    (void)rd(d, 0x44);
    (void)rd(d, 0x50);
    optics_frontend_stats(d, &s);
    assert(s.flips == 2 && s.target_changes == 2 && s.wait_untils == 2 && s.wait_until_bits == (1u << 16 | 1u));
    assert(s.vblank_acks == 1 && s.vblank_reads == 3 && s.screen_copies == 1);
    pt_radeon_close(d);
    puts("PASS: frame-end signs: screen copies, flips, colour target changes, WAIT_UNTIL, vertical blank");
}
