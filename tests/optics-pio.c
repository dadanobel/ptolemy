/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The command processor's PIO queue, as Apple's ATIRadeon8500 (R200, RV250) drives it: CP_CSQ_CNTL's mode, the free
 * entries it reports, packets written to the data port, an indirect buffer launched from there and the sequence number
 * that must follow it, the ring registers left alone meanwhile, and the queue switched off. */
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
int main(void) {
    static uint8_t ram[4096];
    PtRadeonConfig c = {.ram = {ram, sizeof ram, NULL}};
    assert(!pt_radeon_create(&d, &c));
    reg(0x1000, 1, 0x00000578); /* the queue is off: the data port takes nothing */
    reg(0x1004, 1, 0x1111);
    assert(reg(0x15e0, 0, 0) != 0x1111);
    reg(0x0740, 1, 3u << 28); /* start_promo4_engine: the PIO queue, bus-mastered indirect buffers */
    assert(reg(0x0740, 0, 0) >> 28 == 3 && (reg(0x0740, 0, 0) & 0x1ff) >= 6);
    uint32_t idle = reg(0x0740, 0, 0) & 0x1ff;
    reg(0x1000, 1, 0x00000578); /* a type-0 packet: SCRATCH_REG0 */
    assert((reg(0x0740, 0, 0) & 0x1ff) == idle - 1); /* a header alone waits in the queue */
    reg(0x1004, 1, 0x1234);
    assert(reg(0x15e0, 0, 0) == 0x1234 && (reg(0x0740, 0, 0) & 0x1ff) == idle);
    /* an indirect buffer in video memory: SCRATCH_REG1 = 0xabcd, SCRATCH_REG0 = 6 */
    static const uint32_t ib[4] = {0x00000579, 0xabcd, 0x00000578, 6};
    uint32_t fb = reg(0x0148, 0, 0) << 16; /* MC_FB_LOCATION: where video memory starts for the GPU */
    for (unsigned k = 0; k < 4; k++) {
        uint8_t b[4] = {(uint8_t)ib[k], (uint8_t)(ib[k] >> 8), (uint8_t)(ib[k] >> 16), (uint8_t)(ib[k] >> 24)};
        assert(!pt_radeon_vram(d, 0x2000 + 4 * k, b, 4, 1));
    }
    static const uint32_t submit[6] = {0x000101ce, 0x2000, 4, 0x00000578, 7, 0x80000000}; /* as submit_buffer writes */
    for (unsigned k = 0; k < 6; k++)
        reg(0x1000 + 4 * k, 1, k == 1 ? fb + submit[k] : submit[k]);
    (void)pt_radeon_service(d, 1000000000);
    assert(reg(0x15e4, 0, 0) == 0xabcd);                         /* the buffer ran */
    assert(reg(0x15e0, 0, 0) == 7);                              /* and the sequence number came after its 6 */
    assert(!(reg(0x0e40, 0, 0) >> 31) && (reg(0x0740, 0, 0) & 0x1ff) == idle);
    reg(0x0714, 1, 0); /* stop_promo4_engine clears the ring's pointers: nothing of the queue moves */
    reg(0x0710, 1, 0);
    for (unsigned turn = 0; turn < 300; turn++) { /* around the queue's end */
        reg(0x1000 + 8 * (turn & 1), 1, 0x00000578);
        reg(0x1004 + 8 * (turn & 1), 1, 0x5000 + turn);
        assert(reg(0x15e0, 0, 0) == 0x5000 + turn);
    }
    reg(0x0740, 1, 0); /* off */
    reg(0x1000, 1, 0x00000578);
    reg(0x1004, 1, 0x2222);
    assert(reg(0x15e0, 0, 0) == 0x5000 + 299 && !(reg(0x0740, 0, 0) & 0x1ff));
    pt_radeon_close(d);
    puts("PASS: PIO command queue: free entries, packets, an indirect buffer in order, ring registers, off");
    return 0;
}
