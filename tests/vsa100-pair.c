/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Napalm r1.13: actual PCI functions, original D renderer, digital video and LFB bus. */
#include "pt_vsa100_pair.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
enum { W = 16, H = 12, TILE = 0x10000, ALT = 0x30000 };
static PtVsa100 chips[3];
static uint8_t ram[3][PT_VSA_RAM];
static PtVsa100Pair board;
static unsigned cfg(unsigned fn, unsigned off, int wr, unsigned x) {
    assert(pt_vsa100_pair_config(&board, fn, off, 4, wr, &x) == 1);
    return x;
}
static unsigned bus(unsigned fn, unsigned bar, unsigned off, int wr, unsigned value) {
    assert(pt_vsa100_pair_mmio(&board, fn, bar, off, 4, wr, &value) == 1);
    return value;
}
static void wr(PtVsa100 *v, unsigned a, unsigned x) {
    assert(pt_vsa100_mmio(v, 0, a, 4, 1, &x) == 1);
}
static void reg(PtVsa100 *v, unsigned a, unsigned x) {
    wr(v, 0x200000 + a, x);
}
static void fresh(void) {
    for (unsigned i = 0; i < 3; i++) {
        uint32_t c = 3;
        memset(ram[i], 0, 0x80000);
        assert(pt_vsa100_init(&chips[i], ram[i], PT_VSA_RAM, NULL, 0, NULL, 0));
        assert(pt_vsa100_config(&chips[i], 4, 4, 1, &c) == 1);
    }
    assert(!pt_vsa100_pair_attach(&board, &chips[0], &chips[0]));
    assert(pt_vsa100_pair_attach(&board, &chips[0], &chips[1]));
}
static void snoop(void) {
    cfg(0, 0x14, 1, 0xa0000000);
    cfg(1, 0x14, 1, 0xc0000000);
    cfg(0, 0x40, 1, (1u << 28) | 0xb00);
    cfg(1, 0x40, 1, (1u << 28) | 0x6b00);
    cfg(1, 0x48, 1, (0xa0000000u >> 22) << 18);
}
/* Which card the window shows on a two-card machine: vidProcCfg as the 3dfx Mac driver writes it (UT, u758zzj4 trace). */
static void shown(void) {
    static const struct { unsigned vid; int shows; } at[] = {
        {0x080c0081, 0}, /* the card's desktop */
        {0x000c0001, 0}, {0x000c0000, 0}, {0x000c0001, 0}, /* a mode set: the desktop off, the video off and on */
        {0x02ec0101, 1}, /* Glide's full screen: the overlay without the desktop */
        {0x000c0001, 0}, {0x080c0081, 0}, /* the game ends: the desktop's mode set again */
        {0x080c0181, 0}, /* a video in a window of the desktop */
    };
    for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) {
        bus(0, 0, 0x5c, 1, at[i].vid);
        assert(pt_vsa100_pair_shows(&board, NULL) == at[i].shows && pt_vsa100_pair_shows(&board, "auto") == at[i].shows);
        assert(pt_vsa100_pair_shows(&board, "v5") == 1 && pt_vsa100_pair_shows(&board, "radeon") == 0);
    }
}
static void line_mode(unsigned id, unsigned band) {
    unsigned sl = (band | (id * band << 8) | ((band - 1) << 16));
    cfg(id, 0x8c, 1, 0x1d000000 | sl);
    reg(&chips[id], 0x20c, 0x05000000 | sl);
    cfg(id, 0x84, 1, band | (id * band << 8)); /* All CRT lines enabled. */
    cfg(id, 0x88, 1, band | (band << 8));      /* The bus carries the second chip's bands. */
    cfg(id, 0x80, 1, id ? 3 : (1 | (2u << 4)));
}
static void desktop(PtVsa100 *v) {
    wr(v, 0x98, W | (H << 12));
    wr(v, 0xe4, 0);
    wr(v, 0xe8, 4 * W);
    wr(v, 0x5c, 0x81 | (3u << 18) | (1u << 10));
    reg(v, 0x1e0, 0x1e0002);
    reg(v, 0x1ec, 0);
    reg(v, 0x1f0, 4 * W);
    reg(v, 0x110, 0x201);
    reg(v, 0x118, W);
}
static unsigned shade(unsigned x, unsigned y) {
    return 0xff000000 | (x * 9 + y * 3) << 16 | (y * 13 + 1) << 8 | (x * 7 + y * 5);
}
static void image(PtVsa100 *v) {
    /* A different color on every scanline and pixel. Issued through the 3D clear command. */
    for (unsigned y = 0; y < H; y++)
        for (unsigned x = 0; x < W; x++) {
            reg(v, 0x118, (x << 16) | (x + 1));
            reg(v, 0x11c, (y << 16) | (y + 1));
            reg(v, 0x148, shade(x, y));
            reg(v, 0x124, 0);
        }
}
static void bands(unsigned band) {
    uint8_t out[4 * W * H], single[sizeof out];
    fresh();
    snoop();
    for (unsigned i = 0; i < 3; i++)
        desktop(&chips[i]);
    for (unsigned i = 0; i < 2; i++)
        line_mode(i, band);
    for (unsigned i = 0; i < 3; i++)
        image(&chips[i]);
    assert(pt_vsa100_rgba(&chips[2], single, sizeof single, W * 4));
    assert(pt_vsa100_pair_rgba(&board, out, sizeof out, W * 4));
    assert(!memcmp(single, out, sizeof out));
    for (unsigned y = 0; y < H; y++) {
        unsigned owner = (y & band) != 0, local = ((y >> 1) & ~(band - 1)) | (y & (band - 1));
        for (unsigned x = 0; x < W; x++) {
            unsigned expected = shade(x, y), a = 4 * (local * W + x), i = 4 * (y * W + x);
            assert(ram[owner][a] == (expected & 255));
            assert(out[i] == (expected >> 16 & 255) && out[i + 1] == (expected >> 8 & 255) &&
                   out[i + 2] == (expected & 255) && out[i + 3] == 255);
        }
    }
    /* The slave's video processor off (vidProcCfg bit 0, as a driver may leave it in SLI): its lines still come over
     * the wire. */
    wr(&chips[1], 0x5c, 0x80 | (3u << 18) | (1u << 10));
    memset(out, 0, sizeof out);
    assert(pt_vsa100_pair_rgba(&board, out, sizeof out, W * 4) && !memcmp(single, out, sizeof out));
    /* ... fetched by the master's video registers: the slave's own desktop start elsewhere changes nothing (the
     * driver page-flips the master's overlay; the slave's desktop stays on one buffer). */
    wr(&chips[1], 0xe4, 4 * W * H);
    memset(out, 0, sizeof out);
    assert(pt_vsa100_pair_rgba(&board, out, sizeof out, W * 4) && !memcmp(single, out, sizeof out));
    wr(&chips[1], 0xe4, 0);
    assert(pt_vsa100_pair_rgba(&board, out, sizeof out, W * 4));
    /* One chip swapped (its desktop elsewhere), the other with its swap still queued: no picture, the last stands;
     * once both have, a picture. The other idle with none to come: a picture at once. */
    wr(&chips[0], 0xe4, 4 * W * H);
    chips[1].raster.swaps = 1;
    assert(!pt_vsa100_pair_rgba(&board, out, sizeof out, W * 4));
    chips[1].raster.swaps = 0;
    wr(&chips[1], 0xe4, 4 * W * H);
    assert(pt_vsa100_pair_rgba(&board, out, sizeof out, W * 4));
    wr(&chips[0], 0xe4, 0);
    assert(pt_vsa100_pair_rgba(&board, out, sizeof out, W * 4));
    wr(&chips[1], 0xe4, 0);
    assert(pt_vsa100_pair_rgba(&board, out, sizeof out, W * 4) && !memcmp(single, out, sizeof out));
    /* The picture through the overlay, page-flipped, its desktop on another buffer: each chip's line decoded a row at
     * a time (pt_vsa100_line), on the slave's physical rows. */
    for (unsigned i = 0; i < 3; i++) {
        PtVsa100 *v = &chips[i];
        wr(v, 0xe4, 4 * W * H);
        wr(v, 0xe8, 4 * W | (4 * W) << 16);
        wr(v, 0xfc, 0);
        wr(v, 0x9c, 0);
        wr(v, 0xa0, (W - 1) | (H - 1) << 12);
        wr(v, 0x5c, (i == 1 ? 0x80 : 0x81) | 256 | (3u << 18) | (3u << 21) | (1u << 10) | (1u << 11));
    }
    assert(pt_vsa100_rgba(&chips[2], single, sizeof single, W * 4));
    memset(out, 0, sizeof out);
    assert(pt_vsa100_pair_rgba(&board, out, sizeof out, W * 4) && !memcmp(single, out, sizeof out));
    for (unsigned y = 0; y < H; y++)
        assert(out[4 * (y * W + 3)] == (shade(3, y) >> 16 & 255));
    /* The registers frozen, then both chips' overlay moved to another buffer: the picture is still the frozen one's
     * (pt_vsa100_pair_rgba_frozen, made with the model let go). */
    assert(pt_vsa100_pair_freeze(&board, sizeof out, W * 4));
    for (unsigned i = 0; i < 2; i++)
        chips[i].io[0xfc / 4] = 8 * W * H;
    memset(out, 0, sizeof out);
    assert(pt_vsa100_pair_rgba_frozen(&board, out, sizeof out, W * 4) && !memcmp(single, out, sizeof out));
    for (unsigned i = 0; i < 2; i++)
        chips[i].io[0xfc / 4] = 0;
    /* The frame shown before the last swap in the video registers for a picture, and back (pt_vsa100_pair_older):
     * both chips' overlay starts, the desktop's left as no swap replaced it. */
    assert(!pt_vsa100_pair_older(&board, 1));
    for (unsigned i = 0; i < 2; i++)
        chips[i].raster.before[1] = 0x80000000u | 8 * W * H;
    uint32_t now = chips[0].io[0xfc / 4], desk = chips[0].io[0xe4 / 4];
    assert(pt_vsa100_pair_older(&board, 1) && !pt_vsa100_pair_older(&board, 1));
    assert(chips[0].io[0xfc / 4] == 8 * W * H && chips[1].io[0xfc / 4] == 8 * W * H && chips[0].io[0xe4 / 4] == desk);
    assert(!pt_vsa100_pair_older(&board, 0) && chips[0].io[0xfc / 4] == now && chips[1].io[0xfc / 4] == now);
    assert(chips[0].raster.before[1] == (0x80000000u | 8 * W * H) && chips[1].raster.before[1] == chips[0].raster.before[1]);
    for (unsigned i = 0; i < 2; i++)
        chips[i].raster.before[1] = 0;
    printf("SLI band %u: row 0 chip 0 RGB %02x%02x%02x; row %u chip %u RGB %02x%02x%02x\n", band, out[0],
           out[1], out[2], H - 1, !!((H - 1) & band), out[(H - 1) * W * 4], out[(H - 1) * W * 4 + 1],
           out[(H - 1) * W * 4 + 2]);
}
static void tiled_lfb(unsigned band) {
    fresh();
    snoop();
    for (unsigned i = 0; i < 2; i++) {
        line_mode(i, band);
        wr(&chips[i], 0xc, (TILE >> 12) | (1u << 16)); /* 1 tile stride, 1024 PCI bytes/line. */
    }
    for (unsigned y = 0; y < 8; y++)
        bus(0, 1, TILE + 1024 * y, 1, 0x11223300 + y);
    for (unsigned y = 0; y < 8; y++) {
        unsigned owner = (y / band) % 2, row = (y / (2 * band)) * band + y % band;
        assert(ram[owner][TILE + row * 128] == y);
        assert(bus(0, 1, TILE + 1024 * y, 0, 0) == 0x11223300 + y);
    }
    uint32_t z = 0;
    assert(pt_vsa100_pair_mmio(&board, 1, 1, TILE, 4, 0, &z) == PT_VSA_UNMAPPED);
    /* Non-matching snoop page: the other chip's memory does not change. */
    cfg(1, 0x48, 1, (0xc0000000u >> 22) << 18);
    bus(0, 1, 0x40, 1, 0x12345678);
    assert(ram[0][0x40] == 0x78 && ram[1][0x40] == 0);
}
/* A line of the SLI aperture past 32 MiB whose chip line is inside the memory: Glide's second buffer at 1024x768 with
 * two chips (its LFB line is the chip's line << 1). It is the owning chip's tiled memory, not the linear wrap. */
static void tiled_lfb_high(void) {
    enum { Y = 2100, PITCH = 16384 };
    fresh();
    snoop();
    for (unsigned i = 0; i < 2; i++) {
        line_mode(i, 32);
        wr(&chips[i], 0xc, (TILE >> 12) | (127u << 16) | (4u << 13)); /* 127 tiles a row, 16 KiB PCI lines */
    }
    unsigned owner = (Y & 32) != 0, local = ((Y >> 1) & ~31u) | (Y & 31), at = TILE + (local / 32) * 127 * 4096 +
                                                                              (local % 32) * 128;
    bus(0, 1, TILE + Y * PITCH, 1, 0x5a6b7c8d);
    assert(ram[owner][at] == 0x8d && ram[owner][at + 3] == 0x5a && ram[!owner][at] == 0);
    assert(bus(0, 1, TILE + Y * PITCH, 0, 0) == 0x5a6b7c8d);
}
static void stash(unsigned chip, unsigned addr, unsigned value) {
    for (unsigned i = 0; i < 4; i++)
        ram[chip][addr + i] = (uint8_t)(value >> (8 * i));
}
static void aa_lfb(unsigned format, unsigned word0, unsigned word1, unsigned expected) {
    fresh();
    snoop();
    unsigned ctrl = ALT | (1u << 26) | (1u << 28) | (format << 29) | (1u << 31);
    for (unsigned id = 0; id < 2; id++) {
        wr(&chips[id], 0xc, (TILE >> 12) | (1u << 16));
        cfg(id, 0x94, 1, ctrl);
    }
    bus(0, 1, TILE, 1, 0x89abcdef);
    assert(ram[0][TILE] == 0xef && ram[1][TILE] == 0xef && ram[0][ALT] == 0xef && ram[1][ALT] == 0xef);
    stash(0, TILE, word0);
    stash(0, ALT, word1);
    stash(1, TILE, word0);
    stash(1, ALT, word1);
    assert(bus(0, 1, TILE, 0, 0) == expected);
    cfg(0, 0x90, 1, (TILE >> 12) | ((TILE >> 12) << 16)); /* Depth reads select primary. */
    assert(bus(0, 1, TILE, 0, 0) == word0);
}
/* 4x on two chips with the secondary base at the tiled aperture's own page (cfgAALfbCtrl dd6fe000 beside
 * lfbMemoryTileCtrl 002076fe): each chip's two words are one, read twice; the four make the colour. */
static void aa_lfb_one_page(void) {
    fresh();
    snoop();
    unsigned ctrl = TILE | (1u << 26) | (1u << 28) | (2u << 29) | (1u << 31);
    for (unsigned id = 0; id < 2; id++) {
        wr(&chips[id], 0xc, (TILE >> 12) | (1u << 16));
        cfg(id, 0x94, 1, ctrl);
        stash(id, TILE, 0xffff00ff);
    }
    assert(bus(0, 1, TILE, 0, 0) == 0xffff00ff);
}
static void aa_video(void) {
    uint8_t out[4 * W * H];
    fresh();
    for (unsigned i = 0; i < 2; i++) {
        desktop(&chips[i]);
        cfg(i, 0x84, 1, 0);
        cfg(i, 0x88, 1, 0);
    }
    cfg(0, 0x80, 1, (1u << 12) | (1u << 4) | 1); /* Local plus bus, divided by two. */
    cfg(1, 0x80, 1, 3);
    for (unsigned j = 0; j < W * H; j++) {
        stash(0, 4 * j, 0x102030);
        stash(1, 4 * j, 0x203040);
    }
    assert(pt_vsa100_pair_rgba(&board, out, sizeof out, W * 4));
    for (unsigned j = 0; j < W * H; j++)
        assert(out[4 * j] == 0x18 && out[4 * j + 1] == 0x28 && out[4 * j + 2] == 0x38);
    cfg(1, 0x80, 1, 0);
    assert(!pt_vsa100_pair_rgba(&board, out, sizeof out, W * 4));
}
/* The slave whose lines go over the SLI wire retraces with the master, whatever its own pixel clock (left at
 * power-on, its frames came apart from the master's in bands). */
static void genlock(void) {
    fresh();
    for (unsigned i = 0; i < 2; i++) {
        desktop(&chips[i]);
        wr(&chips[i], 0x40, i ? 0x5a03 : 0x2c03);
    }
    cfg(0, 0x80, 1, 1 | (2u << 4));
    cfg(1, 0x80, 1, 3);
    pt_vsa100_pair_clock(&board, 1000);
    uint64_t m = chips[0].retraces, s = chips[1].retraces;
    pt_vsa100_pair_clock(&board, 1000 + 500000000ull);
    assert(chips[0].retraces - m >= 10 && chips[1].retraces - s == chips[0].retraces - m);
    cfg(1, 0x80, 1, 0); /* off the wire: its own timing again */
    m = chips[0].retraces, s = chips[1].retraces;
    pt_vsa100_pair_clock(&board, 1000 + 1000000000ull);
    assert(chips[1].retraces - s != chips[0].retraces - m);
    puts("genlock: the slave retraces with the master");
}
static void rendered_aa(void) {
    fresh();
    snoop();
    for (unsigned i = 0; i < 2; i++) {
        PtVsa100 *v = &chips[i];
        desktop(v);
        wr(v, 0xc, (TILE >> 12) | (1u << 16));
        cfg(i, 0x94, 1, ALT | (1u << 28) | (2u << 29) | (1u << 31));
        reg(v, 0x118, 8);
        reg(v, 0x11c, 8);
        reg(v, 0x1ec, TILE);
        reg(v, 0x1f0, 0x8001);
        reg(v, 0x1ec, 0x80000000 | ALT);
        reg(v, 0x210, (1u << 28) | (i == 0 ? 8u << 14 : 0));
        reg(v, 0x20, 255 * 4096);
        reg(v, 0x30, 255 * 4096);
        reg(v, 0x08, 0);
        reg(v, 0x0c, 0);
        reg(v, 0x10, 8 * 16);
        reg(v, 0x14, 0);
        reg(v, 0x18, 0);
        reg(v, 0x1c, 8 * 16);
        reg(v, 0x80, 0);
    }
    /* Present the same four render samples through the two video processors and their digital link. */
    for (unsigned i = 0; i < 2; i++) {
        PtVsa100 *v = &chips[i];
        wr(v, 0x98, 8 | (8u << 12));
        wr(v, 0xe4, TILE);
        wr(v, 0xe8, 1 | (1u << 16));
        wr(v, 0x5c, 0x81 | 256 | 1024 | 2048 | (3u << 18) | (3u << 21) | (3u << 24));
        wr(v, 0x9c, 0);
        wr(v, 0xa0, 7 | (7u << 12));
        reg(v, 0x250, ALT);
        reg(v, 0x128, 0);
        cfg(i, 0x84, 1, 0);
        cfg(i, 0x88, 1, 0);
        cfg(i, 0x80, 1, i ? 11 : 9 | (1u << 4) | (2u << 12));
    }
    uint8_t rgba[8 * 8 * 4];
    assert(pt_vsa100_pair_rgba(&board, rgba, sizeof rgba, 8 * 4));
    /* Four actual renderer sub-samples. The half-pixel shift moves only one over the diagonal. */
    for (unsigned y = 0; y < 8; y++)
        for (unsigned x = 0; x < 8; x++) {
            uint32_t want = x + y < 7 ? 0xffff0000 : x + y == 7 ? 0x3f3f0000 : 0;
            uint32_t got = bus(0, 1, TILE + 1024 * y + 4 * x, 0, 0);
            assert(got == want);
            const uint8_t *pixel = rgba + (y * 8 + x) * 4;
            assert(pixel[0] == (want >> 16 & 255) && !pixel[1] && !pixel[2] && pixel[3] == 255);
        }
    printf("4x AA diagonal: inside %08x, edge %08x, outside %08x\n", bus(0, 1, TILE + 4 * 6, 0, 0),
           bus(0, 1, TILE + 4 * 7, 0, 0), bus(0, 1, TILE + 1024 + 4 * 7, 0, 0));
}
static void mirrored_fifo(void) {
    fresh();
    snoop();
    for (unsigned id = 0; id < 2; id++) {
        bus(id, 0, 0x80020, 1, 4);
        bus(id, 0, 0x8002c, 1, 0x4000);
        bus(id, 0, 0x80034, 1, 0x3ffc);
        bus(id, 0, 0x8003c, 1, 0x3ffc);
        bus(id, 0, 0x80024, 1, 0x100);
    }
    bus(0, 1, 0x4000, 1, 1 | (1u << 16) | (0x51u << 3)); /* color0, offset 0x144 */
    bus(0, 1, 0x4004, 1, 0xffaa4488);
    assert(bus(0, 0, 0x80044, 0, 0) == 2 && bus(1, 0, 0x80044, 0, 0) == 2);
    assert(pt_vsa100_pair_service(&board, 2) == 2);
    assert(bus(0, 0, 0x200144, 0, 0) == 0xffaa4488 && bus(1, 0, 0x200144, 0, 0) == 0xffaa4488);
    /* Isolated direct graphics register writes target the addressed PCI function. */
    bus(1, 0, 0x200144, 1, 0x11111111);
    assert(bus(0, 0, 0x200144, 0, 0) == 0xffaa4488);
}
/* A ring bumped by software, driven the way Mac OS 9's 3dfx 2D driver drives it (3dfx Graphics Accelerator, 'accl'
 * 1): the room is read from cmdRdPtrL alone - above the writer: up to it, else free to the end - and the wrap is a JMP
 * bumped by itself. Nothing here calls the service: the card runs what is bumped. Each packet sets colorBack to its
 * number; up to a third of the ring is bumped at once, as a window's pixels are. */
static void bumped_ring(unsigned id) {
    enum { RING = 0x4000, BYTES = 2 * 4096 };
    const unsigned FIFO = 0x80000 + id * 0x30;
    fresh();
    bus(0, 0, FIFO + 0x20, 1, RING >> 12);
    bus(0, 0, FIFO + 0x2c, 1, RING);
    bus(0, 0, FIFO + 0x34, 1, RING - 4);
    bus(0, 0, FIFO + 0x3c, 1, RING - 4);
    bus(0, 0, FIFO + 0x24, 1, 0x501); /* two pages, enabled, in the frame buffer, bumped by software */
    unsigned ptr = RING, last = RING, seed = 1;
    for (unsigned k = 1; k < 30000; k++) {
        if (ptr + 8 > RING + BYTES - 32) {
            bus(0, 1, ptr, 1, 3u << 3 | RING << 4);
            bus(0, 0, FIFO + 0x28, 1, (ptr + 4 - last) / 4);
            last = ptr = RING;
        }
        unsigned rp = bus(0, 0, FIFO + 0x2c, 0, 0);
        assert((rp > ptr ? rp - ptr : RING + BYTES - ptr) >= 8); /* the driver would wait, and nothing else runs it */
        bus(0, 1, ptr, 1, 1u << 16 | (0x800u | 0x60 / 4) << 3 | 1);
        bus(0, 1, ptr + 4, 1, k);
        ptr += 8;
        seed = seed * 1103515245u + 12345u;
        if ((seed >> 16) % 700 == 0 || ptr - last > BYTES / 3) {
            bus(0, 0, FIFO + 0x28, 1, (ptr - last) / 4);
            last = ptr;
            assert(bus(0, 0, 0x100060, 0, 0) == k && bus(0, 0, FIFO + 0x2c, 0, 0) == ptr &&
                   bus(0, 0, FIFO + 0x44, 0, 0) == 0);
        }
    }
    assert(!chips[0].fifo[id].fault);
}
/* A hidden slave placed by the driver: function 0's BAR covers both chips, each decodes 32 MiB of BAR0 (cfgPciDecode
 * 0x45), the slave's BAR0 right past the master's part. Past its decode the master does not answer; with the slave's
 * memory off nothing does. */
static void hidden_slave(void) {
    fresh();
    cfg(0, 0x48, 1, 0x45);
    cfg(1, 0x48, 1, 0x45);
    cfg(0, 0x40, 1, 0x701); /* base address writes on, as the driver does */
    cfg(1, 0x40, 1, 0x701);
    cfg(0, 0x10, 1, 0xd0000000);
    cfg(1, 0x10, 1, 0xd2000000);
    bus(0, 0, 0x200144, 1, 0x11111111);
    bus(0, 0, 0x2000000 + 0x200144, 1, 0x22222222);
    assert(bus(0, 0, 0x200144, 0, 0) == 0x11111111 && bus(1, 0, 0x200144, 0, 0) == 0x22222222);
    assert(bus(0, 0, 0x2000000 + 0x200144, 0, 0) == 0x22222222);
    cfg(1, 4, 1, 0);
    uint32_t x = 0x33333333;
    assert(pt_vsa100_pair_mmio(&board, 0, 0, 0x2000000 + 0x200144, 4, 1, &x) == PT_VSA_UNMAPPED);
    cfg(1, 4, 1, 3);
    assert(bus(0, 0, 0x200144, 0, 0) == 0x11111111 && bus(1, 0, 0x200144, 0, 0) == 0x22222222);
}
/* 3dfx's Mac OS 9 driver (Unreal Tournament 348): the slave's BARs its own, both BARs snooped (cfgInitEnable as the
 * driver writes it), and nothing written to the slave but its video. With snoop_bar0 the master's command FIFO
 * set-up and 3D registers reach the slave too; without it only the init registers do. */
static void mac_bar0_snoop(void) {
    for (unsigned all = 0; all < 2; all++) {
        fresh();
        board.snoop_bar0 = all;
        cfg(0, 0x10, 1, 0x90000000);
        cfg(0, 0x14, 1, 0xa0000000);
        cfg(1, 0x10, 1, 0x92000000);
        cfg(1, 0x14, 1, 0x98000000);
        cfg(0, 0x48, 1, 0x15);
        cfg(1, 0x48, 1, 0x0a005445);
        cfg(0, 0x40, 1, 0x16000b01);
        cfg(1, 0x40, 1, 0x43207f01);
        bus(0, 0, 0x14, 1, 0x02608001); /* miscInit1: an init register, snooped either way */
        bus(0, 0, 0x80020, 1, 0x18); /* cmdFifoBaseAddr0 */
        bus(0, 0, 0x200118, 1, 0x00010280); /* clipLeftRight */
        assert(chips[1].io[0x14 / 4] == 0x02608001);
        assert(chips[0].cmd[0x20 / 4] == 0x18 && chips[1].cmd[0x20 / 4] == (all ? 0x18u : 0));
        assert(chips[0].r3[0x118 / 4] == 0x00010280 && chips[1].r3[0x118 / 4] == (all ? 0x00010280u : 0));
    }
    board.snoop_bar0 = 0;
}
int main(void) {
    hidden_slave();
    fresh();
    assert((cfg(0, 0xc, 0, 0) & 0x800000) && cfg(1, 0, 0, 0) == 0x0009121a && (cfg(1, 8, 0, 0) >> 24) == 4);
    bus(1, 0, 0x38, 1, 1);
    assert((bus(1, 0, 0x38, 0, 0) & 0x1f8400) == 0x1c8400);
    shown();
    bands(1);
    bands(2);
    bands(4);
    tiled_lfb(1);
    tiled_lfb(2);
    tiled_lfb(4);
    tiled_lfb_high();
    aa_video();
    genlock();
    rendered_aa();
    mirrored_fifo();
    bumped_ring(0);
    bumped_ring(1);
    aa_lfb(2, 0x10203040, 0x40506070, 0x28384858);
    aa_lfb(0, 0xf800001f, 0x07e0f800, 0x7be0780f);
    aa_lfb(1, 0x7c00001f, 0x03e07c00, 0x3de03c0f);
    aa_lfb_one_page();
    mac_bar0_snoop();
    puts("VSA pair: PCI, tiled bus writes and reads, SLI, AA RGB and depth, a bumped ring passed");
}
