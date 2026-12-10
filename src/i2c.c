// SPDX-License-Identifier: GPL-2.0-or-later
#include "i2c.h"
#include <errno.h>
#include <string.h>
/* Model of the I2C master cell in KeyLargo (mac-io + 18000h) and UniNorth (f8001000h), written from what its users do
 * with it: Apple Hardware Test's TCMC99I2C (the register test and the SPD read, disassembled) and the order of the
 * Linux driver for the same cell (arch/powerpc/platforms/powermac/low_i2c.c, read for its behaviour, no code taken).
 *
 * The cell sends the address (and, in the modes with a subaddress, the subaddress, then for a read the address again)
 * when XADDR is written to the control register, and reports it in the interrupt status register; each later step
 * starts when the software clears the bit of the previous one:
 *   ADDR cleared - the first data byte moves (read: slave to data register; write: data register to slave);
 *   DATA cleared - the next byte moves, or, after a byte that was not acknowledged, the cell sends the stop;
 *   with STOP in the control register the cell sends the stop in place of the next step;
 *   the stop is reported as STOP.
 * The status register has the slave's (or, for the address, the bus's) last ACK.
 *
 * Not modeled: bit timing - a step completes at the write that starts it. The one place where the real delay shows
 * is the ACK of a byte being read, which the cell sends some 90 us after the step began, with AAK as it is then:
 * one driver sets AAK before it clears the interrupt, the other right after. So a write of the control register
 * still decides the ACK of the byte in the data register until the software has looked at the cell again (status,
 * interrupt status or data register). Also not modeled: the "dumb" mode (it runs as the standard one), the bus speed,
 * the interrupt line (no node gives a system's driver this cell yet; the registers behave, nothing is raised). */
enum { MODE, CONTROL, STATUS, ISR, IER, ADDR, SUBADDR, DATA };
enum { AAK = 1, XADDR = 2, STOP = 4, START = 8 };          /* control */
enum { BUSY = 1, LAST_AAK = 2, SDA = 8, SCL = 16 };        /* status */
enum { IRQ_DATA = 1, IRQ_ADDR = 2, IRQ_STOP = 4 };         /* interrupt status and enable */
enum { IDLE, ADDRESSED, READING, WRITING };
void pt_i2c_init(PtI2cCell *c, unsigned lane) {
    memset(c, 0, sizeof *c);
    c->lane = (uint8_t)lane;
}
int pt_i2c_attach(PtI2cCell *c, unsigned port, const PtI2cDevice *d) {
    if (port >= PT_I2C_PORTS || !d || d->address > 127)
        return EINVAL;
    for (unsigned k = 0; k < PT_I2C_SLOTS; k++)
        if (!c->device[port][k]) {
            c->device[port][k] = d;
            return 0;
        }
    return ENOSPC;
}
/* A stop condition: the bus is idle again, and the stop interrupt is raised. */
static void i2c_stop(PtI2cCell *c) {
    c->phase = IDLE;
    c->target = NULL;
    c->open = 0;
    c->reg[STATUS] &= (uint8_t)~BUSY;
    c->reg[CONTROL] &= (uint8_t)~(XADDR | STOP);
    c->reg[ISR] |= IRQ_STOP;
}
static void i2c_ack(PtI2cCell *c, int ack) {
    c->reg[STATUS] = (uint8_t)((c->reg[STATUS] & ~LAST_AAK) | (ack ? LAST_AAK : 0));
}
/* The address (and, in combined mode, the subaddress as a written byte) goes out on the mode's port: the slave that
 * answers to it becomes the target, its ACK is the address phase's, and the address interrupt is raised. */
static void i2c_address(PtI2cCell *c) {
    unsigned port = c->reg[MODE] >> 4, read = c->reg[ADDR] & 1;
    const PtI2cDevice *d = NULL;
    for (unsigned k = 0; port < PT_I2C_PORTS && k < PT_I2C_SLOTS && !d; k++)
        if (c->device[port][k] && c->device[port][k]->address == c->reg[ADDR] >> 1)
            d = c->device[port][k];
    int ack = d != NULL;
    if (d && (c->reg[MODE] & 8)) { /* standard with subaddress, combined: the subaddress goes out as a written byte */
        d->start(d->opaque, 0);
        ack = d->write(d->opaque, c->reg[SUBADDR]);
        if (ack && read)
            d->start(d->opaque, 1);
    } else if (d)
        d->start(d->opaque, (int)read);
    c->target = ack ? d : NULL;
    c->phase = ADDRESSED;
    c->open = 0;
    c->reg[CONTROL] &= (uint8_t)~XADDR;
    c->reg[STATUS] |= BUSY;
    i2c_ack(c, ack);
    c->reg[ISR] |= IRQ_ADDR;
}
/* One data byte: read from the target into the data register (its ACK still open) or written to it; the data interrupt
 * is raised. */
static void i2c_move(PtI2cCell *c) {
    if (c->phase == READING) {
        c->reg[DATA] = c->target->read(c->target->opaque);
        c->open = 1;
        c->nak = !(c->reg[CONTROL] & AAK);
    } else
        i2c_ack(c, c->target->write(c->target->opaque, c->reg[DATA]));
    c->reg[ISR] |= IRQ_DATA;
}
uint8_t pt_i2c_read(PtI2cCell *c, unsigned reg) {
    reg &= 7;
    if (reg == STATUS || reg == ISR || reg == DATA)
        c->open = 0;
    /* An idle bus: both lines pulled high. */
    return reg == STATUS && c->phase == IDLE ? c->reg[STATUS] | SDA | SCL : c->reg[reg];
}
void pt_i2c_write(PtI2cCell *c, unsigned reg, uint8_t v) {
    reg &= 7;
    if (reg == STATUS)
        return;
    if (reg == ISR) { /* a written 1 clears the bit */
        unsigned cleared = c->reg[ISR] & v;
        c->reg[ISR] &= (uint8_t)~v;
        if (!(cleared & (IRQ_ADDR | IRQ_DATA)) || c->phase == IDLE)
            return;
        if (c->reg[CONTROL] & STOP)
            i2c_stop(c);
        else if ((cleared & IRQ_ADDR) && c->phase == ADDRESSED) {
            if (!c->target)
                i2c_stop(c);
            else {
                c->phase = c->reg[ADDR] & 1 ? READING : WRITING;
                i2c_move(c);
            }
        } else if ((cleared & IRQ_DATA) && c->phase == READING) {
            c->open = 0;
            if (c->nak)
                i2c_stop(c);
            else
                i2c_move(c);
        } else if ((cleared & IRQ_DATA) && c->phase == WRITING) {
            if (c->reg[STATUS] & LAST_AAK)
                i2c_move(c);
            else
                i2c_stop(c);
        }
        return;
    }
    c->reg[reg] = reg == CONTROL || reg == IER ? v & 15 : v;
    if (reg != CONTROL)
        return;
    c->reg[CONTROL] &= (uint8_t)~START;
    if (c->open)
        c->nak = !(v & AAK);
    if (v & XADDR)
        i2c_address(c);
    if (c->phase == IDLE) /* else STOP stays set: the stop goes out in place of the next step */
        c->reg[CONTROL] &= (uint8_t)~STOP;
}
int pt_i2c_access(PtI2cCell *c, uint32_t at, uint8_t *p, unsigned n, int write) {
    unsigned byte = n == 4 && c->lane == 3 && !(at & 15) ? 3 : 0;
    if (!p || (!byte && (n != 1 || (at & 15) != c->lane)))
        return ENOENT;
    if (write)
        pt_i2c_write(c, at >> 4, p[byte]);
    else {
        memset(p, 0, n);
        p[byte] = pt_i2c_read(c, at >> 4);
    }
    return 0;
}

static void spd_start(void *opaque, int read) {
    PtSpd *s = opaque;
    s->pointed = (uint8_t)read; /* after a write address the first byte is the word address */
}
/* The word address of the next read; the EEPROM is write-protected, so a data byte gets no ACK. */
static int spd_write(void *opaque, uint8_t v) {
    PtSpd *s = opaque;
    if (s->pointed)
        return 0; /* write-protected */
    s->at = v;
    s->pointed = 1;
    return 1;
}
static uint8_t spd_read(void *opaque) {
    PtSpd *s = opaque;
    return s->rom[s->at++];
}
PtI2cDevice pt_spd_device(PtSpd *s, unsigned slot) {
    return (PtI2cDevice){(uint8_t)(0x50 + slot), s, spd_start, spd_write, spd_read};
}
int pt_spd_sdram(PtSpd *s, unsigned mb) {
    /* Eight x8 SDRAMs with four internal banks to a module bank: 64 Mbit (12 rows, 9 columns), 128 Mbit (12, 10) or
     * 256 Mbit (13, 10) parts; 64 MiB is one such bank, the larger modules two. */
    if (mb != 64 && mb != 128 && mb != 256 && mb != 512)
        return EINVAL;
    unsigned banks = mb == 64 ? 1 : 2, bank_mb = mb / banks;
    memset(s, 0, sizeof *s);
    uint8_t *r = s->rom;
    static const uint8_t timing[] = {0x75, 0x54, 0, 0x80, 8, 0, 1, 0x8f, 4, 6, 1, 1, 0, 0x0e, 0xa0, 0x60, 0, 0, 0x14, 0x0f,
                                     0x14, 0x2d}; /* bytes 9..30: 7.5 ns at CL3 (PC133), 10 ns at CL2, self refresh */
    r[0] = 128;                                   /* bytes written */
    r[1] = 8;                                     /* 2^8 bytes in the EEPROM */
    r[2] = 4;                                     /* SDRAM */
    r[3] = bank_mb == 256 ? 13 : 12;
    r[4] = bank_mb == 64 ? 9 : 10;
    r[5] = (uint8_t)banks;
    r[6] = 64;                                    /* data width */
    r[8] = 1;                                     /* LVTTL */
    memcpy(r + 9, timing, sizeof timing);
    r[31] = (uint8_t)(bank_mb / 4);               /* bank density in units of 4 MiB */
    r[32] = r[34] = 0x15;                         /* setup 1.5 ns */
    r[33] = r[35] = 0x08;                         /* hold 0.8 ns */
    r[62] = 0x12;                                 /* SPD revision 1.2 */
    for (unsigned k = 0; k < 63; k++)
        r[63] = (uint8_t)(r[63] + r[k]);
    /* No JEDEC manufacturer code (bytes 64..71 zero): the module is nobody's product. */
    memset(r + 73, ' ', 18);
    memcpy(r + 73, "PTOLEMY SDR ", 12);
    r[85] = (uint8_t)('0' + mb / 100);
    r[86] = (uint8_t)('0' + mb / 10 % 10);
    r[87] = (uint8_t)('0' + mb % 10);
    r[126] = 0x85; /* 133 MHz */
    return 0;
}
unsigned pt_spd_modules(unsigned ram_mb, unsigned mb[4]) {
    unsigned size = 512;
    for (unsigned k = 0; k < 4; k++) {
        while (size > ram_mb && size > 64)
            size /= 2;
        mb[k] = size <= ram_mb ? size : 0;
        ram_mb -= mb[k];
    }
    return ram_mb;
}
