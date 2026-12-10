/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "net.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* UniNorth 2 GEM. MMIO and descriptors are little endian, frames stay in wire order. */
enum {
    STATUS = 0x0c,
    MASK = 0x10,
    ACK = 0x14,
    ALIAS = 0x1c,
    PCI_ERR = 0x1000,
    PCI_MASK = 0x1004,
    RESET = 0x1010,
    TX_KICK = 0x2000,
    TX_CFG = 0x2004,
    TX_BASE = 0x2008,
    TX_DONE = 0x2100,
    TX_FIFO = 0x2118,
    RX_CFG = 0x4000,
    RX_BASE = 0x4004,
    RX_KICK = 0x4100,
    RX_DONE = 0x4104,
    RX_FIFO = 0x4120,
    TX_RST = 0x6000,
    RX_RST = 0x6004,
    TX_STAT = 0x6010,
    RX_STAT = 0x6014,
    TX_MASK = 0x6020,
    RX_MASK = 0x6024,
    TX_MAC = 0x6030,
    RX_MAC = 0x6034,
    MAX_FRAME = 0x6054,
    ADDR = 0x6080,
    HASH = 0x60c0,
    RX_COUNT = 0x6118,
    CLOCK = 0x6200,
    DATA = 0x6204,
    DRIVE = 0x6208,
    FRAME = 0x620c,
    MIF = 0x6210,
    MIF_MASK = 0x6214,
    MIF_STAT = 0x6218
};
#define REG(a) n->reg[(a) / 4]
enum {
    TX_INT = 1,
    TX_ALL = 2,
    TX_ONE = 4,
    RX_ONE = 16,
    RX_FULL = 32,
    TX_IRQ = 0x4000,
    RX_IRQ = 0x8000,
    MIF_IRQ = 0x20000,
    PCI_IRQ = 0x40000
};

/* The interrupt causes now: STATUS, and the TX, RX, PCI error and MIF summaries their masks let through. */
static uint32_t events(const PtNetGem *n) {
    uint32_t s = n->status;
    if (REG(TX_STAT) & ~REG(TX_MASK))
        s |= TX_IRQ;
    if (REG(RX_STAT) & ~REG(RX_MASK))
        s |= RX_IRQ;
    if (REG(PCI_ERR) & ~REG(PCI_MASK))
        s |= PCI_IRQ;
    if ((REG(MIF) & 2) && (REG(MIF_STAT) & ~REG(MIF_MASK) & 0xffff))
        s |= MIF_IRQ;
    return s;
}
static void irq_line(PtNetGem *n) {
    if (n->irq)
        n->irq(n->opaque, !!(events(n) & ~REG(MASK)));
}
/* The PHY after a reset: a BCM5201 (ID 0040 6211) with autonegotiation on, advertising 10 and 100 Mb/s at both
 * duplexes. */
static void phy_reset(PtNetGem *n) {
    memset(n->phy, 0, sizeof n->phy);
    n->phy[0] = 0x3100;
    n->phy[2] = 0x0040;
    n->phy[3] = 0x6211; /* BCM5201, revision 1 */
    n->phy[4] = 0x01e1;
}
static int linked(const PtNetGem *n) {
    return n->link_up && !(n->phy[0] & 0x0c00);
}
/* The PHY registers that follow the host's link: BMSR (link, autonegotiation done), the partner's abilities, and the
 * BCM5201's auxiliary status (speed, duplex). */
static uint16_t phy_status(const PtNetGem *n, unsigned reg) {
    int up = linked(n);
    switch (reg) {
    case 1:
        return 0x7809 | (up ? 4 : 0) | (up && (n->phy[0] & 0x1000) ? 0x20 : 0);
    case 5:
        return up ? 0x41e1 : 0;
    case 0x18:
        return up ? ((n->phy[0] & 0x1000) ? 3 : ((n->phy[0] >> 12) & 2) | ((n->phy[0] >> 8) & 1)) : 0;
    default:
        return n->phy[reg];
    }
}
/* A PHY register read; reading the interrupt register (1Ah) clears its events. */
static uint16_t phy_read(PtNetGem *n, unsigned reg) {
    n->phy_reads++;
    uint16_t val = phy_status(n, reg);
    if (reg == 0x1a)
        n->phy[reg] &= 0x4000;
    return val;
}
/* A PHY register write: BMCR's reset bit resets the PHY; the status and ID registers keep their values. */
static void phy_write(PtNetGem *n, unsigned reg, uint16_t v) {
    if (!reg && (v & 0x8000))
        phy_reset(n);
    else if (!reg)
        n->phy[0] = v & ~0x8200u;
    else if (reg != 1 && reg != 2 && reg != 3 && reg != 5 && reg != 0x18)
        n->phy[reg] = v;
}
/* The host's link into the PHY (a change is an interrupt event), then the MIF's automatic polling (poll on, frame
 * mode): the polled register into MIF status, with the bits that changed. */
static void link_poll(PtNetGem *n) {
    int up = n->io.link && n->io.link(n->io.opaque);
    if (n->link_up != up)
        n->phy[0x1a] |= 2;
    n->link_up = up;
    if ((REG(MIF) & 7) != 2)
        return;
    unsigned addr = (REG(MIF) >> 10) & 31, reg = (REG(MIF) >> 3) & 31;
    uint32_t val = addr ? 0xffff : phy_read(n, reg);
    uint32_t old = REG(MIF_STAT);
    REG(MIF_STAT) = (val << 16) | ((old | ((old >> 16) ^ val)) & 0xffff);
}
/* One MDIO clock of the MIF's bit-bang mode: the driver's bits in (start, opcode, PHY and register address), a read's
 * reply out; a complete write frame goes to the PHY. */
static void bit_clock(PtNetGem *n) {
    if (!REG(DRIVE)) {
        n->mdio_pin = 1;
        if (n->mdio_read_bits)
            n->mdio_pin = (n->mdio_reply >> --n->mdio_read_bits) & 1;
        return;
    }
    unsigned bit = REG(DATA) & 1;
    if (!n->mdio_active && bit)
        return; /* idle/preamble before ST=01 */
    n->mdio_active = 1;
    n->mdio_shift = (n->mdio_shift << 1) | bit;
    ++n->mdio_bits;
    if (n->mdio_bits == 2 && n->mdio_shift != 1) {
        n->mdio_bits = 1;
        n->mdio_shift = 0;
    }
    if (n->mdio_bits == 14 && (n->mdio_shift >> 10) == 6) {
        unsigned addr = (n->mdio_shift >> 5) & 31;
        n->mdio_reply = addr ? 0x3ffff : (0x20000u | phy_read(n, n->mdio_shift & 31));
        n->mdio_read_bits = 18;
    } else if (n->mdio_bits < 32)
        return;
    else if ((n->mdio_shift >> 28) == 5 && !((n->mdio_shift >> 23) & 31) && ((n->mdio_shift >> 16) & 3) == 2)
        phy_write(n, (n->mdio_shift >> 18) & 31, n->mdio_shift);
    n->mdio_active = n->mdio_bits = 0;
    n->mdio_shift = 0;
}
void pt_net_gem_pci(uint8_t c[256], uint8_t mask[256]) {
    memset(c, 0, 256);
    memset(mask, 0, 256);
    pt_write_le(c, 4, 0x0032106b);
    c[11] = 2;
    c[0x3d] = 1;
    mask[4] = 6;
    pt_write_le(mask + 0x10, 4, ~(PT_GEM_BAR_SIZE - 1u));
}
/* A software reset stops an engine and empties its FIFO; the descriptor ring's base stays. Apple's drivers count on it:
 * restartReceiver and restartTransmitter (AppleGMACEthernet, Mac OS X 10.2-10.5) reset one engine and start it again
 * on the same ring without writing the base. Jaguar's runs after 5 s without a received frame; a cleared base sent
 * the next frames' descriptors to physical page 0 (b6-121b: 25 faults, receiver left off, no network). */
static void reset_dma(PtNetGem *n, unsigned bits) {
    if (bits & 1) {
        uint32_t lo = REG(TX_BASE), hi = REG(TX_BASE + 4);
        memset(&REG(TX_KICK), 0, TX_FIFO - TX_KICK);
        REG(TX_BASE) = lo;
        REG(TX_BASE + 4) = hi;
        REG(TX_MAC) = REG(TX_STAT) = 0;
        REG(TX_CFG) = 0x118010;
        n->status &= ~(TX_INT | TX_ALL | TX_ONE);
    }
    if (bits & 2) {
        uint32_t lo = REG(RX_BASE), hi = REG(RX_BASE + 4);
        memset(&REG(RX_CFG), 0, RX_FIFO - RX_CFG);
        REG(RX_BASE) = lo;
        REG(RX_BASE + 4) = hi;
        REG(RX_MAC) = REG(RX_STAT) = 0;
        REG(RX_CFG) = 0x1000010;
        REG(0x4020) = 0xf8;
        n->rx_pending = 0;
        n->status &= ~(RX_ONE | RX_FULL);
    }
}
void pt_net_gem_init(PtNetGem *n, PtRam ram, const uint8_t mac[6], PtNetIo io, void (*irq)(void *, int), void *opaque) {
    memset(n, 0, sizeof *n);
    n->ram = ram;
    n->io = io;
    n->irq = irq;
    n->opaque = opaque;
    memcpy(n->mac, mac, 6);
    for (unsigned i = 0; i < 3; i++)
        REG(ADDR + 4 * (2 - i)) = (mac[2 * i] << 8) | mac[2 * i + 1];
    reset_dma(n, 3);
    REG(PCI_MASK) = 7;
    REG(0x6028) = 7;
    REG(MASK) = ~0u;
    REG(TX_MASK) = 0x1ff;
    REG(RX_MASK) = 0x7f;
    REG(MIF_MASK) = 0xffff;
    REG(TX_FIFO) = 144;
    REG(RX_FIFO) = 320;
    REG(MAX_FRAME) = 1518;
    REG(0x6050) = 64;
    n->mdio_pin = 1;
    phy_reset(n);
    link_poll(n);
    irq_line(n);
}
static unsigned ring_size(unsigned cfg) {
    unsigned shift = (cfg >> 1) & 15;
    return shift <= 8 ? 32u << shift : 0;
}
static uint8_t *dma(PtNetGem *n, uint64_t addr, unsigned len, int write, int *busy) {
    if (addr > UINT32_MAX || len > UINT32_MAX - addr + 1)
        return NULL;
    return pt_ram_use(n->ram, (uint32_t)addr, len, write, busy);
}
static uint64_t descriptor(const PtNetGem *n, unsigned reg, unsigned index) {
    if (REG(reg + 4))
        return UINT64_MAX; /* PtRam addresses are 32-bit. */
    return (uint64_t)(REG(reg) & ~0x7ffu) + index * 16u;
}
static void fault(PtNetGem *n, unsigned cfg) {
    ++n->faults;
    REG(PCI_ERR) |= 4;
    REG(cfg) &= ~1u;
}
/* The 16-bit one's complement checksum of `count` bytes, for the TX and RX checksum offload. */
static uint16_t checksum(const uint8_t *data, unsigned count) {
    uint32_t sum = 0;
    for (unsigned i = 0; i < count; i += 2)
        sum += (data[i] << 8) | (i + 1 < count ? data[i + 1] : 0);
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}
/* A partial frame or a busy backend leaves the first descriptor pending. */
static int transmit(PtNetGem *n) {
    unsigned size = ring_size(REG(TX_CFG)), pos = REG(TX_DONE), kick = REG(TX_KICK);
    if (pos == kick)
        return 0;
    if (pos >= size || kick >= size)
        goto bad;
    uint8_t frame[PT_NET_FRAME];
    unsigned count = 0, flags = 0, first = 0;
    do {
        int busy = 0;
        uint8_t *d = dma(n, descriptor(n, TX_BASE, pos), 16, 0, &busy);
        if (busy)
            return 0;
        if (!d)
            goto bad;
        uint32_t control = pt_read_le(d, 4);
        unsigned len = control & 0x7fff;
        int start_of_frame = pos == REG(TX_DONE);
        if (start_of_frame != !!(control & 0x80000000u) || len > sizeof frame - count)
            goto bad;
        if (start_of_frame) {
            first = control;
            flags = pt_read_le(d + 4, 4);
        }
        uint8_t *p = len ? dma(n, pt_read_le(d + 8, 8), len, 0, &busy) : frame;
        if (busy)
            return 0;
        if (!p)
            goto bad;
        memcpy(frame + count, p, len);
        count += len;
        pos = (pos + 1) & (size - 1);
        if (!(control & 0x40000000u))
            continue;
        if (first & 0x20000000) {
            unsigned start = (first >> 15) & 63, stuff = (first >> 21) & 255;
            if (((start | stuff) & 1) || start >= count || stuff + 2 > count)
                goto bad;
            uint16_t c = checksum(frame + start, count - start);
            frame[stuff] = c >> 8;
            frame[stuff + 1] = (uint8_t)c;
        }
        if (count < 60) {
            memset(frame + count, 0, 60 - count);
            count = 60;
        }
        int err = n->io.send ? n->io.send(n->io.opaque, frame, count) : ENETDOWN;
        if (err == EAGAIN)
            return 0;
        if (err)
            goto bad;
        REG(TX_DONE) = pos;
        ++n->tx;
        REG(TX_STAT) |= 1;
        n->status |= TX_ONE | ((flags & 1) ? TX_INT : 0) | (pos == kick ? TX_ALL : 0);
        return 1;
    } while (pos != kick);
    return 0;
bad:
    fault(n, TX_CFG);
    return 0;
}
/* Ethernet's CRC-32 of `len` bytes, bit-reversed as on the wire; the receive hash filter takes its top 8 bits. */
static uint32_t wire_crc(const uint8_t *p, unsigned len) {
    uint32_t crc = ~0u;
    for (unsigned i = 0; i < len; i++) {
        crc ^= p[i];
        for (unsigned b = 0; b < 8; b++)
            crc = (crc >> 1) ^ ((0u - (crc & 1)) & 0xedb88320);
    }
    return ~crc;
}
/* Whether the RX MAC takes this frame: promiscuous or broadcast, one of the station addresses, the multicast hash
 * (*flags: the hash bits for the descriptor), or the address filter with its masks. */
static int accept(const PtNetGem *n, const uint8_t *p, uint32_t *flags) {
    unsigned cfg = REG(RX_MAC);
    if ((cfg & 8) || !memcmp(p, "\xff\xff\xff\xff\xff\xff", 6))
        return 1;
    for (unsigned slot = 0; slot < 2; slot++) {
        unsigned i = 0;
        for (; i < 3; i++)
            if ((REG(ADDR + 4 * (slot * 3 + 2 - i)) & 0xffff) != (unsigned)(p[2 * i] * 256 + p[2 * i + 1]))
                break;
        if (i == 3) {
            if (slot)
                *flags = 0x20000000;
            return 1;
        }
    }
    if ((p[0] & 1) && (cfg & 16))
        return 1;
    if ((p[0] & 1) && (cfg & 32)) {
        uint32_t crc = wire_crc(p, 6);
        unsigned h = crc >> 24;
        if (REG(HASH + (15 - h / 16) * 4) & (1u << (h % 16))) {
            *flags = 0x10000000 | ((crc >> 16) << 12);
            return 1;
        }
    }
    if (cfg & 64) {
        unsigned upper = REG(0x60b0);
        for (unsigned i = 0; i < 3; i++) {
            unsigned word = (p[2 * i] << 8) | p[2 * i + 1];
            unsigned mask = i == 2 ? REG(0x60b4) & 0xffff : 0;
            if (i != 2)
                for (unsigned j = 0; j < 4; j++)
                    if (upper & (1u << ((1 - i) * 4 + j)))
                        mask |= 15u << (4 * j);
            if ((word ^ REG(0x60a4 + 4 * (2 - i))) & mask)
                return 0;
        }
        return 1;
    }
    return 0;
}
/* One frame from the host into the next RX descriptor the driver gave (frames accept refuses are dropped). Without a
 * free descriptor the frame waits for the next call. 1: go on. */
static int receive(PtNetGem *n) {
    uint8_t *frame = n->rx_frame;
    if (!n->rx_pending) {
        int got = n->io.receive(n->io.opaque, frame, PT_NET_FRAME);
        if (got <= 0)
            return 0;
        if (got > PT_NET_FRAME || got < 14 || got + 4 > (int)(REG(MAX_FRAME) & 0x7fff)) {
            ++n->dropped;
            return 1;
        }
        n->rx_pending = (unsigned)got;
    }
    unsigned len = n->rx_pending, cfg = REG(RX_CFG), pos = REG(RX_DONE), size = ring_size(cfg);
    uint32_t flags = 0;
    if (!accept(n, frame, &flags))
        goto drop;
    if (pos >= size || REG(RX_KICK) >= size)
        goto bad;
    if (pos == REG(RX_KICK))
        goto full;
    int busy = 0;
    uint64_t desc = descriptor(n, RX_BASE, pos);
    uint8_t *d = dma(n, desc, 16, 0, &busy);
    if (busy)
        return 0;
    if (!d)
        goto bad;
    /* Kick publishes the buffer. OWN and length are outputs, not a capacity contract. */
    unsigned off = (cfg >> 10) & 7;
    unsigned wire = len < 60 ? 60 : len, payload = wire;
    unsigned declared = (frame[12] << 8) | frame[13];
    if ((REG(RX_MAC) & 2) && declared <= 1500 && declared + 14 < payload)
        payload = declared + 14;
    unsigned bytes = payload + ((REG(RX_MAC) & 4) ? 0 : 4);
    uint64_t buf = pt_read_le(d + 8, 8) & ~UINT64_C(7);
    if (buf > UINT32_MAX)
        goto bad;
    uint8_t *p = dma(n, buf + off, bytes, 1, &busy);
    if (busy)
        return 0;
    if (!p)
        goto bad;
    d = dma(n, desc, 8, 1, &busy);
    if (busy)
        return 0;
    if (!d)
        goto bad;
    memset(frame + len, 0, wire - len);
    memcpy(p, frame, payload);
    if (bytes > payload)
        pt_write_le(p + payload, 4, wire_crc(frame, wire));
    unsigned start = (cfg >> 13) & 126;
    pt_write_le(d, 2, start < bytes ? checksum(p + start, bytes - start) : 0);
    pt_write_le(d + 4, 4, flags);
    pt_write_le(d + 2, 2, bytes);
    REG(RX_DONE) = (pos + 1) & (size - 1);
    REG(RX_COUNT) = (REG(RX_COUNT) + 1) & 0xffff;
    REG(RX_STAT) |= 1;
    n->status |= RX_ONE;
    ++n->rx;
    n->rx_pending = 0;
    return 1;
full:
    n->status |= RX_FULL;
drop:
    ++n->dropped;
    n->rx_pending = 0;
    return 1;
bad:
    fault(n, RX_CFG);
    n->rx_pending = 0;
    return 0;
}
void pt_net_gem_service(PtNetGem *n) {
    link_poll(n);
    if (n->bus_master && linked(n)) {
        if ((REG(TX_CFG) & REG(TX_MAC) & 1))
            for (unsigned i = 0; i < PT_NET_QUEUE && transmit(n); i++) {
            }
        if ((REG(RX_CFG) & REG(RX_MAC) & 1) && n->io.receive)
            for (unsigned i = 0; i < PT_NET_QUEUE && receive(n); i++) {
            }
    }
    irq_line(n);
}
uint64_t pt_net_gem_deadline(const PtNetGem *n) {
    (void)n;
    return UINT64_MAX; /* The backend and the CPU-owner service loop supply wakeups. */
}
int pt_net_gem_access(PtNetGem *n, unsigned at, uint8_t *p, unsigned size, int write) {
    if (p && (size == 1 || size == 2) && !(at & (size - 1)) && at < PT_GEM_BAR_SIZE) {
        /* Byte enables: Mac OS 9's driver reads and writes many registers as halfwords and bytes (u655, u659). A narrow
         * read takes its lanes of the register as read; a narrow write merges its lanes into the stored value (no
         * read side effects) and writes the whole register. */
        uint8_t w[4];
        unsigned base = at & ~3u;
        if (write) {
            pt_write_le(w, 4, base < sizeof n->reg ? REG(base) : 0);
            memcpy(w + (at & 3), p, size);
            return pt_net_gem_access(n, base, w, 4, 1);
        }
        int e = pt_net_gem_access(n, base, w, 4, 0);
        if (!e)
            memcpy(p, w + (at & 3), size);
        return e;
    }
    /* Development: the first accesses in order - which driver, which registers, which sizes (A2). */
    if (n->reads + n->writes + n->refused < 64)
        fprintf(stderr, "gmac %s %05x size %u%s value %08x\n", write ? "write" : "read", at, size,
                (!p || size != 4 || (at & 3) || at >= PT_GEM_BAR_SIZE) ? " refused" : "",
                p && write && size == 4 ? (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24 : 0);
    if (!p || size != 4 || (at & 3) || at >= PT_GEM_BAR_SIZE) {
        n->refused++;
        return EINVAL;
    }
    if (write)
        n->writes++;
    else
        n->reads++;
    if (at >= sizeof n->reg) {
        if (!write)
            memset(p, 0, 4);
        return 0;
    }
    link_poll(n);
    uint32_t v;
    if (!write) {
        v = REG(at);
        switch (at) {
        case STATUS:
        case ALIAS:
            v = events(n) | (REG(TX_DONE) << 19);
            if (at == STATUS)
                n->status &= ~0x7fu;
            break;
        case TX_STAT:
        case RX_STAT:
        case PCI_ERR:
            REG(at) = 0;
            break;
        case MIF_STAT:
            REG(at) &= 0xffff0000;
            break;
        case MIF:
            v = (v & ~0x300u) | (((v & 5) == 4) ? (uint32_t)n->mdio_pin << 8 : 0x100);
            break;
        }
        pt_write_le(p, 4, v);
        irq_line(n);
        return 0;
    }
    v = (uint32_t)pt_read_le(p, 4);
    switch (at) {
    case STATUS:
    case ALIAS:
    case TX_DONE:
    case RX_DONE:
    case RX_FIFO:
    case TX_FIFO:
    case MIF_STAT:
    case RX_STAT:
    case TX_STAT:
    case PCI_ERR:
        break;
    case ACK:
        n->status &= ~(v & 0x7f);
        break;
    case RESET:
        reset_dma(n, v);
        REG(RESET) = v & 4;
        break;
    case TX_RST:
        REG(TX_MAC) = 0;
        REG(TX_STAT) = 0;
        break;
    case RX_RST:
        REG(RX_MAC) = 0;
        REG(RX_STAT) = 0;
        break;
    case TX_KICK:
        REG(at) = v & 0x1fff;
        break;
    case RX_KICK:
        REG(at) = v & 0x1ffc;
        break;
    case CLOCK:
        if (((REG(MIF) & 5) == 4) && !REG(CLOCK) && (v & 1))
            bit_clock(n);
        REG(at) = v & 1;
        break;
    case DATA:
    case DRIVE:
        REG(at) = v & 1;
        break;
    case FRAME: {
        unsigned reg = (v >> 18) & 31;
        REG(at) = v & ~0x10000u;
        if (!(REG(MIF) & 5) && (v >> 30) == 1 && !((v >> 23) & 31)) {
            if (((v >> 28) & 3) == 2)
                REG(at) = (v & 0xfffe0000u) | 0x10000 | phy_read(n, reg);
            if (((v >> 28) & 3) == 1) {
                phy_write(n, reg, v);
                REG(at) |= 0x10000;
            }
        }
        break;
    }
    default:
        REG(at) = v;
        break;
    }
    pt_net_gem_service(n);
    return 0;
}
