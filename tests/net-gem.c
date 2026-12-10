/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "net.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static PtNetGem nic;
static uint8_t ram[16384], before[sizeof ram], packet[64], sent[128];
static const uint8_t mac[] = {0x02, 3, 4, 5, 6, 7}, group[] = {1, 0, 0x5e, 0, 0, 1};
static int link_up, line, stalled, ready, sends, hold;
static unsigned sent_len;
static int send_packet(void *v, const uint8_t *p, unsigned len) {
    (void)v;
    if (stalled)
        return EAGAIN;
    assert(len <= sizeof sent);
    ++sends;
    sent_len = len;
    memcpy(sent, p, len);
    return 0;
}
static int get_packet(void *v, uint8_t *p, unsigned cap) {
    (void)v;
    assert(cap >= sizeof packet);
    if (!ready)
        return 0;
    ready = 0;
    memcpy(p, packet, sizeof packet);
    return sizeof packet;
}
static int up(void *v) {
    (void)v;
    return link_up;
}
static void irq(void *v, int active) {
    (void)v;
    line = active;
}
static int hook(void *v, uint32_t a, size_t len, int write) {
    (void)v;
    assert((uint64_t)a + len <= sizeof ram);
    return hold && a == 0x800 && write ? EAGAIN : 0;
}
static void setup(void) {
    static const PtRamHooks hooks = {hook, NULL};
    memset(ram, 0, sizeof ram);
    memset(packet, 0x11, sizeof packet);
    memcpy(packet, mac, 6);
    link_up = 1;
    line = ready = stalled = sends = hold = 0;
    pt_net_gem_init(&nic, (PtRam){ram, sizeof ram, &hooks}, mac, (PtNetIo){NULL, send_packet, get_packet, up}, irq,
                    NULL);
    nic.bus_master = 1;
}
static void wr(unsigned reg, uint32_t v) {
    uint8_t b[4];
    pt_write_le(b, 4, v);
    assert(!pt_net_gem_access(&nic, reg, b, 4, 1));
}
static uint32_t rd(unsigned reg) {
    uint8_t b[4];
    assert(!pt_net_gem_access(&nic, reg, b, 4, 0));
    return pt_read_le(b, 4);
}
static void identity_reset(void) {
    uint8_t c[256], m[256], buf[4];
    setup();
    pt_net_gem_pci(c, m);
    assert(pt_read_le(c, 4) == 0x0032106b && c[11] == 2 && c[0x3d] == 1 && pt_read_le(m + 16, 4) == 0xffe00000);
    assert(rd(0x10) == UINT32_MAX && rd(0x6010) == 0 && rd(0x4120) > 0);
    wr(0x2004, 5);
    wr(0x4000, 7);
    wr(0x6030, 1);
    wr(0x6034, 1);
    wr(0x1010, 1);
    assert(rd(0x1010) == 0 && rd(0x2004) == 0x118010 && rd(0x6030) == 0 && rd(0x4000) == 7);
    wr(0x1010, 2);
    assert(rd(0x4000) == 0x1000010 && rd(0x6034) == 0 && !line);
    uint8_t half[2];
    uint32_t mif = rd(0x6210);
    assert(!pt_net_gem_access(&nic, 0x6210, half, 2, 0) && pt_read_le(half, 2) == (mif & 0xffff));
    assert(!pt_net_gem_access(&nic, 0x6212, half, 2, 0) && pt_read_le(half, 2) == mif >> 16);
    assert(pt_net_gem_access(&nic, 0x6211, half, 2, 0) == EINVAL && pt_net_gem_access(&nic, 0x6081, half, 2, 1) == EINVAL);
    wr(0x6080, 0x11223344);
    pt_write_le(half, 2, 0xbeef);
    assert(!pt_net_gem_access(&nic, 0x6082, half, 2, 1) && rd(0x6080) == 0xbeef3344);
    half[0] = 0x5a;
    assert(!pt_net_gem_access(&nic, 0x6081, half, 1, 1) && rd(0x6080) == 0xbeef5a44);
    assert(pt_net_gem_access(&nic, PT_GEM_BAR_SIZE, buf, 4, 0) == EINVAL);
    assert(pt_net_gem_access(&nic, 1, buf, 4, 0) == EINVAL && pt_net_gem_deadline(&nic) == UINT64_MAX);
}
static uint32_t frame_read(unsigned addr, unsigned reg) {
    wr(0x620c, 0x60000000 | (addr << 23) | (reg << 18));
    return rd(0x620c) & 0x1ffff;
}
static void bits(unsigned v, unsigned count) {
    while (count) {
        wr(0x6200, 0);
        wr(0x6204, (v >> --count) & 1);
        wr(0x6200, 1);
    }
}
static unsigned serial_read(unsigned reg) {
    wr(0x6208, 1);
    bits(~0u, 32);
    bits(6, 4);
    bits(0, 5);
    bits(reg, 5);
    wr(0x6208, 0);
    unsigned out = 0;
    for (int i = 0; i < 18; i++) {
        wr(0x6200, 0);
        wr(0x6200, 1);
        out = (out << 1) | ((rd(0x6210) >> 8) & 1);
    }
    assert(out >> 16 == 2);
    return out & 65535;
}
static void mii(void) {
    setup();
    assert(frame_read(0, 2) == 0x10040 && frame_read(0, 3) == 0x16211);
    assert(!(frame_read(1, 2) & 0x10000));
    assert((frame_read(0, 1) & 0x24) == 0x24);
    link_up = 0;
    assert(!(frame_read(0, 1) & 0x24));
    link_up = 1;
    wr(0x620c, 0x50000000 | (4u << 18) | 0x20161);
    assert(frame_read(0, 4) == 0x10161);
    wr(0x6210, 4);
    assert(serial_read(2) == 0x40 && serial_read(3) == 0x6211);
    wr(0x6208, 1);
    bits(0x501201a1, 32);
    assert(serial_read(4) == 0x1a1);
    wr(0x6210, (1u << 3) | 2);
    wr(0x6214, ~4u);
    wr(0x10, ~0x20000u);
    assert((rd(0x6210) & 0x3ff) == 0x10a && (rd(0x6218) >> 16 & 4) && !line);
    link_up = 0;
    pt_net_gem_service(&nic);
    assert(line && (rd(0x0c) & 0x20000) && line);
    assert((rd(0x6218) & 4) && !line);
}
static void tx_desc(unsigned slot, unsigned f, unsigned irqbit, uint64_t buf) {
    uint8_t *d = ram + 0x800 + slot * 16;
    pt_write_le(d, 4, f);
    pt_write_le(d + 4, 4, irqbit);
    pt_write_le(d + 8, 8, buf);
}
static void tx(void) {
    setup();
    memcpy(ram + 0x2400, packet, 64);
    wr(0x2008, 0x800);
    wr(0x2004, 1);
    wr(0x6030, 1);
    wr(0x10, ~1u);
    tx_desc(0, 0xc0000040, 1, 0x2400);
    nic.bus_master = 0;
    wr(0x2000, 1);
    assert(!sends);
    nic.bus_master = 1;
    stalled = 1;
    pt_net_gem_service(&nic);
    assert(!sends && !rd(0x2100));
    stalled = 0;
    pt_net_gem_service(&nic);
    assert(sends == 1 && sent_len == 64 && !memcmp(sent, packet, 64) && rd(0x2100) == 1 && line);
    assert((rd(0x1c) & 7) == 7 && line);
    wr(0x14, 1);
    assert(!line && (rd(0xc) & 7) == 6 && !(rd(0x1c) & 7));
    tx_desc(1, 0x80000011, 1, 0x2400);
    tx_desc(2, 19, 0, 0x2411);
    tx_desc(3, 0x4000001c, 0, 0x2424);
    wr(0x2000, 3);
    assert(sends == 1 && rd(0x2100) == 1);
    wr(0x2000, 4);
    assert(sends == 2 && !memcmp(sent, packet, 64) && rd(0x2100) == 4 && line);
    tx_desc(4, 0xc0000040u | 0x20000000u | (14u << 15) | (16u << 21), 1, 0x2400);
    wr(0x2000, 5);
    assert(sent[16] == 0x55 && sent[17] == 0x55); /* 25 words of 0x1111 */
    for (unsigned i = 5; i < 32; i++)
        tx_desc(i, 0xc0000040, 0, 0x2400);
    wr(0x2000, 0);
    assert(rd(0x2100) == 0 && sends == 30);
}
static void rx_init(void) {
    setup();
    for (unsigned i = 0; i < 32; i++) {
        pt_write_le(ram + 0x802 + i * 16, 2, 0x8100);
        pt_write_le(ram + 0x808 + i * 16, 8, 0x1000 + i * 256);
    }
    wr(0x4004, 0x800);
    wr(0x4100, 4);
    wr(0x6034, 5);
    wr(0x4000, 1 | (2 << 10) | (14 << 13));
    wr(0x10, ~16u);
}
static void arrival(const uint8_t *dst) {
    memcpy(packet, dst, 6);
    ready = 1;
    pt_net_gem_service(&nic);
}
static void rx(void) {
    rx_init();
    hold = 1;
    memcpy(before, ram, sizeof ram);
    arrival(mac);
    assert(!ready && !nic.rx && !memcmp(before, ram, sizeof ram));
    hold = 0;
    pt_net_gem_service(&nic);
    assert(line && rd(0x4104) == 1 && pt_read_le(ram + 0x802, 2) == 64);
    assert(pt_read_le(ram + 0x800, 2) == 0x5555 && !memcmp(ram + 0x1002, packet, 64) && ram[0x1001] == 0);
    assert((rd(0xc) & 16) && !line);
    const uint8_t other[] = {2, 3, 4, 5, 6, 8}, broadcast[] = {255, 255, 255, 255, 255, 255};
    arrival(other);
    arrival(group);
    assert(nic.rx == 1 && nic.dropped == 2);
    arrival(broadcast);
    assert(nic.rx == 2);
    wr(0x6034, 0x25);
    /* Ethernet CRC32(01:00:5e:00:00:01) = 0x264b3a01. */
    wr(0x60c0 + 4 * (15 - 2), 1u << 6);
    arrival(group);
    assert(nic.rx == 3 && pt_read_le(ram + 0x824, 4) == (0x10000000u | (0x264bu << 12)));
    arrival(mac);
    memcpy(before, ram, sizeof ram);
    arrival(mac);
    assert(nic.rx == 4 && nic.dropped == 3 && (rd(0xc) & 32) && !memcmp(before, ram, sizeof ram));
    wr(0x4100, 8);
    pt_write_le(ram + 0x842, 2, 0); /* Posted via Kick; prior OWN and size are ignored. */
    pt_write_le(ram + 0x848, 8, 0x1407);
    memcpy(before, ram, sizeof ram);
    arrival(mac);
    assert(nic.rx == 5 && pt_read_le(ram + 0x842, 2) == 64 && !memcmp(ram + 0x1402, packet, 64));
}
/* Apple's restartReceiver: RX DMA off, software RX reset, MAC off, every descriptor re-armed, kick, MAC and DMA on -
 * with no new base. The next frame goes to descriptor 0 of the same ring, nothing below it is touched. */
static void rx_restart(void) {
    rx_init();
    arrival(mac);
    assert(nic.rx == 1 && rd(0x4104) == 1);
    uint32_t cfg = rd(0x4000) & ~1u;
    wr(0x4000, cfg);
    wr(0x1010, 2);
    assert(rd(0x1010) == 0 && rd(0x4004) == 0x800 && rd(0x4104) == 0);
    wr(0x6034, 4);
    for (unsigned i = 0; i < 32; i++)
        pt_write_le(ram + 0x802 + i * 16, 2, 0x8100);
    wr(0x4100, 28);
    wr(0x6034, 5);
    wr(0x4000, cfg | 1);
    memset(ram, 0x77, 0x800);
    memcpy(before, ram, 0x800);
    memset(ram + 0x1000, 0, 256);
    arrival(mac);
    assert(nic.rx == 2 && !nic.faults && rd(0x4104) == 1 && pt_read_le(ram + 0x802, 2) == 64);
    assert(!memcmp(ram + 0x1002, packet, 64) && !memcmp(before, ram, 0x800));
    wr(0x2008, 0x900);
    wr(0x1010, 1);
    assert(rd(0x2008) == 0x900 && rd(0x2100) == 0);
}
static void rx_fcs(void) {
    for (unsigned pad = 0; pad < 2; pad++) {
        rx_init();
        packet[12] = 0;
        packet[13] = 5;
        wr(0x6034, 1 | (pad << 1));
        arrival(mac);
        unsigned size = pad ? 23 : 68;
        assert(pt_read_le(ram + 0x802, 2) == size);
        assert(pt_read_le(ram + 0x1002 + size - 4, 4) == 0x9ce07958);
        assert(pt_read_le(ram + 0x800, 2) == (pad ? 0xb6a4 : 0x1c3f));
    }
}
static void dma_faults(void) {
    for (unsigned mode = 0; mode < 4; mode++) {
        rx_init();
        wr(0x1004, 0);
        if (mode == 0)
            wr(0x4004, 0xfffff800);
        if (mode == 1)
            pt_write_le(ram + 0x808, 8, UINT64_MAX - 1);
        if (mode == 2)
            pt_write_le(ram + 0x808, 8, sizeof ram - 60);
        if (mode == 3)
            wr(0x4008, 1);
        memcpy(before, ram, sizeof ram);
        arrival(mac);
        assert(nic.faults == 1 && !nic.rx && !(rd(0x4000) & 1) && !memcmp(before, ram, sizeof ram));
        assert((rd(0x1c) & 0x40000) && rd(0x1000) == 4 && !(rd(0x1c) & 0x40000));
    }
    setup();
    wr(0x2008, 0x800);
    wr(0x2004, 1);
    wr(0x6030, 1);
    tx_desc(0, 0x80000010, 0, 0x2400);
    tx_desc(1, 0x40000030, 0, UINT64_C(1) << 32);
    memcpy(before, ram, sizeof ram);
    wr(0x2000, 2);
    assert(nic.faults == 1 && !sends && !rd(0x2100) && !memcmp(before, ram, sizeof ram));
}
int main(void) {
    identity_reset();
    mii();
    tx();
    rx();
    rx_fcs();
    rx_restart();
    dma_faults();
    puts("PASS GEM: PCI/reset, frame/serial MII, TX chain and retry, RX filtering, bounds and restart, IRQ and DMA faults.");
    return 0;
}
