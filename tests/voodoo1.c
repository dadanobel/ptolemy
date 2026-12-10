/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "pt_voodoo1.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static PtVoodoo1 card;
static uint8_t frame[PT_V1_RAM], texture[PT_V1_RAM];
static const uint32_t v1_base = 0x9a000000;
static uint32_t cf(unsigned offset, unsigned size, int write, uint32_t value) {
    assert(pt_voodoo1_config(&card, offset, size, write, &value) == PT_V1_OK);
    return value;
}
static void wr(unsigned offset, uint32_t value) {
    assert(pt_voodoo1_mmio(&card, v1_base + offset, 4, 1, &value) == PT_V1_OK);
}
static uint32_t rd(unsigned offset) {
    uint32_t value = 0;
    assert(pt_voodoo1_mmio(&card, v1_base + offset, 4, 0, &value) == PT_V1_OK);
    return value;
}
static void flush(void) {
    while (pt_voodoo1_service(&card, 128)) {
    }
    assert(card.pci_count == 0 && card.mem_count == 0);
}
static void fresh(void) {
    memset(frame, 0, sizeof(frame));
    memset(texture, 0, sizeof(texture));
    assert(pt_voodoo1_init(&card, frame, sizeof(frame), texture, sizeof(texture)));
    cf(0x10, 4, 1, v1_base);
    cf(4, 2, 1, 2);
    cf(0x40, 4, 1, 3);
    wr(0x214, 10u << 4 | 8);
    wr(0x218, 150u << 11);
    wr(0x21c, 479u << 22);
    wr(0x20c, 480u << 16 | 639);
    wr(0x118, 640);
    wr(0x11c, 480);
    flush();
}

static void identity(void) {
    uint32_t v = 0;
    assert(!pt_voodoo1_init(&card, frame, PT_V1_RAM - 1, texture, PT_V1_RAM));
    assert(pt_voodoo1_init(&card, frame, sizeof(frame), texture, sizeof(texture)));
    assert(cf(0, 2, 0, 0) == 0x121a && cf(2, 2, 0, 0) == 1 && cf(8, 4, 0, 0) == 2);
    assert(cf(0x3c, 2, 0, 0) == 0x0105);
    assert(pt_voodoo1_mmio(&card, 0xff000000, 4, 0, &v) == PT_V1_UNMAPPED);
    cf(0x10, 4, 1, ~0u);
    assert(cf(0x10, 4, 0, 0) == 0xff000000);
    cf(0x13, 1, 1, v1_base >> 24);
    assert(cf(0x10, 4, 0, 0) == v1_base);
    cf(4, 1, 1, 0xff);
    assert(cf(4, 4, 0, 0) == 2);
    assert(pt_voodoo1_mmio(&card, 0xff000000, 4, 0, &v) == PT_V1_UNMAPPED);
    assert(pt_voodoo1_mmio(&card, v1_base, 2, 0, &v) == PT_V1_BAD_ACCESS);
    assert(pt_voodoo1_mmio(&card, v1_base, 0, 0, &v) == PT_V1_BAD_ACCESS);
    assert(pt_voodoo1_config(&card, 255, 2, 0, &v) == PT_V1_BAD_ACCESS);
    assert(cf(0x4c, 4, 0, 0) == 0x0ffff07f && rd(0) == 0x0ffff07f);
    assert(pt_voodoo1_vga_pass(&card));
    uint32_t old = rd(0x218);
    wr(0x218, 0x55550000);
    assert(rd(0x218) == old);
    cf(0x40, 1, 1, 1);
    wr(0x218, 0x55550000);
    assert(rd(0x218) == 0x55550000);
    wr(0x144, 0xabcdef);
    flush();
    assert(rd(0x144) == 0);
    cf(0x40, 1, 1, 0x13); /* snoop register 0, memory write (R/W selector zero) */
    assert(rd(0x210) == 0x410 && !(rd(0x21c) & 0x1000)); /* the strap the guest's library keys the polarity on */
    wr(0x210, rd(0x210) | 1);
    assert(!pt_voodoo1_vga_pass(&card));
    cf(0x44, 4, 1, 0x12345000);
    pt_voodoo1_snoop(&card, 0x12345001, 0, 0);
    assert(!pt_voodoo1_vga_pass(&card));
    pt_voodoo1_snoop(&card, 0x12345002, 0, 1);
    assert(pt_voodoo1_vga_pass(&card));
    cf(0x40, 4, 1, 0x383);
    cf(0x48, 4, 1, 0x3c7); /* snoop register 1, I/O read */
    wr(0x210, rd(0x210) | 1);
    pt_voodoo1_snoop(&card, 0x3c7, 1, 1);
    pt_voodoo1_snoop(&card, 0x3c6, 1, 0);
    assert(!pt_voodoo1_vga_pass(&card));
    pt_voodoo1_snoop(&card, 0x3c7, 1, 0);
    assert(pt_voodoo1_vga_pass(&card));
    wr(0x144, 0xabcdef);
    assert(rd(0x144) == 0);
    assert((rd(0x1000) & 512) != 0);
    assert(rd(0x144) == 0xabcdef);
    cf(0x10, 4, 1, 0x8bcccccc);
    assert(pt_voodoo1_mmio(&card, v1_base, 4, 0, &v) == PT_V1_UNMAPPED);
    assert(pt_voodoo1_mmio(&card, 0x8b000000, 4, 0, &v) == PT_V1_OK);
}

static void dac_probe(void) {
    fresh();
    cf(0x40, 1, 1, 7);
    /* TechWorks SST1 probe selects PLL slots B, 1 and 7 through DAC port 7. */
    const unsigned addresses[] = {11, 1, 7};
    const unsigned expected[] = {0x2eu << 8 | 0x79, 0x49u << 8 | 0x55, 0x29u << 8 | 0x71};
    for (unsigned i = 0; i < 3; i++) {
        wr(0x22c, 0x700 | addresses[i]);
        wr(0x22c, 0xd00);
        unsigned m = rd(0x218);
        wr(0x22c, 0xd00);
        assert((m | (rd(0x218) << 8)) == expected[i]);
    }
    wr(0x22c, 0x403);
    wr(0x22c, 0x512);
    wr(0x22c, 0x534);
    wr(0x22c, 0x703);
    wr(0x22c, 0xd00);
    assert(rd(0x218) == 0x12);
    wr(0x22c, 0xd00);
    assert(rd(0x218) == 0x34);
    cf(0x40, 1, 1, 3);
    assert(rd(0x218) == 150u << 11);
}

static void register_decode(void) {
    fresh();
    wr(0x1008, 0x42); /* Address a missing TREX; all vertex coords reach TREX 0. */
    wr(0x1104, 0xcafe);
    wr(0x112c, 0xaabbaabb);
    flush();
    assert(card.setup[1][2] == 0x42 && !card.setup[0][2]);
    assert(card.trex[0x104 / 4] == 0xcafe && !rd(0x104) && !rd(0x12c));
    wr(0x130, 0xaabbaabb);
    flush();
    assert(!rd(0x130));
    wr(0x8144, 0xdeadbeef);
    flush();
    assert(rd(0x144) == 0xdeadbeef);
    wr(0x8144 + 0x800, 0x11);
    flush();
    assert(rd(0x144) == 0xdeadbeef);
    wr(0x210, rd(0x210) | 8);
    wr(0x200144, 0x12345678);
    flush();
    assert(rd(0x144) == 0x78563412);
    wr(0x21c, rd(0x21c) | 1);
    /* Remapped startG (0x2c) must update regular FBI startG, not startZ. */
    wr(0x20002c, 0x00001000);
    flush();
    assert(card.setup[0][0x24 / 4] == 0x100000 && card.setup[0][0x2c / 4] == 0);
}

static void lfb_formats(void) {
    enum {
        L = 0x400000,
        MODE = 0x114
    };
    /* Each lane pattern encodes opaque red. Readback is in the native color lanes. */
    static const uint32_t pixels[9][4] = {{0xf800, 0x001f, 0xf800, 0x001f},
                                          {0x7c00, 0x001f, 0xf800, 0x003e},
                                          {0xfc00, 0x801f, 0xf801, 0x003f},
                                          {0x00ff0000, 0x000000ff, 0xff000000, 0x0000ff00},
                                          {0x5aff0000, 0x5a0000ff, 0xff00005a, 0x0000ff5a},
                                          {0x2468f800, 0x2468001f, 0x2468f800, 0x2468001f},
                                          {0x24687c00, 0x2468001f, 0x2468f800, 0x2468003e},
                                          {0x2468fc00, 0x2468801f, 0x2468f801, 0x2468003f},
                                          {0x13572468, 0x13572468, 0x13572468, 0x13572468}};
    const unsigned formats[] = {0, 1, 2, 4, 5, 12, 13, 14, 15};
    for (unsigned i = 0; i < 9; i++)
        for (unsigned lane = 0; lane < 4; lane++) {
            fresh();
            unsigned fmt = formats[i];
            wr(MODE, fmt | (lane << 9));
            wr(L, pixels[i][lane]);
            wr(MODE, 0);
            assert((rd(L) & 65535) == (fmt == 15 ? 0 : 0xf800));
            wr(MODE, 2 << 6);
            assert(rd(L) == (fmt == 15 ? 0x13572468 : fmt >= 12 ? 0x2468 : 0));
            if (fmt == 2 || fmt == 5 || fmt == 14) {
                wr(0x110, 1u << 18);
                wr(MODE, fmt | lane << 9);
                wr(L, pixels[i][lane]);
                wr(MODE, 2 << 6);
                assert((rd(L) & 65535) == (fmt == 5 ? 0x5a : 0xff));
            }
        }
}

static void lfb_performance_stats(void) {
    const unsigned lfb = 0x400000, pixels_in = 0x14c, pixels_out = 0x15c;
    fresh();
    wr(lfb, 0x07e0f800); /* Two RGB565 pixels, even with the RGB pipeline mask clear. */
    assert(rd(lfb) == 0x07e0f800 && rd(pixels_out) == 2);
    uint32_t half = 0x001f;
    assert(pt_voodoo1_mmio(&card, v1_base + lfb + 2, 2, 1, &half) == PT_V1_OK);
    assert(rd(lfb) == 0x001ff800 && rd(pixels_out) == 3);
    wr(0x114, 4); /* One RGB888 pixel per word. */
    wr(lfb, 0x00ffffff);
    assert(rd(lfb) == 0x001fffff && rd(pixels_out) == 4);
    wr(0x114, 15 | (2u << 6)); /* Depth-only bypass writes target the auxiliary buffer. */
    wr(lfb, 0x45670123);
    assert(rd(lfb) == 0x45670123 && rd(pixels_out) == 4 && rd(pixels_in) == 0);
    wr(0x120, 1);
    flush();
    assert(rd(pixels_out) == 0);
}

static void endian_and_alias(void) {
    fresh();
    const unsigned l = 0x400000;
    uint32_t v = 0x93a4;
    wr(0x114, (1u << 12));
    wr(l, 0x24681357);
    wr(0x114, 0);
    assert(rd(l) == 0x57136824);
    wr(0x114, (1u << 12) | (1u << 11));
    wr(l, 0xa1b2c3d4);
    wr(0x114, 0);
    assert(rd(l) == 0xb2a1d4c3);
    wr(0x114, 1u << 15);
    assert(rd(l) == 0xd4c3b2a1);
    wr(0x114, (1u << 15) | (1u << 16));
    assert(rd(l) == 0xa1b2c3d4);
    wr(0x114, 0);
    assert(pt_voodoo1_mmio(&card, v1_base + l + 2, 2, 1, &v) == PT_V1_OK);
    assert(rd(l) == 0x93a4d4c3);
    wr(0x114, 1u << 11);
    v = 0x1234;
    assert(pt_voodoo1_mmio(&card, v1_base + l + 2, 2, 1, &v) == PT_V1_OK);
    wr(0x114, 0);
    assert(rd(l) == 0x93a41234);
    wr(0x114, 5 | (1u << 11));
    wr(l, 0x99ff0000);
    wr(0x114, 0);
    assert((rd(l) & 65535) == 0xf800);

    /* Raw address decoding has 1024 logical pixels per row in both access widths. */
    wr(0x114, 5);
    wr(l + 4096, 0xff0000ff);
    wr(0x114, 0);
    assert((rd(l + 2048) & 65535) == 31);
    wr(0x114, 1u << 13);
    wr(l + 2048 * 478, 0x00f100f2);
    wr(0x114, 0);
    assert(rd(l + 2048) == 0x00f100f2);
    wr(0x114, 16);
    wr(l, 0x11223344);
    wr(0x114, 64);
    assert(rd(l) == 0x11223344);
    /* 256 4KiB pages per color buffer: bank 2 wraps at 2 MiB. */
    wr(0x218, 256u << 11);
    wr(0x114, 15);
    wr(l, 0x32517684);
    wr(0x114, 0);
    assert(rd(l) == 0x32517684);
}

static void fbi_memory_probe(void) {
    fresh();
    /* An 800x600 aux surface crosses the second, absent 256K x 64 EDO bank. */
    wr(0x214, (13u << 4) | 8);
    wr(0x218, (247u << 11) | (1u << 20) | 2);
    wr(0x114, 0x8f);
    wr(0x432100, 0xdead);
    wr(0x400000, 0);
    wr(0x52be3c, 0xffff);
    wr(0x464190, 0x55aa);
    wr(0x40a028, 0xffff);
    wr(0x4c8320, 0);
    assert(rd(0x432100) != 0xdead);
    /* 640x480 at 150 pages per buffer: the two populated color surfaces differ. */
    wr(0x214, (10u << 4) | 8);
    wr(0x218, (150u << 11) | (1u << 20) | 2);
    wr(0x114, 0);
    wr(0x432064, 0xdead);
    wr(0x400000, 0);
    wr(0x4efcfc, 0xffff);
    wr(0x114, 0x10);
    wr(0x4da164, 0xaa55);
    wr(0x40a028, 0);
    wr(0x4c8320, 0xffff);
    assert(rd(0x432064) == 0xdead);
    wr(0x114, 0x40);
    assert(rd(0x4da164) == 0xaa55);
}

static void queue_and_display(void) {
    fresh();
    wr(0x114, 0);
    wr(0x400000, 0xf800);
    wr(0x114, 16);
    wr(0x400000, 0x001f);
    wr(0x114, 0);
    assert(rd(0x400000) == 0xf800);
    wr(0x128, 3);
    assert((rd(0) >> 28) == 1 && card.front == 0);
    uint32_t word = 0;
    assert(pt_voodoo1_mmio(&card, v1_base + 0x400000, 4, 0, &word) == PT_V1_WAIT);
    pt_voodoo1_scan(&card, 480, 1);
    assert(card.front == 0);
    pt_voodoo1_scan(&card, 481, 1);
    assert(card.front == 0);
    pt_voodoo1_scan(&card, 0, 0);
    pt_voodoo1_scan(&card, 480, 1);
    assert(rd(0x400000) == 31 && card.pending == 0 && card.front == 1 && rd(0x204) == 0 && !(rd(0) & 64));
    wr(0x228, 0x1f0000ff);
    wr(0x228, 0x200000ff);
    assert(pt_voodoo1_scanout(&card, 0, 0) == 255);
    cf(0xe0, 4, 1, 0);
    pt_voodoo1_scan(&card, 99, 1);
    assert(rd(0x204) == 0 && (rd(0) & 64) && !pt_voodoo1_scanout(&card, 0, 0));
    cf(0xc0, 4, 1, 0);
    pt_voodoo1_scan(&card, 17, 0);
    assert(rd(0x204) == 17 && pt_voodoo1_scanout(&card, 0, 0) == 255);
    wr(0x400000 + 638 * 2, 0x001f0000);
    assert(rd(0x400000 + 638 * 2) == 0x001f0000);
    assert(pt_voodoo1_scanout(&card, 639, 0) == 255);
    assert(pt_voodoo1_scanout(&card, 640, 0) == 0);
    wr(0x214, rd(0x214) | 256);
    wr(0x228, 0x1f000000);
    assert(card.clut[31] == 255 && pt_voodoo1_scanout(&card, 0, 0) == 0);
    wr(0x214, rd(0x214) & ~256u);
    wr(0x218, rd(0x218) | 16);
    wr(0x128, 1);
    flush();
    assert(card.deferred && card.back != card.front && card.back != card.deferred_bank);
    unsigned next = card.deferred_bank;
    pt_voodoo1_scan(&card, 0, 0);
    pt_voodoo1_scan(&card, 480, 1);
    assert(card.front == next && !card.deferred);
}

/* Line-number comparisons and swap sequence used by TechWorks sst1InitClearSwapPending. */
static void driver_scanlines(void) {
    fresh();
    unsigned ready = 0;
    for (unsigned line = 0; line < 525; ++line) {
        pt_voodoo1_scan(&card, line, line >= 490 && line < 492);
        if ((rd(0) & 64) && (rd(0x204) & 4095) <= 100 && (rd(0x204) & 4095) >= 10)
            ++ready;
    }
    assert(ready == 91);
    pt_voodoo1_scan(&card, 10, 0);
    wr(0x128, 1);
    wr(0x120, 0);
    for (unsigned i = 0; i < 17; ++i) {
        wr(0x128, 0);
        wr(0x120, 0);
    }
    pt_voodoo1_service(&card, 128);
    assert(card.pending && card.pci_count);
    pt_voodoo1_scan(&card, 490, 1);
    assert(!card.pci_count && !card.pending);
}

static void video_tick(uint64_t line) {
    pt_voodoo1_clock(&card, line * 31746);
}

static void video_mode(unsigned width, unsigned height, unsigned back, unsigned off, unsigned on) {
    fresh();
    wr(0x208, back << 16);
    wr(0x20c, height << 16 | (width - 1));
    wr(0x224, off << 16 | on);
    unsigned total = off + on, pulses = 0;
    for (unsigned i = 0; i < 2 * total; i++) {
        unsigned phase = i % total, active = phase >= off;
        video_tick(i);
        assert(((rd(0) & 64) == 0) == active);
        assert(rd(0x204) == (active ? 0 : phase)); /* Row zero of the image follows the back porch. */
        pulses += active;
    }
    assert(pulses == 2 * on && card.retraces == 2);
}

static void video_clock(void) {
    video_mode(640, 480, 25, 523, 2);
    video_mode(800, 600, 23, 624, 4);
    fresh();
    wr(0x224, 523u << 16); /* Incomplete timing retains the default frame. */
    video_tick(0);
    video_tick(100);
    wr(0x224, (523u << 16) | 2);
    video_tick(112);
    assert(rd(0x204) == 112);
    wr(0x224, (624u << 16) | 4);
    video_tick(523); /* Finish the old frame before adopting the new period. */
    assert(!(rd(0) & 64) && rd(0x204) == 0);
    video_tick(525);
    assert((rd(0) & 64) && rd(0x204) == 0);
    video_tick(525 + 624);
    assert(!(rd(0) & 64) && card.retraces == 2);
    cf(0xe0, 4, 1, 0);
    video_tick(200000);
    assert((rd(0) & 64) && card.retraces == 2);
    cf(0xc0, 4, 1, 0);
    video_tick(200000);
    assert(!(rd(0) & 64) && card.retraces == 2);
    video_tick(200004);
    assert((rd(0) & 64) && rd(0x204) == 0);
    wr(0x214, rd(0x214) | 256);
    wr(0x128, 1);
    video_tick(300000);
    assert(card.pending == 1 && (rd(0) & 64) && rd(0x204) == 0 && card.retraces == 2);
    wr(0x214, rd(0x214) & ~256u);
    video_tick(300624);
    assert(card.pending == 0 && card.front == 1 && card.retraces == 0);
    video_tick(300628);
    wr(0x128, 5); /* Wait three retraces, then one more for the following swap. */
    wr(0x128, 1);
    video_tick(300628 + 624 + 628);
    assert(card.pending == 2 && card.front == 1);
    video_tick(300628 + 624 + 3 * 628);
    assert(card.pending == 0 && card.front == 1 && card.retraces == 0);
    pt_voodoo1_clock(&card, UINT64_MAX);
    unsigned phase = (unsigned)((UINT64_MAX / 31746 - 300628) % 628);
    assert(rd(0x204) == (phase < 624 ? phase : 0) && card.retraces == 256);
    assert(((rd(0) & 64) == 0) == (phase >= 624));
    video_tick(0); /* A stale timestamp cannot replay a frame. */
    pt_voodoo1_clock(&card, UINT64_MAX);
    assert(card.video_phase == phase && card.retraces == 256);
}

static void backpressure(void) {
    fresh();
    wr(0x128, 1);
    for (unsigned i = 1; i < 64; i++)
        wr(0x144, i);
    uint32_t word = 0x8822;
    assert(pt_voodoo1_mmio(&card, v1_base + 0x144, 4, 1, &word) == PT_V1_WAIT);
    assert((rd(0) & 63) == 0 && card.pci_count == 64);
    pt_voodoo1_scan(&card, 480, 1);
    assert(rd(0x144) == 63 && !card.pci_count);
    fresh();
    wr(0x200, (499u << 18) | (498u << 8) | 8u);
    wr(0x210, rd(0x210) | 8192);
    wr(0x128, 1);
    for (unsigned i = 0; i < 100; i++)
        wr(0x144, i);
    assert(card.mem_count && card.pci_count && (rd(0) >> 12 & 65535) < 65535);
    uint32_t sample = 0;
    assert(pt_voodoo1_mmio(&card, v1_base + 0x400000, 4, 0, &sample) == PT_V1_WAIT);
    pt_voodoo1_scan(&card, 480, 1);
    flush();
    assert(rd(0x144) == 99 && (rd(0) >> 12 & 65535) == 65535);
    /* Disable and move the FIFO with accepted words; they must still retire. */
    pt_voodoo1_scan(&card, 0, 0);
    wr(0x128, 1);
    for (unsigned i = 0; i < 100; i++)
        wr(0x144, 100 + i);
    assert(card.mem_count);
    wr(0x210, rd(0x210) & ~8192u);
    wr(0x200, 0);
    wr(0x148, 0xfade);
    pt_voodoo1_scan(&card, 480, 1);
    flush();
    assert(rd(0x144) == 199 && rd(0x148) == 0xfade);
}

/* Register-level fixtures. Each assertion is on a raw 16-bit LFB word or an FBI counter. */
static uint16_t raster_peek(unsigned plane, unsigned x, unsigned y) {
    wr(0x114, plane << 6);
    flush();
    uint32_t pair = rd(0x400000 + 2048 * y + (x & ~1u) * 2);
    return (uint16_t)(pair >> (16 * (x & 1)));
}

static void raster_bounds(unsigned left, unsigned top, unsigned right, unsigned bottom) {
    wr(0x118, left << 16 | right);
    wr(0x11c, top << 16 | bottom);
}

static void raster_triangle(int ax, int ay, int bx, int by, int cx, int cy) {
    const int coord[6] = {ax, ay, bx, by, cx, cy};
    for (unsigned i = 0; i < 6; ++i)
        wr(8 + 4 * i, (uint32_t)(16 * coord[i]));
    int negative = (bx - ax) * (cy - ay) < (by - ay) * (cx - ax);
    wr(0x080, (uint32_t)negative << 31);
}

static void raster_solid(void) {
    raster_triangle(0, 0, 4, 0, 0, 4);
    raster_triangle(4, 0, 0, 4, 4, 4);
    flush();
}

static void raster_shared_edge(void) {
    fresh();
    wr(0x110, 512);
    wr(0x020, 255u << 12);
    raster_triangle(0, 0, 4, 0, 0, 4);
    flush();
    assert(rd(0x14c) == 6);
    wr(0x020, 0);
    wr(0x028, 255u << 12);
    raster_triangle(4, 0, 0, 4, 4, 4);
    flush();
    assert(rd(0x14c) == 16 && rd(0x15c) == 16);
    for (unsigned y = 0; y < 4; ++y)
        for (unsigned x = 0; x < 4; ++x)
            assert(raster_peek(0, x, y) == (x + y < 3 ? 0xf800 : 0x001f));
}

static void raster_depth_compare(void) {
    fresh();
    wr(0x110, 1536);
    raster_bounds(0, 0, 4, 4);
    wr(0x130, 0x1234);
    wr(0x124, 0);
    wr(0x120, 1);
    wr(0x020, 255u << 12);
    wr(0x02c, 0x1234u << 12);
    wr(0x110, 1536 | 16 | (1 << 5)); /* Less than. */
    raster_solid();
    assert(rd(0x154) == 16 && rd(0x15c) == 0);
    wr(0x110, 1536 | 16 | (2 << 5)); /* Equal. */
    raster_solid();
    assert(rd(0x154) == 16 && rd(0x15c) == 16);
    assert(raster_peek(0, 2, 2) == 0xf800 && raster_peek(2, 2, 2) == 0x1234);
    wr(0x130, 0xfffe); /* Compare to zaColor, but store iterated Z plus signed bias. */
    wr(0x110, 1024 | 16 | (4 << 5) | (1u << 16) | (1u << 20));
    wr(0x02c, 10 << 12);
    raster_solid();
    assert(raster_peek(2, 2, 2) == 8);
    wr(0x110, 1024 | 8 | 16 | (7 << 5));
    wr(0x03c, 0x20000000); /* 1/W = 1/2. */
    raster_solid();
    assert(raster_peek(2, 2, 2) == 0x1000);
    wr(0x03c, 0x10000000);
    raster_solid();
    assert(raster_peek(2, 2, 2) == 0x2000);
}

static uint32_t raster_float(float f) {
    uint32_t bits;
    memcpy(&bits, &f, sizeof bits);
    return bits;
}

static void raster_gradients(void) {
    fresh();
    wr(0x110, 512);
    /* Mix fixed and float aliases on the same set of iterators. */
    wr(0x088, raster_float(0));
    wr(0x00c, 0);
    wr(0x090, raster_float(4));
    wr(0x094, raster_float(0));
    wr(0x018, 0);
    wr(0x09c, raster_float(4));
    wr(0x0a0, raster_float(16));
    wr(0x0c0, raster_float(-8));
    wr(0x064, 8 << 12);
    wr(0x100, 0);
    flush();
    assert(raster_peek(0, 0, 0) == 0x1000);
    assert(raster_peek(0, 1, 0) == 0x0800);
    assert(raster_peek(0, 0, 1) == 0x1040);
    wr(0x104, 1u << 26);
    wr(0x0a0, raster_float(16));
    wr(0x0c0, raster_float(16));
    wr(0x064, 0);
    wr(0x00c, 4); /* A.y = 1/4. */
    wr(0x014, 4);
    wr(0x080, 0);
    flush();
    assert(raster_peek(0, 0, 0) == 0x1800);
    wr(0x080, 0); /* §9.4 modifies the starting registers on each command. */
    flush();
    assert(raster_peek(0, 0, 0) == 0x2000);
}

static void raster_lfb_test(void) {
    fresh();
    raster_bounds(1, 1, 3, 3);
    wr(0x110, 1537);
    wr(0x130, 0xb0112233); /* Defaults for LFB formats without A/Z. */
    wr(0x114, 0x104); /* 0x00RRGGBB through pixel pipeline. */
    wr(0x400000 + 4096, 0x00f80000);
    wr(0x400000 + 4096 + 4, 0x0000fc00);
    flush();
    assert(raster_peek(0, 0, 1) == 0 && raster_peek(0, 1, 1) == 0x07e0);
    assert(raster_peek(2, 1, 1) == 0x2233);
    wr(0x110, 1537 | 2);
    wr(0x134, 0x0000ff);
    wr(0x114, 0x105);
    wr(0x400000 + 4096 + 4, 0xa00000ff);
    flush();
    assert(rd(0x150) == 1 && raster_peek(0, 1, 1) == 0x07e0);

    wr(0x110, 1537 | (1u << 13) | (1u << 18));
    wr(0x114, 0x105);
    wr(0x400000 + 4096 + 4, 0x020000ff);
    wr(0x400000 + 4096 + 4, 0x030000ff);
    flush();
    assert(rd(0x158) == 1 && raster_peek(2, 1, 1) == 3);
    assert(raster_peek(0, 1, 1) == 0x001f);

    wr(0x110, 513);
    wr(0x10c, (0x40u << 24) | (4 << 1) | 1); /* Greater-than alpha test. */
    wr(0x114, 0x105);
    wr(0x400000 + 4096 + 4, 0x40f80000);
    wr(0x400000 + 4096 + 4, 0x41f8fc00);
    flush();
    assert(rd(0x158) == 2 && raster_peek(0, 1, 1) == 0xffe0);
}

static void raster_color_test(void) {
    fresh();
    raster_bounds(0, 0, 4, 4);
    wr(0x110, 512);
    wr(0x148, 0x00102030);
    wr(0x124, 0);
    wr(0x104, 2); /* c_other from color1. */
    wr(0x148, 0x000000ff);
    wr(0x12c, 0x00102030);
    wr(0x108, 33); /* Add constant fog colour, saturate blue. */
    raster_solid();
    assert(raster_peek(0, 1, 2) == 0x111f);

    wr(0x108, 0);
    wr(0x104, 2 | 16 | (1 << 9) | (1 << 14)); /* (other - local) * 1 + local. */
    wr(0x144, 0x00806040);
    wr(0x148, 0x00204060);
    raster_solid();
    assert(raster_peek(0, 1, 2) == 0x220c);
    wr(0x10c, 16 | (4 << 8) | (4 << 12)); /* One times src plus one times dst. */
    wr(0x104, 2);
    wr(0x148, 0x00ff0000);
    raster_solid();
    assert(raster_peek(0, 1, 2) == 0xfa0c);

    wr(0x10c, 0);
    wr(0x03c, 0x20000000); /* compressed W = 0x1000, fog table index 4. */
    wr(0x168, 0xff00);
    wr(0x108, 1);
    wr(0x12c, 0x0000ff00);
    raster_solid();
    assert(raster_peek(0, 1, 2) == 0x07e0);

    wr(0x108, 0);
    wr(0x110, 512 | 4 | (1u << 12));
    wr(0x140, 0x00008000); /* Only (x mod 8, y mod 4) = (0,1). */
    wr(0x148, 0x000000ff);
    raster_solid();
    assert(raster_peek(0, 0, 1) == 0x001f && raster_peek(0, 1, 1) == 0x07e0);
}

static void raster_dither_test(void) {
    fresh();
    raster_bounds(0, 0, 8, 4);
    wr(0x148, 0x00050000);
    for (unsigned pattern = 0; pattern <= 1; ++pattern) {
        wr(0x110, 512 | 256 | (pattern << 11));
        wr(0x124, 0);
        flush();
        unsigned raised = 0, different = 0;
        unsigned period = pattern ? 2 : 4;
        for (unsigned y = 0; y < 4; ++y) {
            for (unsigned x = 0; x < 4; ++x) {
                uint16_t color = raster_peek(0, x, y);
                assert(color == 0 || color == 0x0800);
                assert(color == raster_peek(0, x + period, y));
                raised += color != 0;
                different += color != raster_peek(0, x + 2, y);
            }
        }
        assert(raised > 0 && raised < 16);
        if (!pattern)
            assert(different > 0);
    }
}

static void raster_comparisons(void) {
    /* Columns are source below, equal to and above the reference. */
    static const unsigned passes[8][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0},
                                          {0, 0, 1}, {1, 0, 1}, {0, 1, 1}, {1, 1, 1}};
    fresh();
    raster_bounds(0, 0, 1, 1);
    for (unsigned f = 0; f < 8; ++f) {
        for (unsigned sign = 0; sign < 3; ++sign) {
            unsigned val = 63 + sign;
            wr(0x110, 1536);
            wr(0x148, 0);
            wr(0x130, 64);
            wr(0x124, 0);
            wr(0x110, 1536 | 16 | (f << 5));
            wr(0x114, 256 + 12);
            wr(0x400000, (val << 16) | 0x07e0);
            assert(raster_peek(0, 0, 0) == (passes[f][sign] ? 0x07e0 : 0));
            assert(raster_peek(2, 0, 0) == (passes[f][sign] ? val : 64));
            wr(0x110, 512);
            wr(0x124, 0);
            wr(0x10c, (64u << 24) | (f << 1) | 1);
            wr(0x114, 256 + 5);
            wr(0x400000, (val << 24) | 0xff0000);
            assert(raster_peek(0, 0, 0) == (passes[f][sign] ? 0xf800 : 0));
            wr(0x10c, 0);
        }
    }
}

static void raster_origin_and_rotation(void) {
    fresh();
    wr(0x21c, 3u << 22);
    raster_bounds(0, 0, 2, 1);
    wr(0x110, 512 | (1u << 17));
    wr(0x148, 0x0000ff);
    wr(0x124, 0); /* FASTFILL's rectangle uses the rendering origin. */
    assert(raster_peek(0, 1, 3) == 31 && raster_peek(0, 1, 0) == 0);
    wr(0x110, 513 | (1u << 17));
    wr(0x114, 256 + 5);
    wr(0x400000, 0xff00ff00); /* Physical y=3, outside triangle/LFB clip. */
    wr(0x400000 + 3 * 4096, 0xff00ff00); /* Physical y=0, inside. */
    assert(raster_peek(0, 0, 0) == 0x07e0 && raster_peek(0, 0, 3) == 31);
    wr(0x110, 512 | 4);
    wr(0x140, 0x80000000);
    wr(0x114, 256 + 5);
    wr(0x400000, 0xffff0000);
    wr(0x400004, 0xffff0000);
    assert(raster_peek(0, 0, 0) == 0xf800 && raster_peek(0, 1, 0) == 0);
    assert(rd(0x140) == 2);
}

static void raster_blend_roundtrip(void) {
    fresh();
    raster_bounds(0, 0, 4, 4);
    wr(0x110, 512 | 256);
    wr(0x148, 0x324f19);
    wr(0x124, 0);
    uint16_t before[16];
    for (unsigned i = 0; i < 16; ++i)
        before[i] = raster_peek(0, i & 3, i / 4);
    wr(0x110, 512 | 256 | (1u << 19));
    wr(0x10c, 16 | (4 << 12)); /* AZERO * source + AONE * destination. */
    raster_solid();
    for (unsigned i = 0; i < 16; ++i)
        assert(before[i] == raster_peek(0, i & 3, i / 4));
}

static void raster_area_sign(void) {
    for (unsigned fp = 0; fp < 2; ++fp) {
        unsigned cmd = fp ? 0x100 : 0x080;
        unsigned first = fp ? 0x088 : 0x008;
        uint32_t four = fp ? 0x40800000u : 4u << 4;
        for (unsigned neg = 0; neg < 2; ++neg) {
            fresh();
            wr(0x110, 1536);
            wr(0x020, 255u << 12);
            wr(0x02c, 0x1234u << 12);
            /* Swap the endpoints of the flat top; both windings stay sorted by Y. */
            wr(first, neg ? four : 0);
            wr(first + 8, neg ? 0 : four);
            wr(first + 20, four);
            wr(cmd, ((neg ^ 1u) << 31) | 0x7fffffff);
            wr(0x144, 0xa1b2c3d4);
            flush();
            assert(card.unsupported == 1 && rd(0x144) == 0xa1b2c3d4);
            assert(!(rd(0) & 0x380) && rd(0x14c) == 0 && rd(0x15c) == 0);
            assert(raster_peek(0, 0, 0) == 0 && raster_peek(2, 0, 0) == 0);
            wr(cmd, (neg << 31) | 0x7fffffff);
            flush();
            assert(card.unsupported == 1 && rd(0x14c) == 6 && rd(0x15c) == 6);
            assert(raster_peek(0, 0, 0) == 0xf800 && raster_peek(2, 0, 0) == 0x1234);
            wr(first + 8, neg ? four : 0); /* A = B. Neither sign draws. */
            wr(cmd, 0);
            wr(cmd, 1u << 31);
            flush();
            assert(card.unsupported == 1 && rd(0x15c) == 6);
        }
    }
}

static void raster_diagnostics(void) {
    fresh();
    wr(0x110, 512);
    wr(0x104, 5 << 10); /* Reserved active colour multiplier. */
    raster_triangle(0, 0, 4, 0, 0, 4);
    flush();
    assert(card.unsupported == 1 && rd(0x15c) == 0);
    wr(0x114, 256);
    wr(0x400000, 0xf800f800);
    flush();
    assert(card.unsupported == 2 && rd(0x15c) == 0);
    wr(0x114, 0); /* Raw LFB bypasses the invalid colour multiplier. */
    wr(0x400000, 0xf800f800);
    assert(raster_peek(0, 0, 0) == 0xf800 && card.unsupported == 2);
    wr(0x104, (5 << 10) | (1 << 8)); /* Multiplier input is forced to zero. */
    raster_triangle(0, 0, 4, 0, 0, 4);
    flush();
    assert(card.unsupported == 2 && rd(0x15c) != 0);
}

static void raster_cpu_gpu_order(void) {
    fresh();
    wr(0x110, 512);
    wr(0x020, 255u << 12);
    raster_triangle(0, 0, 4, 0, 0, 4);
    assert(raster_peek(0, 0, 0) == 0xf800);
    wr(0x114, 0);
    wr(0x400000, 0x001f001f);
    wr(0x10c, 16 | (4 << 8) | (4 << 12)); /* Add the red source to the CPU's blue. */
    raster_triangle(0, 0, 4, 0, 0, 4);
    assert(raster_peek(0, 0, 0) == 0xf81f);
    assert(raster_peek(0, 2, 0) == 0xf800);
}

/* The Mac Glide board probe calibrates R5 and G6 independently over a 4x4 cell. */
static void raster_dither_calibration(void) {
    unsigned char seen_r[16 * 31 + 1] = {0}, seen_g[16 * 63 + 1] = {0};
    fresh();
    wr(0x104, 2); /* color1 as RGB source. */
    wr(0x110, 512 | 256); /* Front buffer, ordered 4x4 dither. */
    for (unsigned level = 0; level < 256; ++level) {
        wr(0x148, level * 0x010101);
        raster_triangle(0, 0, 36, 0, 0, 36);
        flush();
        unsigned r = 0, g = 0, b = 0;
        for (unsigned y = 0; y < 4; ++y) {
            for (unsigned x = 0; x < 4; ++x) {
                uint16_t p = raster_peek(0, x, y);
                r += p >> 11;
                g += (p >> 5) & 63;
                b += p & 31;
            }
        }
        assert(r == b);
        assert(!seen_r[r] && !seen_g[g]);
        seen_r[r] = seen_g[g] = 1;
        if (level == 0)
            assert(r == 0 && g == 0);
        if (level == 255)
            assert(r == 16 * 31 && g == 16 * 63);
    }
}

static void raster_lfb_depth_origin(void) {
    fresh();
    wr(0x21c, 3u << 22);
    wr(0x110, 0);
    wr(0x114, 12 | (1u << 13)); /* Raw RGB+Z follows the LFB origin, ignores masks. */
    wr(0x400000, 0x0064f800);
    assert(raster_peek(0, 0, 3) == 0xf800 && raster_peek(2, 0, 3) == 100);
    assert(raster_peek(0, 0, 0) == 0 && raster_peek(2, 0, 0) == 0);
    wr(0x114, (2u << 6) | (1u << 13) | 256); /* Reads always follow the LFB origin. */
    flush();
    assert((rd(0x400000) & 65535) == 100);
    wr(0x110, 1536 | 16 | (1u << 5) | (1u << 17)); /* Render origin inverted, Z less. */
    wr(0x114, 12 | 256);
    wr(0x400000, 0x006407e0); /* Equal depth: rejected. */
    wr(0x400000, 0x006307e0); /* Smaller depth: accepted. */
    assert(raster_peek(0, 0, 3) == 0x07e0 && raster_peek(2, 0, 3) == 99);
    assert(rd(0x154) == 1);
    wr(0x130, 0x7f004000);
    wr(0x148, 0x000000ff);
    wr(0x110, 1536 | (1u << 18)); /* Depth-only format supplies color1/zaColor alpha. */
    wr(0x114, 15 | 256 | (1u << 13)); /* Pipelined writes ignore the LFB origin. */
    wr(0x400000, 0x80008000);
    assert(raster_peek(0, 0, 0) == 31 && raster_peek(2, 0, 0) == 0x7f);
    wr(0x110, 1024 | 8);
    wr(0x114, 12 | 256);
    wr(0x400000, 0x80000000); /* W from incoming Z: 1/2. */
    assert(raster_peek(2, 0, 0) == 0x1000);
    wr(0x114, 12 | 256 | (1u << 14)); /* W from zaColor: 1/4. */
    wr(0x400000, 0x80000000);
    assert(raster_peek(2, 0, 0) == 0x2000);
}

static void test_raster(void) {
    raster_shared_edge();
    raster_depth_compare();
    raster_gradients();
    raster_lfb_test();
    raster_color_test();
    raster_dither_test();
    raster_comparisons();
    raster_origin_and_rotation();
    raster_blend_roundtrip();
    raster_area_sign();
    raster_diagnostics();
    raster_cpu_gpu_order();
    raster_dither_calibration();
    raster_lfb_depth_origin();
}
/* All writes and draws use the PCI aperture. Only the upload layout checks
 * inspect the RAM supplied by the caller, independently of texture sampling. */
enum {
    T_UPLOAD = 0x800000,
    T_LOCAL = (1u << 18) | (1u << 27)
};

static void tex_scene(void) {
    fresh();
    wr(0x104, (1u << 27) | 5); /* RGB and alpha from TREX. */
    wr(0x110, (1u << 18) | 1536); /* RGB565 and auxiliary alpha. */
    wr(0x008, 0);
    wr(0x00c, 0);
    wr(0x010, 64);
    wr(0x014, 0);
    wr(0x018, 0);
    wr(0x01c, 64);
    wr(0x03c, 1u << 30);
}

static void tex_point(int32_t s, int32_t t) {
    wr(0x034, (uint32_t)s);
    wr(0x038, (uint32_t)t);
    wr(0x080, 0);
    wr(0x114, 0);
}

static void tex_expect(uint32_t argb) {
    uint32_t rgb565 = ((argb >> 8) & 0xf800) | ((argb >> 5) & 0x07e0) | ((argb >> 3) & 31);
    assert((rd(0x400000) & 65535) == rgb565);
    wr(0x114, 2u << 6); /* Read auxiliary plane. */
    assert((rd(0x400000) & 255) == (argb >> 24));
    wr(0x114, 0);
}

static void tex_word(unsigned addr, uint32_t expected) {
    flush();
    for (unsigned lane = 0; lane < 4; ++lane)
        assert(texture[(addr + lane) & (PT_V1_RAM - 1)] == (uint8_t)(expected >> (8 * lane)));
}

static void test_trex_upload_layout(void) {
    fresh();
    wr(0x300, 3u << 8); /* Legacy four-byte words, even address. */
    wr(0x30c, 4); /* 8-byte texture-base units. */
    wr(T_UPLOAD + 8, 0xbadc1234);
    tex_word(36, 0xbadc1234);
    wr(T_UPLOAD + 12, 0x67542301); /* S[1] discarded for eight-bit texels. */
    tex_word(36, 0x67542301);
    wr(0x300, (3u << 8) | (1u << 31));
    wr(T_UPLOAD + 8, 0x23456789);
    tex_word(40, 0x23456789);
    wr(T_UPLOAD + (1u << 21) + 8, 0xaabbccdd);
    tex_word(40, 0x23456789); /* Only TREX0 is installed. */

    static const uint32_t lane_words[] = {0x1234abcd, 0xcdab3412, 0xabcd1234, 0x3412cdab};
    for (unsigned i = 0; i < 4; ++i) {
        wr(0x304, i << 25);
        wr(T_UPLOAD, 0x1234abcd);
        tex_word(32, lane_words[i]);
    }
    /* SST-1 §8, p.82 example 1. Virtual level zero wraps. */
    wr(0x300, 10u << 8);
    wr(0x304, 0);
    wr(0x30c, (0x10u - 0x4000u) & 0x7ffffu);
    wr(T_UPLOAD + (1u << 17), 0xfe012345);
    tex_word(0x80, 0xfe012345);
    /* Multibase: LOD 3-8 share a base, 64-byte stride between rows of level 3. */
    wr(0x304, 1u << 24);
    wr(0x318, 9);
    wr(T_UPLOAD + (3u << 17) + 512, 0x7ead3412);
    tex_word(9 * 8 + 64, 0x7ead3412);
    /* A 2x1 level inhibits writes of the two upper byte lanes. */
    wr(0x300, (3u << 8) | (1u << 31));
    wr(0x304, (1u << 24) | (3u << 21) | (1u << 20));
    wr(0x318, 0x400);
    /* 32x4, 16x2, 8x1, 4x1 use 128+32+16+8 bytes per the p.82 table. */
    unsigned tail = 0x400 * 8 + 128 + 32 + 16 + 8;
    texture[tail + 2] = 0xcc;
    texture[tail + 3] = 0xdd;
    wr(T_UPLOAD + (7u << 17), 0x11223344);
    tex_word(tail, 0xddcc3344);
    /* Direct access ignores the ordinary map addressing, including texBaseAddr. */
    wr(0x300, 0);
    wr(0x304, 1u << 27);
    wr(T_UPLOAD + 0x78, 0xa1b2c3d4);
    tex_word(0x78, 0xa1b2c3d4);
}

static void test_trex_formats(void) {
    tex_scene();
    wr(0x328, 0x00400000); /* NCC0 Y6=64. */
    wr(0x338, (422u << 18) | (13u << 9) | 120); /* I1 = -90,13,120. */
    wr(0x348, (8u << 18) | (7u << 9) | 100); /* Q1 = 8,7,100. */
    wr(0x338, 0xc03185e1); /* Palette index 129, without altering NCC I1. */
    static const struct {
        unsigned fmt, texel;
        uint32_t argb;
    } cases[] = {{0, 0xe3, 0xffff00ff},    {1, 0x65, 0xff0054ff},    {2, 0x5a, 0x5a5a5a5a},    {3, 0x5a, 0xff5a5a5a},
                 {4, 0x83, 0x88333333},    {5, 0x81, 0xff3185e1},    {8, 0x7ce3, 0x7cff00ff},  {9, 0x4265, 0x420054ff},
                 {10, 0x07e0, 0xff00ff00}, {11, 0xfc1f, 0xffff00ff}, {11, 0x7c1f, 0x00ff00ff}, {12, 0xa359, 0xaa335599},
                 {13, 0x7d64, 0x7d646464}, {14, 0x2281, 0x223185e1}};
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        wr(0x300, T_LOCAL | cases[i].fmt << 8);
        wr(T_UPLOAD, cases[i].texel);
        tex_point(0, 0);
        tex_expect(cases[i].argb);
    }
    /* Select NCC table 1 independently. */
    wr(0x358, 0x00800000);
    wr(0x300, T_LOCAL | (1u << 8) | 32);
    wr(T_UPLOAD, 0x65);
    tex_point(0, 0);
    tex_expect(0xff808080);
}

static void test_trex_filtering(void) {
    tex_scene();
    uint32_t mode = T_LOCAL | (10u << 8);
    wr(0x300, mode);
    wr(T_UPLOAD, 0x07e0f800); /* Red, green. */
    wr(T_UPLOAD + 512, 0xffff001f); /* Blue, white. */
    tex_point(1 << 18, 0);
    tex_expect(0xff00ff00);
    wr(0x300, mode | 4); /* Magnification, four texels evenly weighted. */
    tex_point(1 << 18, 1 << 18);
    tex_expect(0xff7f7f7f);
    wr(0x300, mode | 1); /* 0.75 / 0.5 selects texel 1. */
    wr(0x03c, 1u << 29);
    tex_point(3 << 16, 0);
    tex_expect(0xff00ff00);
    wr(T_UPLOAD + 508, 0x001f0000); /* Texel 255 is blue. */
    wr(0x03c, 3u << 30); /* -1.0, reciprocal is negative. */
    tex_point(1 << 18, 0);
    tex_expect(0xff0000ff);
    wr(0x300, mode | 1 | 8);
    tex_point(1 << 18, 0);
    tex_expect(0xffff0000);
    wr(0x300, mode | 64);
    tex_point(-(1 << 18), 0);
    tex_expect(0xffff0000);
    /* The horizontal boundary mixes texels 255 and 0 in wrap mode. */
    wr(0x300, mode | 4);
    tex_point(0, 1 << 17);
    tex_expect(0xff7f007f);
}

static void test_trex_mip_combine(void) {
    tex_scene();
    uint32_t mode = T_LOCAL | (10u << 8);
    wr(0x300, mode);
    wr(0x304, 32u << 6);
    wr(T_UPLOAD, 0x001f);
    wr(T_UPLOAD + (1u << 17), 0x07e0);
    wr(T_UPLOAD + (2u << 17), 0xf800);
    wr(0x054, 4u << 18);
    tex_point(0, 0);
    tex_expect(0xffff0000);
    wr(0x304, (32u << 6) | (60u << 12)); /* Signed -1.0 LOD bias. */
    tex_point(0, 0);
    tex_expect(0xff00ff00);
    wr(0x054, 0);
    wr(0x304, (32u << 6) | (1u << 19) | (1u << 18)); /* Odd levels only. */
    wr(T_UPLOAD + (1u << 17), 0xffff);
    tex_point(0, 0);
    tex_expect(0xffffffff);
    /* The texture combiner subtracts local RGB and adds local alpha. */
    wr(0x300, (12u << 8) | (1u << 13) | (1u << 19) | (1u << 27));
    wr(0x304, 0);
    wr(T_UPLOAD, 0x8246);
    tex_point(0, 0);
    tex_expect(0x88664422);

    /* With factor=1/2 and local=255, (-255*129)>>8 + 255 = 126. */
    wr(0x300, T_LOCAL | (1u << 13) | (5u << 14) | (1u << 17) | (3u << 8));
    wr(0x304, (2u << 12) | (32u << 6)); /* lodbase=0, bias +0.5. */
    wr(0x054, 1u << 18);
    wr(T_UPLOAD, 0xff);
    tex_point(0, 0);
    tex_expect(0xff7e7e7e);
    wr(0x304, (2u << 12) | (32u << 6) | (1u << 23)); /* Zero fractional LOD. */
    tex_point(0, 0);
    tex_expect(0xfffefefe);

    /* Trilinear toggles the multiplier on odd LOD, with separately loaded levels. */
    wr(0x300, T_LOCAL | (1u << 13) | (5u << 14) | (1u << 17) | (1u << 30) | (3u << 8));
    wr(0x304, (1u << 12) | (32u << 6));
    wr(T_UPLOAD + (1u << 17), 0xff);
    wr(0x054, 2u << 18);
    tex_point(0, 0);
    tex_expect(0xff3f3f3f);

    /* The detail unit sees unbiased LOD. A byte maximum of eight caps 16*8 at eight. */
    wr(0x300, T_LOCAL | (1u << 13) | (4u << 14) | (1u << 17) | (3u << 8));
    wr(0x308, (3u << 14) | (16u << 8) | 8);
    wr(0x054, 1u << 18);
    tex_point(0, 0);
    tex_expect(0xfff6f6f6);
}

static void test_trex_dither(void) {
    tex_scene();
    wr(0x300, T_LOCAL | (10u << 8) | 16);
    wr(0x304, (32u << 6) | (2u << 12));
    wr(T_UPLOAD, 0x001f001f); /* Blue LOD0, red LOD1. */
    wr(T_UPLOAD + (1u << 17), 0xf800f800);
    wr(0x054, 1u << 18);
    tex_point(0, 0);
    unsigned red = 0, blue = 0;
    for (unsigned y = 0; y < 2; ++y) {
        uint32_t pair = rd(0x400000 + y * 2048);
        for (unsigned x = 0; x < 2; ++x) {
            uint16_t pixel = (uint16_t)(pair >> (16 * x));
            red += pixel == 0xf800;
            blue += pixel == 0x001f;
        }
    }
    assert(red == 2 && blue == 2);
}

static void tex_sum_tile(unsigned sum[3]) {
    memset(sum, 0, 3 * sizeof(*sum));
    for (unsigned y = 0; y < 4; ++y) {
        for (unsigned x = 0; x < 4; x += 2) {
            uint32_t pair = rd(0x400000 + 2048 * y + 2 * x);
            for (unsigned p = 0; p < 2; ++p, pair >>= 16) {
                sum[0] += (pair >> 11) & 31;
                sum[1] += (pair >> 5) & 63;
                sum[2] += pair & 31;
            }
        }
    }
}

static void test_trex_board_identification(void) {
    tex_scene();
    wr(0x010, 16 << 4);
    wr(0x01c, 16 << 4); /* Cover the 4x4 calibration tile. */
    wr(0x110, 0x300);
    wr(0x104, 2); /* Constant RGB through the same FBI. */
    unsigned expected[3], sums[3], blue[3];
    for (unsigned shade = 16; shade <= 18; ++shade) {
        wr(0x148, shade);
        tex_point(0, 0);
        tex_sum_tile(sums);
        blue[shade - 16] = sums[2];
    }
    assert(blue[0] < blue[1] && blue[1] < blue[2]);
    expected[0] = expected[1] = 0;
    expected[2] = blue[1];
    wr(0x104, (1u << 27) | 1);
    wr(0x300, 13u << 8); /* Normal upstream is zero. */
    wr(0xb20, 1u << 18); /* TREX0 drives the configuration. */
    tex_point(0, 0);
    tex_sum_tile(sums);
    assert(!memcmp(sums, expected, sizeof(sums))); /* R:G:B decode to 00:00:11. */
    wr(0xb20, 0);
    tex_point(0, 0);
    tex_sum_tile(sums);
    assert(sums[0] == 0 && sums[1] == 0 && sums[2] == 0);

    /* Render neighboring RGB565 texels through three virtual base addresses.
     * A 2 MiB board aliases only the last write onto the first. */
    wr(0x300, T_LOCAL | (10u << 8));
    wr(0x110, 1u << 9);
    wr(0x054, 1u << 18);
    static const uint32_t marker[] = {0xf80007e0, 0x001fffe0, 0x07e0f81f};
    for (unsigned i = 0; i < 3; ++i) {
        wr(0x30c, i << 17);
        wr(T_UPLOAD, marker[i]);
    }
    for (unsigned i = 0; i < 3; ++i) {
        wr(0x30c, i << 17);
        tex_point(0, 0);
        assert(rd(0x400000) == marker[i == 1 ? 1 : 2]);
    }
}

static void test_trex(void) {
    test_trex_upload_layout();
    test_trex_formats();
    test_trex_filtering();
    test_trex_mip_combine();
    test_trex_dither();
    test_trex_board_identification();
}

static void visible_front_write(void) {
    fresh();
    wr(0x228, 0x1fffffff);
    wr(0x228, 0x20ffffff);
    wr(0x114, 0);
    wr(0x400000, 0xf800);
    flush();
    assert(pt_voodoo1_scanout(&card, 0, 0) == 0xff0000);
    wr(0x114, 16);
    wr(0x400000, 0x07e0);
    flush();
    assert(pt_voodoo1_scanout(&card, 0, 0) == 0xff0000);
    wr(0x114, 0);
    wr(0x400000, 0x001f);
    flush();
    assert(pt_voodoo1_scanout(&card, 0, 0) == 0x0000ff);
    assert(card.front == 0 && card.pending == 0);
}

static void queued_texture_changes(void) {
    tex_scene();
    wr(0x300, T_LOCAL | (10u << 8));
    wr(T_UPLOAD, 0xf800f800);
    tex_point(0, 0);
    wr(0x110, (1u << 14) | 512); /* The second draw targets the back buffer. */
    wr(T_UPLOAD, 0x07e007e0);
    tex_point(0, 0);
    assert(rd(0x400000) == 0xf800f800);
    wr(0x114, 1u << 6);
    assert(rd(0x400000) == 0x07e007e0);
}

int main(void) {
    video_clock();
    identity();
    dac_probe();
    register_decode();
    lfb_formats();
    lfb_performance_stats();
    endian_and_alias();
    fbi_memory_probe();
    queue_and_display();
    driver_scanlines();
    backpressure();
    test_raster();
    test_trex();
    visible_front_write();
    queued_texture_changes();
    puts("PASS SST-1 CPU reference: PCI/FIFO/DAC, LFB, rasterizer and TREX");
    return 0;
}
