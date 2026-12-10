/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "pt_vsa100.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static PtVsa100 v;
static uint8_t ram[PT_VSA_RAM], edid[128];
static const uint8_t rom[] = {1, 2, 3, 4, 0xa5};
static void init(void) { assert(pt_vsa100_init(&v, ram, sizeof ram, rom, sizeof rom, edid, sizeof edid)); }
static void cfg(unsigned a, unsigned n, uint32_t val) { assert(pt_vsa100_config(&v, a, n, 1, &val) == 1); }
static uint32_t pci(unsigned a, unsigned n) {
    uint32_t val;
    assert(pt_vsa100_config(&v, a, n, 0, &val) == 1);
    return val;
}
static void wr(unsigned b, unsigned a, unsigned n, uint32_t val) {
    assert(pt_vsa100_mmio(&v, b, a, n, 1, &val) == 1);
}
static uint32_t rd(unsigned b, unsigned a, unsigned n) {
    uint32_t val;
    assert(pt_vsa100_mmio(&v, b, a, n, 0, &val) == 1);
    return val;
}
static void io(unsigned a, uint32_t val) { wr(0, a, 4, val); }
static void test_bus(void) {
    /* Sections 4 and 16.1-16.14: BAR probe masks, ROM enable, lane enables and subsystem lock. */
    init();
    uint32_t x = 0;
    assert(!pt_vsa100_mmio(&v, 0, 0, 4, 0, &x));
    assert(!pt_vsa100_io(&v, 0, 4, 0, &x));
    assert(pci(0, 4) == 0x0009121a);
    assert(pci(0x0a, 2) == 0x0300);
    cfg(4, 2, 3);
    cfg(0x10, 4, ~0u);
    cfg(0x14, 4, ~0u);
    cfg(0x18, 4, ~0u);
    assert(pci(0x10, 4) == 0xf8000000 && pci(0x14, 4) == 0xf8000008 && pci(0x18, 4) == 0xffffff01);
    assert(!pt_vsa100_mmio(&v, 6, 0, 4, 0, &x));
    cfg(0x30, 4, ~0u);
    assert(pci(0x30, 4) == 0xffff0001 && rd(6, 0, 4) == 0x04030201 && rd(6, 4, 4) == 0xffffffa5);
    cfg(0x2c, 4, 123);
    assert(pci(0x2c, 4) == 0x9121a);
    io(0x14, 8);
    cfg(0x2e, 2, 0x4321);
    assert(pci(0x2c, 4) == 0x4321121a);
    /* 16.25: decode size is programmable immediately. The Mac driver returns a 192 MiB alias. */
    cfg(0x48, 4, 0x15);
    assert((pci(0x48, 4) & 255) == 0x15);
    io(0x14, 6u << 20);
    wr(1, 0x0c000008, 2, 0x3492);
    assert(ram[8] == 0x34 && ram[9] == 0x92);
    assert(rd(1, 8, 2) == 0x9234);
    cfg(0x48, 4, 0);
    /* Sections 16.37 and 16.38: PCI power states are independent of Display Manager DPMS. */
    assert(pci(0x60,4)==0x00210001);
    cfg(0x64,1,3); assert(pci(0x64,1)==3);
    cfg(0x64,1,1); assert(pci(0x64,1)==3);
    cfg(0x64,1,2); assert(pci(0x64,1)==3);
    cfg(0x64,1,0); assert(!pci(0x64,1));
    /* 17.16: select a bank; selection itself must not overwrite the straps. */
    io(0x38, 1);
    assert(rd(0, 0x38, 4) & (1u << 22));
    io(0x38, 0);
    assert(rd(0, 0x38, 4) & (1u << 18));
    io(0x60, ~0u);
    assert(rd(0, 0x60, 4) == 0x3ffffff);
    io(0x34, 0x123);
    assert(rd(0, 0x100034, 4) == 0x123);
    wr(0, 0x100034, 4, 0x456);
    assert(rd(0, 0x34, 4) == 0x456);
    io(0x10, 32);
    assert(!rd(0, 0x100034, 4));
    io(0x10, 0);
    for (unsigned i = 0; i < 180; i++)
        assert(pt_vsa100_mmio(&v, 0, 0xf00000, 4, 1, &x) == PT_VSA_REJECT);
    assert(v.unknown[PT_VSA_BAR0] == 180 && v.log_count == PT_VSA_LOG && v.log[0].offset == 0xf00000);
}
static void test_raw(void) {
    /* 17.4, 17.6, 18: 128 x 32 byte tiles, 1 KiB logical pitch, three physical tiles per row. */
    init();
    cfg(4, 2, 3);
    io(12, 1 | (3u << 16));
    wr(1, 0xffc, 4, 0xaabbccdd);
    assert(ram[4095] == 0xaa);
    wr(1, 4096 + 1024 + 128, 4, 0x11223344);
    assert(ram[4096 + 4096 + 128] == 0x44);
    wr(1, 4096 + 32 * 1024, 4, 0x04030201);
    assert(ram[4096 + 3 * 4096] == 1);
    io(12, 0x80008004);
    io(12, 0x60000000);
    assert(rd(0, 12, 4) == 0x8004);
    wr(1, 8192, 1, 0xa3);
    assert(ram[8192] == 0xa3);
    io(12, 0x40000000);
    assert(rd(0, 12, 4) == 0x30001);
    io(12, 0x80000000);
    io(12, 0x00101fff);
    io(0x14, 7u << 20);
    for (unsigned k = 0; k < 4; k++) {
        uint32_t a = (k << 25) + 0x104;
        wr(1, a, 4, 0x01234567);
        static const uint8_t first[] = {0x67, 1, 0x23, 0x45};
        assert(ram[0x104] == first[k] && rd(1, a, 4) == 0x01234567);
    }
}
static void cr(unsigned i, unsigned x) { wr(2, 0xd4, 2, i | (x << 8)); }
static uint32_t read_crtc(unsigned i) {
    wr(2, 0xd4, 1, i);
    return rd(2, 0xd5, 1);
}
static void test_mac_boot(void) {
    init();
    cfg(4, 2, 3);
    assert(rd(0, 0x5c, 4) == 0 && rd(0, 0x0c, 4) == 0xa2200);
    assert(rd(0, 4, 4) == 0x01800040 && rd(0, 0x40, 4) == 0);
    ram[0] = 0;
    ram[1] = 255;
    ram[639 + 479 * 640] = 42;
    pt_vsa100_boot_display(&v);

    /* Mac RomU1, offsets 0xe165, 0xe1b9, 0xe3a2, 0xe3e8 and 0xe431. */
    assert(rd(0, 4, 4) == 0x01800320 && (rd(0, 0x14, 4) & 1));
    assert(rd(0, 0x28, 4) == 0x1344 && rd(0, 0x2c, 4) == 0);
    assert(rd(0, 0x40, 4) == 0x727d && rd(0, 0x44, 4) == 0xe721);
    assert(rd(0, 0x0c, 4) == 0xa0400 && rd(0, 0xa0, 4) == 0x1df27f);
    assert(rd(2, 0xc3, 1) == 1 && rd(2, 0xcc, 1) == 0xcf);
    assert(rd(2, 0xd4, 1) == 0x17 && rd(2, 0xc0, 1) == 0x34);
    assert(read_crtc(0x11) == 0x2c && read_crtc(3) == 0x83);
    assert(read_crtc(2) == 79 && read_crtc(5) == 0x9e && read_crtc(0x1a) == 0x20);
    assert(read_crtc(7) == 0x3e && read_crtc(9) == 0x40);
    assert(read_crtc(0x15) == 0xdf && read_crtc(0x16) == 0x0c);

    PtVsaDisplay d;
    pt_vsa100_display(&v, &d);
    assert(d.enabled && !d.overlay_enabled && !d.tiled && !d.format && !d.start);
    assert(d.width == 640 && d.height == 480 && d.stride == 640);
    assert(!d.clut_bank && !d.clut_bypass);
    for (unsigned i = 0; i < 256; ++i) {
        io(0x50, i);
        assert(rd(0, 0x54, 4) == (255 - i) * 0x010101u);
    }
    unsigned rgb[3];
    assert(pt_vsa100_sample(&v, 0, 0, 0, rgb) && rgb[0] == 255);
    assert(pt_vsa100_sample(&v, 1, 0, 0, rgb) && rgb[0] == 0);
    assert(pt_vsa100_sample(&v, 639, 479, 479, rgb) && rgb[0] == 213 && rgb[1] == 213 && rgb[2] == 213);

    assert(pt_vsa100_pixel_hz(&v) == 25165286);
    pt_vsa100_clock(&v, 0);
    pt_vsa100_clock(&v, 1000000000);
    assert(v.retraces == 59 && rd(0, 0x94, 4) == 481);
}
static void test_clock(void) {
    /* 5.5/5.6, 8.2 and 9: 14.318180 MHz, 800 x 525 timing, active-low VSYNC. */
    init();
    cfg(4, 2, 3);
    pt_vsa100_boot_display(&v);
    io(0x40, 0);
    assert(pt_vsa100_pixel_hz(&v) == 14318180);
    io(0x40, (40 << 8) | (5 << 2) | 1);
    assert(pt_vsa100_pixel_hz(&v) == 42954540);
    io(0x40, 0);
    io(4, 1u << 18);
    wr(0, 0x200004, 4, 12);
    pt_vsa100_clock(&v, 0);
    pt_vsa100_clock(&v, 45000);
    assert((rd(2, 0xda, 1) & 1) && !(rd(2, 0xda, 1) & 8));
    pt_vsa100_clock(&v, 27380000);
    assert(rd(0, 0x94, 4) == 490 && (rd(2, 0xda, 1) & 8));
    assert(v.retraces == 1 && pt_vsa100_irq_line(&v));
    assert((rd(0, 0x200004, 4) & 0x300) == 0x200);
    wr(0, 0x100004, 4, 0x8000000c);
    assert(!pt_vsa100_irq_line(&v));
    pt_vsa100_clock(&v, 27500000);
    assert(rd(0, 0x200004, 4) & 0x100);
    wr(0, 0x200004, 4, 0x80000000);
    pt_vsa100_clock(&v, 1000000000);
    assert(v.retraces == 34 && !pt_vsa100_irq_line(&v));
    cr(0, 195);
    assert(rd(2, 0xd5, 1) == 195);
}
static uint32_t pins(unsigned clock, unsigned data) {
    io(0x78, 1u << 18 | clock << 19 | data << 20);
    return rd(0, 0x78, 4);
}
static void start(void) {
    pins(0, 1);
    pins(1, 1);
    pins(1, 0);
    pins(0, 0);
}
static int send(unsigned x) {
    for (int i = 7; i >= 0; i--) {
        unsigned b = (x >> i) & 1;
        pins(0, b);
        pins(1, b);
        pins(0, b);
    }
    pins(0, 1);
    int ack = !(pins(1, 1) & (1 << 22));
    pins(0, 1);
    return ack;
}
static unsigned receive(int ack) {
    unsigned x = 0;
    for (int i = 0; i < 8; i++) {
        pins(0, 1);
        x = x * 2 + ((pins(1, 1) >> 22) & 1);
        pins(0, 1);
    }
    pins(0, !ack);
    pins(1, !ack);
    pins(0, !ack);
    return x;
}
static void stop(void) {
    pins(0, 0);
    pins(1, 0);
    pins(1, 1);
}
static void test_ddc(void) {
    /* Section 11.1.10: open-drain data/clock readback; alternating EDID bytes expose stuck pins. */
    init();
    cfg(4, 2, 3);
    for (unsigned i = 0; i < 128; i++)
        edid[i] = (uint8_t)(i * 37 + 5);
    start();
    assert(!send(0xa2));
    stop();
    start();
    assert(send(0xa0));
    assert(send(0));
    start();
    assert(send(0xa1));
    for (unsigned i = 0; i < 128; i++)
        assert(receive(i != 127) == edid[i]);
    stop();
    io(0x78, 3u << 24);
    assert((rd(0, 0x78, 4) >> 26 & 3) == 3);
}
static void rgba(unsigned format, unsigned flags, unsigned w, unsigned h, unsigned stride, uint8_t *out,
                 unsigned cap) {
    io(0x5c, 129 | format << 18 | flags);
    io(0x98, w | h << 12);
    io(0xe8, stride);
    assert(pt_vsa100_rgba(&v, out, cap, 4 * w));
}
static void test_screen(void) {
    /* 5.10, 10.2-3, 11.1.3-6 / 18 / 25: RGB lane order, direct CLUT vs indexed VGA,
       both cursor planes, all desktop formats, packed 24-bit pixel crossing a tile boundary. */
    init();
    cfg(4, 2, 3);
    uint8_t out[256];
    memset(ram, 0, 65536);
    io(0x50, 7);
    io(0x54, 0x123456);
    io(0x54, 0xfeab21);
    assert(rd(0, 0x50, 4) == 7);
    io(0x50, 263);
    io(0x54, 0xab21fe);
    ram[0] = 7;
    rgba(0, 0, 1, 1, 1, out, sizeof out);
    assert(!memcmp(out, "\xfe\xab\x21\xff", 4));
    rgba(0, 4096, 1, 1, 1, out, sizeof out);
    assert(!memcmp(out, "\xab\x21\xfe\xff", 4));
    wr(2, 0xc8, 1, 7);
    wr(2, 0xc9, 1, 128);
    wr(2, 0xc9, 1, 3);
    wr(2, 0xc9, 1, 255);
    assert(rd(2, 0xc8, 1) == 8 && rd(2, 0xc7, 1) == 3);
    wr(2, 0xc7, 1, 7);
    assert(rd(2, 0xc9, 1) == 128 && rd(2, 0xc9, 1) == 3 && rd(2, 0xc9, 1) == 255);
    ram[0] = 0x1f;
    ram[1] = 0xf8;
    rgba(1, 1024, 1, 1, 2, out, sizeof out);
    assert(!memcmp(out, "\xff\x00\xff\xff", 4));
    ram[0] = 0;
    ram[1] = 0x08; /* pure red at one 5-bit step */
    rgba(1, 1024, 1, 1, 2, out, sizeof out);
    assert(out[0] == 8 && out[1] == 0 && out[2] == 0);
    ram[1] = 0x7c;
    rgba(4, 1024, 1, 1, 2, out, sizeof out);
    assert(!memcmp(out, "\xff\0\0\xff", 4));
    ram[0] = 0x32;
    ram[1] = 0x64;
    ram[2] = 0x96;
    ram[3] = 0xde;
    rgba(3, 1024, 1, 1, 4, out, sizeof out);
    assert(!memcmp(out, "\x96\x64\x32\xff", 4));
    ram[126] = 0x11;
    ram[127] = 0x22;
    ram[4096] = 0x33;
    rgba(2, 1024 | 1u << 24, 43, 1, 2, out, sizeof out);
    assert(!memcmp(out + 168, "\x33\x22\x11\xff", 4));
    ram[32] = 1;
    ram[33] = 2;
    ram[34] = 3;
    rgba(2, 1024, 1, 2, 32, out, sizeof out);
    assert(!memcmp(out + 4, "\3\2\1\xff", 4));
    rgba(2, 1024 | 16, 1, 2, 32, out, sizeof out);
    assert(!memcmp(out, out + 4, 4));
    io(0x60, 8192);
    io(0x64, 63u | (63u << 16));
    io(0x68, 0x123456);
    io(0x6c, 0x654321);
    ram[8192] = 0xaa;
    ram[8200] = 0xcc;
    rgba(2, 1024 | 1u << 27, 4, 1, 16, out, sizeof out);
    assert(out[0] == (0x96 ^ 255) && out[4] == 0x65 && out[12] == 0x12);
    rgba(2, 1026 | 1u << 27, 4, 1, 16, out, sizeof out);
    assert(out[0] == 0x65 && out[8] == 0x12);
    assert(!pt_vsa100_rgba(&v, out, 15, 16));
    io(0xe4, PT_VSA_RAM - 1);
    assert(!pt_vsa100_rgba(&v, out, sizeof out, 16));
}
/* Compare a whole scanout with the single-pixel API after every mode change. */
static void test_scanout_modes(void) {
    enum { W = 37, H = 29, PITCH = 4*W + 7 };
    uint8_t pixels[PITCH*H], expected[PITCH*H];
    init();
    cfg(4, 2, 2);
    for (unsigned i = 0; i < 0x20000; ++i)
        ram[i] = (uint8_t)((i * 37u) ^ (i >> 7));
    for (unsigned i = 0; i < 512; ++i)
        v.palette[i] = (i * 0x20107u) ^ (i << 12);
    io(0x98, W | H<<12);
    io(0x60, 0x18000);
    io(0x68, 0xf08020);
    io(0x6c, 0x204060);
    io(0xe8, 196);
    for (unsigned fmt = 0; fmt < 5; ++fmt) {
        for (unsigned sel = 0; sel < 64; ++sel) {
            unsigned mode = 129 | (fmt<<18) | ((sel&1)<<10) | ((sel>>1&1)<<12)
                          | ((sel>>2&1)<<4) | ((sel>>3&1)<<24) | ((sel>>4&1)<<27) | ((sel>>5)<<1);
            io(0x5c, mode);
            io(0x64, (61+sel%39) | ((61+sel%31)<<16));
            memset(pixels, 0xca, sizeof pixels);
            memset(expected, 0xca, sizeof expected);
            assert(pt_vsa100_rgba(&v, pixels, sizeof pixels, PITCH));
            for (unsigned y=0; y<H; ++y) {
                for (unsigned x=0; x<W; ++x) {
                    unsigned rgb[3];
                    assert(pt_vsa100_sample(&v, x, y, y, rgb) && pt_vsa100_cursor(&v, x, y, rgb));
                    unsigned at = y*PITCH + 4*x;
                    for (unsigned c=0; c<3; ++c) expected[at+c]=(uint8_t)rgb[c];
                    expected[at+3]=255;
                }
            }
            assert(memcmp(pixels, expected, sizeof pixels)==0);
        }
    }
}


int main(void) {
    test_bus();
    test_raw();
    test_mac_boot();
    test_clock();
    test_ddc();
    test_screen();
    test_scanout_modes();
    puts("vsa100-core: pass");
}
