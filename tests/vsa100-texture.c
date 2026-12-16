/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "pt_vsa100.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static PtVsa100 v;
static uint8_t ram[PT_VSA_RAM];
static int64_t st[2][3], deriv[2][2][3]; /* as the planes: S and T with 18 fraction bits, W with 32 */
static void reg(unsigned unit, unsigned off, uint32_t value) {
    assert(pt_vsa100_texture_reg(&v, 1u << unit, off, value) == 1);
}
static const uint32_t local = (1u << 12) | (1u << 18) | (1u << 21) | (1u << 27);
static uint32_t sample(double s, double t) {
    uint32_t p = 0;
    st[0][0] = (int64_t)(s * 262144);
    st[0][1] = (int64_t)(t * 262144);
    assert(pt_vsa100_texture_sample(&v, st, deriv, 0, 0, 0xa1203040, &p) == 1);
    return p;
}
static void download(unsigned off, unsigned n, uint32_t vdata) {
    assert(pt_vsa100_texture_access(&v, off, n, 1, &vdata) == 1);
}
int main(void) {
    assert(pt_vsa100_init(&v, ram, sizeof ram, 0, 0, 0, 0));
    st[0][2] = st[1][2] = (int64_t)1 << 32;
    /* Section 8.76: channel replication and NCC signs, independent encoded examples. */
    const uint32_t raw[] = {0xe3,   0x10,   0xfe,   0x81,   0xa5,   1,      1,      0,
                            0x80e3, 0x8010, 0x07e0, 0xfc00, 0xa123, 0x8421, 0x8501, 0x12345678};
    const uint32_t expected[] = {0xffff00ff, 0xff42c000, 0xfefefefe, 0xff818181, 0xaa555555, 0xff123456,
                                 0,          0,          0x80ff00ff, 0x8042c000, 0xff00ff00, 0xffff0000,
                                 0xaa112233, 0x84212121, 0x85123456, 0x12345678};
    reg(0, 0x30c, 0x200000);
    reg(0, 0x324, 0x8000);
    reg(0, 0x334, (0x1c2u << 18) | (64u << 9) | 0x180u);
    reg(0, 0x338, 0x80123456); /* palette[1] via odd I1 slot */
    for (unsigned fmt = 0; fmt < 16; fmt++) {
        if (fmt == 7 || fmt == 6)
            continue;
        reg(0, 0x300, local | fmt << 8);
        download(0x600000, 4, raw[fmt]);
        assert(sample(0, 0) == expected[fmt]);
    }
    reg(0, 0x338, 0x80ffffff);
    reg(0, 0x300, local | (6 << 8));
    download(0x600000, 4, 1);
    assert(sample(0, 0) == 0xffffffff);
    /* Napalm pp.235-236 example: LOD 2 (30,45), RGB565. */
    reg(0, 0x304, 8u | (8u << 6));
    reg(0, 0x300, local | (10u << 8));
    download(0x6296bc, 2, 0xf800);
    assert(ram[0x2296bc] == 0 && ram[0x2296bd] == 0xf8 && sample(120, 180) == 0xffff0000);
    /* Filter red, green, blue, white at equal weights; point, clamp and mirror. */
    reg(0, 0x304, 0);
    reg(0, 0x300, local | (15u << 8) | 6);
    download(0x600000, 4, 0xffff0000);
    download(0x600004, 4, 0xff00ff00);
    download(0x600400, 4, 0xff0000ff);
    download(0x600404, 4, 0xffffffff);
    assert(sample(1, 1) == 0xff7f7f7f);
    reg(0, 0x300, local | (15u << 8) | 64 | 128);
    assert(sample(-1, -1) == 0xffff0000);
    reg(0, 0x304, (1u << 28));
    reg(0, 0x300, local | (15u << 8));
    assert(sample(-2, 0) == 0xff00ff00);
    /* Explicit mip range and two TMUs. The upstream level is green, downstream level red.
       At fractional LOD 0.5 their combination contains both contributions. */
    reg(0, 0x304, 8u << 6);
    reg(1, 0x304, (8u << 6) | (1u << 18) | (1u << 19));
    reg(1, 0x30c, 0x300000);
    reg(1, 0x300, local | (15u << 8));
    download(0x800000, 4, 0xff00ff00);
    reg(0, 0x300,
        (15u << 8) | (1u << 13) | (5u << 14) | (1u << 17) | (1u << 18) | (1u << 27) | (1u << 21) |
            (1u << 30));
    deriv[0][0][0] = 370728; /* the square root of 2, to the nearest step of the plane */
    assert(sample(0, 0) == 0xff7e8000);
    memset(deriv, 0, sizeof deriv);
    /* Extended other/local inputs from iterated color / chroma range (figures pp.147-148). */
    reg(0, 0x208, (1u << 30) | 4u | (2u << 16));
    reg(0, 0x300, 15u << 8);
    assert(sample(0, 0) == 0xa1203040);
    reg(0, 0x208, (1u << 30) | 6u | (3u << 16));
    reg(0, 0x138, 0x83926134);
    assert(sample(0, 0) == 0x83926134);
    reg(0, 0x208, 0);
    reg(0, 0x138, 0);
    /* Tiled download of (33,32) into two-tile-rows, 32bpp; swizzle at byte granularity. */
    reg(0, 0x300, local | (15u << 8));
    reg(0, 0x304, 0);
    reg(0, 0x30c, 0x400001 | (8u << 25));
    download(0x600000 + 32 * 1024 + 33 * 4, 4, 0xfe123456);
    assert(ram[0x400000 + 9 * 4096 + 4] == 0x56 && sample(33, 32) == 0xfe123456);
    reg(0, 0x30c, 0x500000);
    reg(0, 0x304, 1u << 25);
    download(0x4000000, 4, 0xa1b2c3d4);
    assert(ram[0x500000] == 0xa1 && ram[0x500003] == 0xd4);
    /* A large linear map (tbig): downloads count from LOD 0, 0xa80000 bytes below texBaseAddr for RGB565 (LOD 0-2
     * of 2048, 1024 and 512 texels a side), so LOD 3 is at texBaseAddr and LOD 2 0x80000 below it. */
    reg(0, 0x30c, 0x300000);
    reg(0, 0x304, (1u << 30) | 8u | (8u << 6));
    reg(0, 0x300, local | (10u << 8));
    download(0x4000000 + 0xa80000, 2, 0x07e0);
    download(0x4000000 + 0xa00000, 2, 0xf800);
    assert(ram[0x300000] == 0xe0 && ram[0x300001] == 0x07 && ram[0x280001] == 0xf8 && sample(0, 0) == 0xffff0000);
    /* With tbig S and T count 256 across LOD 0 (2048 texels), as Glide3 sends them: S 32 is texel 256 of LOD 0, 64
     * of LOD 2. */
    ram[0x280000 + 64 * 2] = 0x1f;
    ram[0x280000 + 64 * 2 + 1] = 0;
    ram[0x280000 + 32 * 2] = 0xe0;
    ram[0x280000 + 32 * 2 + 1] = 0x07;
    assert(sample(32, 0) == 0xff0000ff);
    /* 3dfx Texus2, DXT1/3/5: hand-encoded blocks including transparent, 4-bit and interpolated alpha. */
    reg(0, 0x304, 0);
    reg(0, 0x300, local | (1u << 31) | (1u << 8));
    reg(0, 0x30c, 0x600000);
    download(0x600000, 4, 0x001ff800);
    download(0x600004, 4, 0x000000e4);
    assert(sample(0, 0) == 0xffff0000 && sample(1, 0) == 0xff0000ff);
    assert(sample(2, 0) == 0xffaa0055 && sample(3, 0) == 0xff5500aa);
    download(0x600000, 4, 0xffff0000);
    assert(sample(3, 0) == 0);
    reg(0, 0x300, local | (1u << 31) | (2u << 8));
    download(0x600000, 4, 0x76543210);
    download(0x600008, 4, 0x0000f800);
    download(0x60000c, 4, 0);
    assert(sample(1, 0) == 0x11ff0000 && sample(3, 1) == 0x77ff0000);
    reg(0, 0x300, local | (1u << 31) | (3u << 8));
    download(0x600000, 4, 0x000200ff);
    assert(sample(0, 0) == 0xdaff0000);
    download(0x600000, 4, 0x003e6401);
    assert(sample(0, 0) == 0x00ff0000 && sample(1, 0) == 0xffff0000);
    /* FXT1 (compressed format 0, OpenGL's GL_COMPRESSED_RGB): 8 x 4 blocks. CC_CHROMA with red, green,
     * blue and white, the left half indexed 0-3 and the right 3-0; CC_HI from black to blue, indices 0, 6, 3 and 7. */
    reg(0, 0x300, local | (1u << 31));
    download(0x600000, 4, 0xe4);
    download(0x600004, 4, 0x1b);
    download(0x600008, 4, 0xc1f07c00);
    download(0x60000c, 4, 0x4fffe007);
    assert(sample(0, 0) == 0xffff0000 && sample(1, 0) == 0xff00ff00 && sample(2, 0) == 0xff0000ff);
    assert(sample(3, 0) == 0xffffffff && sample(4, 0) == 0xffffffff && sample(7, 0) == 0xffff0000);
    download(0x600000, 4, 0xef0);
    download(0x600004, 4, 0);
    download(0x600008, 4, 0);
    download(0x60000c, 4, 0x000f8000);
    assert(sample(0, 0) == 0xff000000 && sample(1, 0) == 0xff0000ff && sample(2, 0) == 0xff000080);
    assert(sample(3, 0) == 0);
    /* Upper part of a tiled compressed download, second DXT1 4x4 block. */
    reg(0, 0x300, local | (1u << 31) | (1u << 8));
    reg(0, 0x30c, 0x700001 | (4u << 25));
    download(0x600008, 4, 0x000007e0);
    download(0x60000c, 4, 0);
    assert(sample(4, 0) == 0xff00ff00);
    /* The end of the memory: level 7 alone (2 x 2 texels), linear, lies 174752 bytes past the base at 16 bits a
     * texel and 43696 in DXT1. Its first texel, and its first block, 16 bytes before the end is read; at the end it is
     * outside and the sample is refused. */
    reg(0, 0x304, 28u | 28u << 6);
    for (unsigned dxt = 0; dxt < 2; dxt++) {
        uint32_t p = 0, size = dxt ? 43696 : 174752;
        reg(0, 0x300, local | (dxt ? 1u << 31 | 1u << 8 : 10u << 8));
        reg(0, 0x30c, PT_VSA_RAM - size - 16);
        memset(ram + PT_VSA_RAM - 16, 0, 16);
        ram[PT_VSA_RAM - 15] = 0xf8; /* red: the texel, or both colours of the block */
        ram[PT_VSA_RAM - 13] = 0xf8;
        st[0][0] = st[0][1] = 0;
        assert(sample(0, 0) == 0xffff0000);
        reg(0, 0x30c, PT_VSA_RAM - size);
        assert(pt_vsa100_texture_sample(&v, st, deriv, 0, 0, 0, &p) == PT_VSA_REJECT);
    }
    puts("vsa100-texture: pass");
}
