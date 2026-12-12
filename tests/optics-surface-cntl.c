/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The boot display's aperture swap is readable in SURFACE_CNTL. Panther's ATIRadeon9700 reads the register, clears
 * SURF_TRANSLATION_DIS and writes it back; the 32-bit swap of aperture 0 must survive that, and the scanout must stay
 * little-endian. A driver that writes the swap off does get the linear aperture. The same driver has the ring's read
 * pointer written to memory byte-swapped (CP_RB_RPTR_ADDR | 2) and reads it big-endian. */
#include "frontend.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static PtRadeon *d;
static uint32_t reg(unsigned a, int write, uint32_t v) {
    uint8_t b[4];
    for (unsigned i = 0; i < 4; i++)
        b[i] = (uint8_t)(v >> (8 * i));
    assert(!pt_radeon_mmio(d, a, b, 4, write));
    return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
}
static int big_endian(void) {
    PtRadeonFrame f;
    (void)pt_radeon_service(d, 1000000000);
    assert(pt_radeon_frame_acquire(d, &f) && f.bpp == 32);
    int big = f.big_endian;
    pt_radeon_frame_release(d, &f);
    return big;
}
int main(void) {
    static uint8_t ram[4096];
    PtRadeonConfig c = {.ram = {ram, sizeof ram, NULL}, .width = 640, .height = 480};
    assert(!pt_radeon_create(&d, &c));
    assert((reg(0x0b00, 0, 0) >> 20 & 3) == 2 && !big_endian()); /* the boot display: aperture 0 swaps 32-bit words */
    reg(0x0b00, 1, reg(0x0b00, 0, 0) & ~0x100u); /* the driver's read, clear one bit, write back */
    assert((reg(0x0b00, 0, 0) >> 20 & 3) == 2 && !big_endian());
    reg(0x0b00, 1, 0); /* a driver that turns the swap off */
    assert(big_endian());
    /* The ring's read pointer goes to memory in the byte order CP_RB_RPTR_ADDR's low bits ask for. */
    static const uint8_t lanes[4][4] = {{0x67, 0x45, 0x23, 0x01}, {0x45, 0x67, 0x01, 0x23}, {0x01, 0x23, 0x45, 0x67},
                                        {0x23, 0x01, 0x67, 0x45}};
    reg(0x0710, 1, 0x01234567);
    for (unsigned swap = 0; swap < 4; swap++) {
        uint8_t got[4];
        reg(0x070c, 1, 0x2000 | swap);
        assert(optics_frontend_gpu_read(d, 0x2000, got, 4) && !memcmp(got, lanes[swap], 4));
    }
    puts("PASS: SURFACE_CNTL keeps the boot display's swap through a read-modify-write; RPTR write-back lanes");
    return 0;
}
