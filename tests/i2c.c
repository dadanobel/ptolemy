/* SPDX-License-Identifier: GPL-2.0-or-later
 * The I2C cell and the memory modules' SPD EEPROMs, driven the way their users drive them: Apple Hardware Test's
 * TCMC99I2C (function 1 "I2C Register", function 2 "I2C UniN", its write routine) and the Linux driver's order of
 * the same steps. */
#include "i2c.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
enum { MODE, CONTROL, STATUS, ISR, IER, ADDR, SUBADDR, DATA };
static PtI2cCell cell;
static uint8_t rd(unsigned reg) {
    uint8_t b[4];
    assert(!pt_i2c_access(&cell, reg << 4 | cell.lane, b, 1, 0));
    return b[0];
}
static void wr(unsigned reg, uint8_t v) {
    assert(!pt_i2c_access(&cell, reg << 4 | cell.lane, &v, 1, 1));
}
static int idle(void) { /* lines high, not busy, nothing pending */
    return (rd(STATUS) & 0x19) == 0x18 && !rd(ISR) && !rd(CONTROL);
}
/* TCMC99I2C function 1 (code 0..26ch): walks a one through every register but control, status and interrupt status
 * and compares under the mask; restores what it found. Returns the number of miscompares. */
static unsigned aht_registers(void) {
    static const uint8_t mask[8] = {0x0c, 0x1f, 0x1f, 0x1f, 0x0f, 0x0f, 0xff, 0xff};
    uint8_t saved[8];
    unsigned bad = 0;
    for (unsigned r = 0; r < 8; r++)
        saved[r] = rd(r);
    for (unsigned r = 0; r < 8; r++)
        for (unsigned bit = 1; mask[r] != 0x1f && bit < 256; bit <<= 1) {
            wr(r, (uint8_t)(bit & mask[r]));
            bad += (rd(r) & mask[r]) != (bit & mask[r]);
        }
    for (unsigned r = 0; r < 8; r++)
        wr(r, saved[r]);
    return bad;
}
/* TCMC99I2C's read (code f60h..12b8h): combined mode on a port, address with the read bit, subaddress, XADDR; then
 * for each byte AAK set while more follow, ADDR (and what else is pending) cleared, DATA awaited. 0, 7 (no ACK from
 * the address) or 6 (the cell did not answer: here, at once). */
static int aht_read(unsigned port, uint8_t address, uint8_t sub, uint8_t *out, unsigned count) {
    int result = 0;
    wr(MODE, (uint8_t)(port << 4 | 0x0c));
    wr(ADDR, address);
    wr(ADDR, rd(ADDR) | 1);
    wr(SUBADDR, sub);
    wr(CONTROL, rd(CONTROL) | 2);
    if ((rd(CONTROL) & 2) && !(rd(ISR) & 2))
        return 6;
    if (!(rd(STATUS) & 2)) {
        wr(ISR, rd(ISR) | 2);
        result = 7;
    } else
        for (unsigned k = 1; k <= count; k++) {
            wr(CONTROL, k < count ? rd(CONTROL) | 1 : rd(CONTROL) & 0xfe);
            wr(ISR, rd(ISR) | 2);
            if (!(rd(ISR) & 1))
                return 6;
            out[k - 1] = rd(DATA);
            if (k == count)
                wr(ISR, rd(ISR) | 1);
        }
    if (rd(ISR) & 4)
        wr(ISR, rd(ISR) | 4);
    else
        result = result ? result : 8; /* the test itself does not wait for the stop; the cell must have sent it */
    return result;
}
/* TCMC99I2C's write (code 2920h..2b30h) after its address step: data register, ADDR cleared, DATA awaited, the ACK
 * read from the status register; after the last byte STOP in the control register, DATA cleared, STOP awaited.
 * Returns the number of bytes the slave acknowledged, -1 when the address was not. */
static int aht_write(unsigned port, uint8_t address, uint8_t sub, const uint8_t *in, unsigned count) {
    unsigned sent = 0;
    wr(MODE, (uint8_t)(port << 4 | 0x08));
    wr(ADDR, address & 0xfe);
    wr(SUBADDR, sub);
    wr(CONTROL, rd(CONTROL) | 2);
    assert(rd(ISR) & 2);
    if (!(rd(STATUS) & 2)) {
        wr(ISR, rd(ISR) | 2);
        assert(rd(ISR) & 4);
        wr(ISR, 4);
        return -1;
    }
    for (; sent < count; sent++) {
        wr(DATA, in[sent]);
        wr(ISR, rd(ISR) | 2);
        assert(rd(ISR) & 1);
        if (!(rd(STATUS) & 2))
            break;
    }
    if (sent == count)
        wr(CONTROL, rd(CONTROL) | 4);
    wr(ISR, rd(ISR) | 1);
    assert(rd(ISR) & 4);
    wr(ISR, rd(ISR) | 4);
    return (int)sent;
}
/* The Linux driver's read: AAK with the address when more than one byte is wanted; in the data step the interrupt is
 * cleared first and AAK dropped after it when one byte remains. */
static int linux_read(uint8_t address, uint8_t sub, uint8_t *out, unsigned count) {
    wr(MODE, 0x0c);
    wr(ADDR, address | 1);
    wr(SUBADDR, sub);
    wr(IER, 15);
    wr(CONTROL, 2);
    assert(rd(ISR) == 2);
    if (!(rd(STATUS) & 2)) {
        wr(ISR, 2);
        assert(rd(ISR) == 4);
        wr(ISR, 4);
        return ENXIO;
    }
    if (count > 1)
        wr(CONTROL, 1);
    wr(ISR, 2);
    while (count) {
        assert(rd(ISR) == 1);
        *out++ = rd(DATA);
        count--;
        wr(ISR, 1);
        if (count == 1)
            wr(CONTROL, 0);
    }
    assert(rd(ISR) == 4);
    wr(ISR, 4);
    return 0;
}
/* A writable slave for the test: a register file with a pointer, as a sensor chip has. */
static uint8_t file[256], file_at, file_pointed;
static unsigned file_writes;
static void file_start(void *opaque, int read) {
    (void)opaque;
    file_pointed = (uint8_t)read;
}
static int file_write(void *opaque, uint8_t v) {
    (void)opaque;
    file_writes++;
    if (file_pointed)
        file[file_at++] = v;
    else
        file_at = v;
    file_pointed = 1;
    return 1;
}
static uint8_t file_read(void *opaque) {
    (void)opaque;
    return file[file_at++];
}
int main(void) {
    static PtSpd spd[4];
    static PtI2cDevice dev[4];
    unsigned mb[4];
    uint8_t b[8];

    /* Modules for the machine's RAM. */
    static const struct { unsigned ram, mb[4], rest; } split[] = {
            {512, {512, 0, 0, 0}, 0},       {768, {512, 256, 0, 0}, 0},     {1024, {512, 512, 0, 0}, 0},
            {1536, {512, 512, 512, 0}, 0},  {2048, {512, 512, 512, 512}, 0}, {960, {512, 256, 128, 64}, 0},
            {1984, {512, 512, 512, 256}, 192}};
    for (unsigned k = 0; k < sizeof split / sizeof split[0]; k++) {
        assert(pt_spd_modules(split[k].ram, mb) == split[k].rest);
        assert(!memcmp(mb, split[k].mb, sizeof mb));
    }
    /* Each module's SPD says its own size and sums up. */
    for (unsigned size = 64; size <= 512; size *= 2) {
        assert(!pt_spd_sdram(&spd[0], size));
        const uint8_t *r = spd[0].rom;
        unsigned sum = 0;
        for (unsigned k = 0; k < 63; k++)
            sum += r[k];
        assert(r[63] == (sum & 255) && r[2] == 4 && r[0] == 128);
        /* rows + columns address bits, four banks in a part, eight 8-bit parts to a 64-bit module bank */
        assert(((1u << (r[3] + r[4])) / (1u << 20)) * r[17] * r[13] * (r[6] / r[13]) / 8 * r[5] == size);
        assert(r[31] * 4u * r[5] == size);
    }
    assert(pt_spd_sdram(&spd[0], 384) == EINVAL);

    /* UniNorth's cell (lane 3) with 768 MiB: modules in slots 0 and 1 of port 0. */
    pt_i2c_init(&cell, 3);
    assert(!pt_spd_modules(768, mb));
    for (unsigned k = 0; k < 4 && mb[k]; k++) {
        assert(!pt_spd_sdram(&spd[k], mb[k]));
        dev[k] = pt_spd_device(&spd[k], k);
        assert(!pt_i2c_attach(&cell, 0, &dev[k]));
    }
    assert(pt_i2c_attach(&cell, 2, &dev[0]) == EINVAL);
    assert(idle() && rd(STATUS) == 0x18);
    assert(!aht_registers());
    assert(idle() && rd(STATUS) == 0x18); /* the register test started nothing */
    /* the lanes: a byte elsewhere in the step is not the register; UniNorth's is also the low byte of a word */
    assert(pt_i2c_access(&cell, IER << 4, b, 1, 0) == ENOENT);
    wr(IER, 5);
    assert(!pt_i2c_access(&cell, IER << 4, b, 4, 0) && !b[0] && !b[1] && !b[2] && b[3] == 5);
    wr(IER, 0);

    /* Function 2: byte 2 (the memory type) of each module, addresses A0h..A7h on port 0, A0h and A1h on port 1. */
    unsigned found = 0;
    for (unsigned a = 0xa0; a <= 0xa7; a++) {
        int e = aht_read(0, (uint8_t)a, 2, b, 1);
        assert(e == (a < 0xa4 ? 0 : 7));
        if (!e) {
            assert(b[0] == 4);
            found++;
        }
        assert(idle());
    }
    assert(found == 4); /* two modules, each at its even and its odd address */
    assert(aht_read(1, 0xa0, 2, b, 1) == 7 && aht_read(1, 0xa1, 2, b, 1) == 7);
    /* Several bytes, both orders of setting AAK and clearing the interrupt. */
    assert(!aht_read(0, 0xa2, 3, b, 4) && !memcmp(b, spd[1].rom + 3, 4));
    memset(b, 0, sizeof b);
    assert(!linux_read(0xa0, 0, b, 6) && !memcmp(b, spd[0].rom, 6));
    assert(!linux_read(0xa0, 62, b, 1) && b[0] == 0x12);
    assert(linux_read(0xa6, 0, b, 1) == ENXIO);
    assert(idle());
    /* A module's EEPROM is write-protected: the word address is taken, a data byte is not, and nothing changed. */
    uint8_t before = spd[0].rom[2];
    b[0] = 0x55;
    assert(aht_write(0, 0xa0, 2, b, 1) == 0 && spd[0].rom[2] == before);
    assert(aht_write(0, 0xa6, 2, b, 1) == -1);
    assert(idle());
    /* A writable slave on port 1: each byte reaches it once, the stop follows the last one, and it reads back. */
    static const PtI2cDevice chip = {0x2e, NULL, file_start, file_write, file_read};
    static const uint8_t three[] = {0x11, 0x22, 0x33};
    assert(!pt_i2c_attach(&cell, 1, &chip));
    assert(aht_write(1, 0x5c, 0x40, three, 3) == 3 && file_writes == 4 && !memcmp(file + 0x40, three, 3) && idle());
    assert(!aht_read(1, 0x5c, 0x40, b, 3) && !memcmp(b, three, 3) && file_writes == 5);
    assert(aht_read(0, 0x5c, 0x40, b, 1) == 7); /* not on the other port */
    /* STOP in the control register takes the place of the next step: no byte moves after it. */
    wr(MODE, 0x0c);
    wr(ADDR, 0xa1);
    wr(SUBADDR, 0);
    wr(CONTROL, 2);
    assert((rd(STATUS) & 1) && rd(ISR) == 2);
    wr(CONTROL, rd(CONTROL) | 4);
    assert((rd(STATUS) & 1) && rd(ISR) == 2);
    wr(ISR, 2);
    assert(rd(ISR) == 4 && !(rd(STATUS) & 1) && !(rd(CONTROL) & 6));
    wr(ISR, 4);
    wr(CONTROL, 4); /* idle: no stop to report */
    assert(idle());

    /* KeyLargo's cell: lane 0, no slave in this model; the register test passes, an address is not acknowledged. */
    pt_i2c_init(&cell, 0);
    assert(!aht_registers());
    assert(pt_i2c_access(&cell, IER << 4, b, 4, 0) == ENOENT && pt_i2c_access(&cell, IER << 4 | 3, b, 1, 0) == ENOENT);
    assert(aht_read(0, 0xa0, 2, b, 1) == 7);
    puts("i2c: PASS");
    return 0;
}
