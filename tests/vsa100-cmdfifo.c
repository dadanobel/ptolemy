/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Napalm r1.13, chapter 13 packets, chapter 15 readback, chapter 8.1 busy bits. */
#include "pt_vsa100.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static PtVsa100 card;
static uint8_t memory[PT_VSA_RAM];
enum { M = 0x80000, FB = 0x2000 };
static uint32_t rd(unsigned bar, unsigned a) {
    uint32_t x = 0;
    assert(pt_vsa100_mmio(&card, bar, a, 4, 0, &x) == 1);
    return x;
}
static void put(unsigned bar, unsigned a, uint32_t x) {
    assert(pt_vsa100_mmio(&card, bar, a, 4, 1, &x) == 1);
}
static void setup(unsigned id, unsigned at, unsigned ptr, unsigned sw) {
    unsigned b = M + 0x20 + 0x30 * id;
    put(0, b, at >> 12);
    put(0, b + 12, ptr);
    put(0, b + 20, ptr - 4);
    put(0, b + 28, ptr - 4);
    put(0, b + 4, 0x100 | (sw ? 0x400 : 0));
    assert(rd(0, b + 20) == ptr && rd(0, b + 28) == ptr);
}
static void fresh(unsigned sw) {
    uint32_t command = 3;
    memset(memory, 0, 65536);
    assert(pt_vsa100_init(&card, memory, sizeof memory, NULL, 0, NULL, 0));
    assert(pt_vsa100_config(&card, 4, 4, 1, &command) == 1);
    setup(0, FB, FB, sw);
}
static void queued(const uint32_t *w, unsigned n) {
    unsigned ptr = rd(0, M + 0x2c);
    for (unsigned i = 0; i < n; i++)
        put(1, FB + (ptr - FB + 4 * i) % 4096, w[i]);
    put(0, M + 0x28, n);
}
static void hardware_ring(void) {
    fresh(0);
    /* Packet 2, change clip0min and clip0max only. Out-of-order payload first. */
    put(1, FB + 8, 0x006400a0);
    assert(rd(0, M + 0x48) == 2 && rd(0, M + 0x44) == 0 && rd(0, M + 0x3c) == FB + 12);
    put(1, FB + 8, 0x006400a0);
    assert(rd(0, M + 0x48) == 2);
    put(1, FB, 2 | (3u << 3));
    assert(rd(0, M + 0x48) == 1 && rd(0, M + 0x44) == 1);
    assert(pt_vsa100_service(&card, 8) == 0 && rd(0, 0x10000c) == 0);
    put(1, FB + 4, 0x00050003);
    assert(rd(0, M + 0x44) == 3 && rd(0, M + 0x48) == 0 && (rd(0, 0) & 0xa00) == 0xa00);
    assert(pt_vsa100_service(&card, 1) == 1);
    assert(rd(0, 0x100008) == 0x00050003 && rd(0, 0x10000c) == 0x006400a0);
    assert(rd(0, M + 0x2c) == FB + 12 && !(rd(0, 0) & 0x1a00));
    /* Full-ring hole when the last word arrives before the first one. */
    fresh(0);
    put(1, FB + 4092, 0);
    assert(rd(0, M + 0x48) == 1023);
    put(1, FB, 0);
    assert(rd(0, M + 0x48) == 1022 && rd(0, M + 0x44) == 1);
    for (unsigned i = 1; i < 1023; i++)
        put(1, FB + 4 * i, 0);
    assert(rd(0, M + 0x48) == 0 && rd(0, M + 0x44) == 1024);
    assert(pt_vsa100_service(&card, 1024) == 1024 && rd(0, M + 0x2c) == FB);
    put(1, FB, 0);
    assert(pt_vsa100_service(&card, 1) == 1);
}
static void regular_packets(void) {
    fresh(1);
    /* Packet 1, count 2, 2D register #2, increment enabled. */
    uint32_t list[] = {0x0002c011, 0x00070004, 0x00500060, 4 | (0x802u << 3) | (5u << 15) | (2u << 29),
                       0x00090006, 0x5000,     0xdead,     0xbeef};
    queued(list, 8);
    assert(pt_vsa100_service(&card, 0) == 0 && rd(0, M + 0x44) == 8);
    assert(pt_vsa100_service(&card, 1) == 1 && rd(0, M + 0x44) == 5);
    assert(rd(0, 0x100008) == 0x00070004 && rd(0, 0x10000c) == 0x00500060);
    assert(pt_vsa100_service(&card, 1) == 1 && rd(0, M + 0x44) == 0);
    assert(rd(0, 0x100008) == 0x00090006 && rd(0, 0x100010) == 0x5000);
    /* Packet 5, first-word byte enables lanes 1/3, remaining word lanes 0/2. */
    uint32_t lfb[] = {5 | (2u << 3) | (5u << 26) | (10u << 22), 0x180, 0x11223344, 0x55667788};
    queued(lfb, 4);
    assert(pt_vsa100_service(&card, 1) == 1);
    assert(rd(1, 0x180) == 0x11003300 && rd(1, 0x184) == 0x00660088);
    /* The second stream is independently enabled and arbitrated by readiness. */
    setup(1, 0x5000, 0x5000, 1);
    put(1, 0x5000, 0);
    put(0, M + 0x58, 1);
    uint32_t nop = 0;
    queued(&nop, 1);
    assert((rd(0, 0) & 0x1a00) == 0x1a00);
    assert(pt_vsa100_service(&card, 1) == 1 && rd(0, M + 0x5c) == 0x5004 && rd(0, M + 0x44) == 1);
    assert(pt_vsa100_service(&card, 1) == 1);
}
static void control(void) {
    fresh(1);
    uint32_t seq[] = {8u | (0x1000u << 4), 0};
    put(1, 0x1000, 5 | (1u << 3));
    put(1, 0x1004, 0x80);
    put(1, 0x1008, 0x01234567);
    put(1, 0x100c, 2u << 3);
    queued(seq, 2);
    assert(pt_vsa100_service(&card, 1) == 1 && rd(0, M + 0x2c) == 0x1000 && rd(0, M + 0x44) == 1);
    assert(pt_vsa100_service(&card, 2) == 2 && rd(0, M + 0x2c) == FB + 4 && rd(1, 0x80) == 0x01234567);
    assert(pt_vsa100_service(&card, 1) == 1);
    put(0, M + 0x2c, FB + 4092);
    uint32_t wrap[] = {5 | (1u << 3), 0x84, 0x76543210};
    queued(wrap, 3);
    assert(pt_vsa100_service(&card, 1) == 1 && rd(1, 0x84) == 0x76543210 && rd(0, M + 0x2c) == FB + 8);
    uint32_t jmp = 24u | (FB << 4);
    queued(&jmp, 1);
    assert(pt_vsa100_service(&card, 1) == 1 && rd(0, M + 0x2c) == FB);
}
static void hole_interrupt(void) {
    fresh(0);
    put(0, 4, 1u << 18);
    put(0, 0x200004, 1u << 20);
    put(0, 0x44, 0); /* MCLK=GCLK=14.31818 MHz (Napalm 3.5, 9.1, 15.22). */
    put(0, M + 0x84, (1u << 22) | 1432);
    put(1, FB + 4, 0);
    pt_vsa100_clock(&card, 0);
    pt_vsa100_clock(&card, 100000);
    assert(!pt_vsa100_irq_line(&card));
    pt_vsa100_clock(&card, 100100);
    assert(pt_vsa100_irq_line(&card));
    put(0, 0x200004, 0x80100000);
    assert(!pt_vsa100_irq_line(&card));
    put(1, FB, 0);
    pt_vsa100_clock(&card, 1000000);
    assert(!pt_vsa100_irq_line(&card));
}
static void refusals(void) {
    const uint32_t bad[] = {7, 1, 2, 3, 4, 5, 16, 32};
    for (unsigned j = 0; j < sizeof bad / sizeof bad[0]; j++) {
        fresh(1);
        uint32_t w[] = {bad[j], 0};
        queued(w, 2);
        assert(pt_vsa100_service(&card, 10) == 0 && card.unknown[PT_VSA_CMD] == 1);
        assert(pt_vsa100_service(&card, 10) == 0 && card.unknown[PT_VSA_CMD] == 1);
    }
    fresh(1);
    uint32_t agp[] = {6, 0, 0, 0, 0};
    queued(agp, 5);
    assert(pt_vsa100_service(&card, 1) == 0 && card.unknown[PT_VSA_CMD] == 1);
    uint32_t cfg = 0x300;
    assert(pt_vsa100_mmio(&card, 0, M + 0x24, 4, 1, &cfg) == PT_VSA_REJECT);
    put(0, 0x10, 2); /* miscInit0 bit 1: the PCI FIFO only, the command FIFO keeps its registers */
    assert(rd(0, M + 0x44) != 0);
    put(0, 0x14, 1u << 19); /* miscInit1 bit 19: halts the command FIFO and resets its registers */
    put(0, 0x14, 0);
    assert(rd(0, M + 0x44) == 0 && !(rd(0, 0) & 0x1a00));
}
/* Napalm r1.13 13.1.8: a packet 5 into the texture port at BaseAddress 0x3a00000 is the 64 MiB download port at
 * 0x4000000 of the chip's address space. The Voodoo5 straps a 32 MiB BAR0 (cfg 0x48 = 0x45 on the card), which the CPU
 * cannot reach the port through; the command FIFO still can. A first texture download faulted the FIFO here (rc
 * PT_VSA_UNMAPPED on its first word). */
static void texture_port_beyond_aperture(void) {
    fresh(1);
    uint32_t straps = 0x45;
    assert(pt_vsa100_config(&card, 0x48, 4, 1, &straps) == 1);
    uint32_t x = 0x12345678;
    assert(pt_vsa100_mmio(&card, 0, 0x4000000, 4, 1, &x) == PT_VSA_UNMAPPED); /* the CPU: outside the aperture */
    uint32_t w[] = {5 | (2u << 3) | (3u << 30), 0x3a00000, 0xa1b2c3d4, 0x01020304};
    queued(w, 4);
    assert(pt_vsa100_service(&card, 1) == 1 && card.unknown[PT_VSA_CMD] == 0);
    assert(rd(0, M + 0x2c) == FB + 16 && rd(0, M + 0x44) == 0);
    assert(memory[0] == 0xd4 && memory[1] == 0xc3 && memory[2] == 0xb2 && memory[3] == 0xa1);
    assert(memory[4] == 0x04 && memory[7] == 0x01);
    uint32_t low[] = {5 | (1u << 3) | (3u << 30), 0xa00008, 0x55667788}; /* the port's offset 0xa00008 itself */
    queued(low, 3);
    assert(pt_vsa100_service(&card, 1) == 1 && card.unknown[PT_VSA_CMD] == 0);
    assert(memory[0xa00008] == 0x88 && memory[0xa0000b] == 0x55);
}
/* 3dfx's OpenGL draws a quad as one packet 3 whose header carries setup-mode bit 4 (header bit 26): a strip of four
 * packed-colour vertices. Header bits 22-27 are the setup mode (Glide's SSTCP_PKT3_SMODE, [27:22]); the FIFO faulted
 * on it as a reserved bit. */
static void icd_quad(void) {
    fresh(1);
    uint32_t w[25] = {0x14022d0b}; /* RGB, A, Wb and ST1: x, y, ARGB, 1/w, s1, t1 per vertex */
    for (unsigned i = 1; i < 25; i++)
        w[i] = 0x3f800000;
    queued(w, 25);
    assert(pt_vsa100_service(&card, 1) == 1 && card.unknown[PT_VSA_CMD] == 0);
    assert(rd(0, M + 0x2c) == FB + 100 && rd(0, M + 0x44) == 0);
}
/* Glide 3's 2D clear ends with a 2D NOP whose packet-4 mask is its rectfill command, 105h (gglide.c:
 * REG_GROUP_BEGIN_WAX(command, 1, command)), then nopCMD: the card takes NOP, reserved 78h and launch word 4 from
 * those words and goes on after them. In SLI Glide clears this way, and the FIFO faulted. */
static void glide_clear_nop(void) {
    fresh(1);
    uint32_t w[] = {0x0082c0e4, 0x100, 0x00010241, 0, 0};
    queued(w, 5);
    assert(pt_vsa100_service(&card, 2) == 2 && card.unknown[PT_VSA_CMD] == 0 && card.unknown[PT_VSA_2D] == 0);
    assert(rd(0, M + 0x2c) == FB + 20 && rd(0, M + 0x44) == 0 && rd(0, 0x100070) == 0x100);
}
int main(void) {
    glide_clear_nop();
    hardware_ring();
    regular_packets();
    control();
    hole_interrupt();
    refusals();
    texture_port_beyond_aperture();
    icd_quad();
    puts("CMDFIFO: hardware and software rings, holes, arbitration, packets and PCI refusals passed");
}
