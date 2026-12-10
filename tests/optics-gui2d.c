/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "../src/optics/gui2d.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static uint8_t vram[4096], expected[sizeof vram];
static uint32_t host[64];
static PtGui2d s;
static PtGui2dRect dirty;
static PtGui2dMemory m;
static unsigned xy(unsigned x, unsigned y) {
    return x | (y << 16);
}
static int send(unsigned reg, uint32_t v) {
    return pt_gui2d_write(&s, m, reg, v, &dirty);
}
static void wr(unsigned reg, uint32_t v) {
    assert(!send(reg, v));
}
static unsigned gmc(unsigned fmt, unsigned brush, unsigned source, unsigned type, unsigned rop) {
    return 3 | 8 | (brush << 4) | (fmt << 8) | (type << 12) | (rop << 16) | (source << 24);
}
static void setup(int big) {
    pt_gui2d_init(&s, host, sizeof host / sizeof *host);
    m = (PtGui2dMemory){vram, sizeof vram, big};
    memset(vram, 0x35, sizeof vram);
    wr(0x142c, 1u << 22);
    wr(0x1428, (1u << 22) | 2); /* 64 bytes/line, separate source at 2048 */
    wr(0x16c0, 3);
}
static void encode(uint8_t *p, unsigned b, int big, uint32_t v) {
    for (unsigned j = 0; j < b; j++)
        p[j] = (uint8_t)(v >> (8 * (big ? b - 1 - j : j)));
}
/* Independent oracle: index the published eight-bit truth table for every single bit. */
static uint32_t oracle(unsigned rop, uint32_t p, uint32_t s0, uint32_t d) {
    uint32_t v = 0;
    for (unsigned b = 0; b < 32; b++) {
        unsigned i = (((p >> b) & 1) << 2) | (((s0 >> b) & 1) << 1) | ((d >> b) & 1);
        v |= (uint32_t)((rop >> i) & 1) << b;
    }
    return v;
}
static void raster_ops(void) {
    unsigned formats[] = {2, 3, 4, 6}, bytes[] = {1, 2, 2, 4};
    const uint32_t p = 0xf0f0f0f0, src = 0xcccccccc, dst = 0xaaaaaaaa;
    for (int big = 0; big <= 1; big++)
        for (unsigned f = 0; f < 4; f++) {
            unsigned b = bytes[f];
            setup(big);
            wr(0x147c, p);
            encode(vram + 2048, b, big, src);
            for (unsigned r = 0; r < 256; r++) {
                encode(vram, b, big, dst);
                memcpy(expected, vram, sizeof vram);
                encode(expected, b, big, oracle(r, p, src, dst));
                wr(0x146c, gmc(formats[f], 13, 2, 3, r));
                wr(0x143c, xy(1, 1));
                assert(!memcmp(expected, vram, sizeof vram));
            }
        }
}
static void overlap(void) {
    for (unsigned dir = 0; dir < 4; dir++) {
        setup(0);
        for (unsigned i = 0; i < sizeof vram; i++)
            vram[i] = (i * 37 + i / 64) % 251;
        memcpy(expected, vram, sizeof vram);
        unsigned sx = 4, sy = 4, dx = (dir & 1) ? 3 : 5, dy = (dir & 2) ? 3 : 5, w = 8, h = 8;
        uint8_t tmp[8][8];
        for (unsigned j = 0; j < h; j++)
            memcpy(tmp[j], vram + 64 * (sy + j) + sx, w);
        for (unsigned j = 0; j < h; j++)
            memcpy(expected + 64 * (dy + j) + dx, tmp[j], w);
        wr(0x1428, 1u << 22);
        wr(0x146c, gmc(2, 15, 2, 3, 0xcc));
        wr(0x16c0, dir);
        unsigned xx = (dir & 1) ? 0 : w - 1, yy = (dir & 2) ? 0 : h - 1;
        wr(0x1590, xy(sy + yy, sx + xx));
        wr(0x1594, xy(dy + yy, dx + xx));
        wr(0x1598, xy(h, w));
        assert(!memcmp(vram, expected, sizeof vram));
        assert(dirty.x == (int)dx && dirty.y == (int)dy && dirty.width == 8 && dirty.height == 8);
    }
}
static void patterns_clip(void) {
    setup(0);
    memcpy(expected, vram, sizeof vram);
    wr(0x146c, gmc(2, 0, 0, 0, 0xf0));
    wr(0x1478, 0x11);
    wr(0x147c, 0xab);
    wr(0x1480, 0x10204080);
    wr(0x1484, 0x01020408);
    wr(0x1474, 0x0102);
    wr(0x16ec, xy(2, 3));
    wr(0x16f0, xy(13, 10));
    wr(0x143c, xy(15, 15));
    for (unsigned y = 3; y < 10; y++)
        for (unsigned x = 2; x < 13; x++)
            expected[y * 64 + x] = ((x + 2) % 8 == (y + 1) % 8) ? 0xab : 0x11;
    assert(!memcmp(vram, expected, sizeof vram) && dirty.x == 2 && dirty.y == 3 && dirty.width == 11 &&
           dirty.height == 7);
    setup(1);
    memcpy(expected, vram, sizeof vram);
    wr(0x146c, gmc(6, 10, 0, 0, 0xf0));
    for (unsigned i = 0; i < 64; i++)
        wr(0x1480 + 4 * i, 0x10203040 + i);
    wr(0x1438, xy(1, 1));
    wr(0x143c, xy(10, 10));
    for (unsigned y = 1; y < 11; y++)
        for (unsigned x = 1; x < 11; x++)
            encode(expected + y * 64 + 4 * x, 4, 1, 0x10203040 + (y % 8) * 8 + x % 8);
    assert(!memcmp(vram, expected, sizeof vram));
}
static void host_stream(void) {
    for (unsigned type = 0; type < 2; type++)
        for (unsigned lsb = 0; lsb < 2; lsb++) {
            setup(0);
            memcpy(expected, vram, sizeof vram);
            wr(0x146c, gmc(2, 15, 3, type, 0xcc) | (lsb << 14));
            wr(0x15dc, 0x22);
            wr(0x15d8, 0xe1);
            wr(0x143c, xy(33, 2));
            assert(s.needed == 4 && !dirty.width);
            wr(0x17c0, 0x80000000);
            wr(0x17dc, 0x80000000);
            wr(0x17c4, 0x01000000);
            assert(!memcmp(vram, expected, sizeof vram));
            wr(0x17e0, 0x01000000);
            for (unsigned y = 0; y < 2; y++)
                for (unsigned x = 0; x < 33; x++) {
                    int one = y == lsb ? (x == 0 || x == 32) : x == 7;
                    if (one || !type)
                        expected[64 * y + x] = one ? 0xe1 : 0x22;
                }
            assert(!memcmp(vram, expected, sizeof vram));
        }
    for (int big = 0; big <= 1; big++) {
        setup(big);
        memcpy(expected, vram, sizeof vram);
        wr(0x146c, gmc(4, 15, 3, 3, 0xcc));
        wr(0x143c, xy(3, 2));
        wr(0x17c8, 0x12345678);
        wr(0x17cc, 0x9abcdef0);
        wr(0x17e0, 0x11223344);
        unsigned px[] = {0x1234, 0x5678, 0x9abc, 0xdef0, 0x1122, 0x3344};
        for (unsigned i = 0; i < 6; i++)
            encode(expected + 64 * (i / 3) + 2 * (i % 3), 2, big, px[i]);
        assert(!memcmp(vram, expected, sizeof vram));
    }
}
static void mask_and_key(void) {
    setup(0);
    memcpy(expected, vram, sizeof vram);
    vram[2048] = 0xaa;
    vram[2049] = 0x37;
    memcpy(expected + 2048, vram + 2048, 2);
    wr(0x16c4, 2 | (15 << 8) | (3 << 16));
    wr(0x16c8, (0xcc << 16) | (2 << 8));
    wr(0x15c4, 0xa0);
    wr(0x15cc, 0xf0);
    wr(0x15c0, (1u << 24) | 5);
    wr(0x16cc, 0x0f);
    wr(0x143c, xy(2, 1));
    expected[1] = 0x37;
    assert(!memcmp(vram, expected, sizeof vram) && dirty.x == 1 && dirty.width == 1);
    wr(0x146c, gmc(2, 15, 2, 3, 0xcc) | (1u << 30) | (1u << 28));
    wr(0x143c, xy(2, 1));
    assert(vram[0] == 0xaa);
    setup(0);
    wr(0x16e0, (1u << 22) | 1);
    wr(0x16e8, xy(4, 4));
    wr(0x146c, (2u << 8) | (13u << 4) | (0xf0u << 16));
    wr(0x147c, 0xce);
    wr(0x143c, xy(5, 5));
    assert(vram[1024] == 0xce && vram[1024 + 4] == 0x35 && vram[1024 + 4 * 64] == 0x35);
}

static void narrow_brush_and_upload(void) {
    for (unsigned bytes = 1; bytes <= 2; bytes++) {
        setup(1);
        memcpy(expected, vram, sizeof vram);
        wr(0x146c, gmc(bytes == 1 ? 2 : 3, 10, 0, 0, 0xf0));
        for (unsigned i = 0; i < 64; i += 4 / bytes) {
            uint32_t word = 0;
            for (unsigned k = 0; k < 4 / bytes; k++) {
                unsigned value = (bytes == 1 ? 0x80 : 0xc100) + i + k;
                word |= (uint32_t)value << (8 * bytes * k);
                encode(expected + 64 * ((i + k) / 8) + bytes * ((i + k) % 8), bytes, 1, value);
            }
            wr(0x1480 + i * bytes, word);
        }
        wr(0x143c, xy(8, 8));
        assert(!memcmp(vram, expected, sizeof vram));
    }
    setup(0);
    wr(0x146c, gmc(2, 15, 3, 3, 0xcc));
    wr(0x141c, 2);
    wr(0x1420, 1);
    wr(0x1410, 2);
    wr(0x140c, 3);
    wr(0x17c0, 0x10203040);
    wr(0x17e0, 0x50600000);
    assert(!memcmp(vram + 66, "\x10\x20\x30", 3) && !memcmp(vram + 130, "\x40\x50\x60", 3));
    for (int big = 0; big < 2; big++) {
        setup(big);
        wr(0x146c, gmc(6, 15, 3, 3, 0xcc));
        wr(0x143c, xy(1, 1));
        wr(0x17e0, 0x12345678);
        encode(expected, 4, big, 0x12345678);
        assert(!memcmp(vram, expected, 4));
    }
}

static void bounds(void) {
    for (unsigned mode = 0; mode < 6; mode++) {
        setup(0);
        wr(0x146c, gmc(6, 15, 2, 3, 0xcc));
        memcpy(expected, vram, sizeof vram);
        if (!mode)
            wr(0x1404, 0xfffffff0);
        if (mode == 1)
            wr(0x1408, 7);
        if (mode == 2)
            wr(0x15ac, sizeof vram - 8);
        if (mode == 3)
            wr(0x15b0, UINT32_MAX);
        if (mode == 4)
            wr(0x16c0, 0);
        if (mode == 5)
            wr(0x142c, 0x40400000);
        assert(send(0x143c, xy(4, 2)) != 0 && !dirty.width && !memcmp(vram, expected, sizeof vram));
    }
    setup(0);
    memcpy(expected, vram, sizeof vram);
    wr(0x146c, gmc(6, 15, 3, 3, 0xcc));
    wr(0x143c, xy(2, 2));
    assert(send(0x1408, 4) == EBUSY && send(0x17e0, 1) == EMSGSIZE && !s.needed);
    assert(!memcmp(vram, expected, sizeof vram) && !dirty.width);
    assert(send(0x143c, xy(16, 8)) == ENOSPC && !memcmp(vram, expected, sizeof vram));
    wr(0x143c, xy(0, 8));
    assert(!dirty.width && !s.needed);
}
int main(void) {
    raster_ops();
    overlap();
    patterns_clip();
    host_stream();
    mask_and_key();
    narrow_brush_and_upload();
    bounds();
    puts("PASS GUI2D: 2048 ROP/depth/endian cases, overlap, patterns, key, clipping, host streams, transactional bounds.");
    return 0;
}
