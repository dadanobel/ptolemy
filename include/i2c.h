/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_I2C_H
#define PT_I2C_H
#include <stdint.h>
/* A slave on an I2C bus. start: the slave was addressed (read: the master will read). write: a byte from the master,
 * returns 1 to acknowledge it. read: the next byte for the master. */
typedef struct PtI2cDevice {
    uint8_t address; /* 7 bits */
    void *opaque;
    void (*start)(void *, int read);
    int (*write)(void *, uint8_t);
    uint8_t (*read)(void *);
} PtI2cDevice;
enum {
    PT_I2C_PORTS = 2,
    PT_I2C_SLOTS = 8
};
/* The I2C master cell of Apple's KeyLargo I/O controller and UniNorth bridge: eight byte registers 16 bytes apart -
 * mode, control, status, interrupt status, interrupt enable, address, subaddress, data. */
typedef struct {
    uint8_t reg[8];
    uint8_t lane;  /* the byte of each 16-byte step that holds the register: 0 in KeyLargo, 3 in UniNorth */
    uint8_t phase; /* idle; the address went out; reading; writing */
    uint8_t open;  /* the byte in the data register is on the wire: the control register still decides its ACK */
    uint8_t nak;   /* the master does not acknowledge the byte in the data register: it is the last one */
    const PtI2cDevice *target;
    const PtI2cDevice *device[PT_I2C_PORTS][PT_I2C_SLOTS];
} PtI2cCell;
/* Reset. lane: the byte of each 16-byte step that holds a register. */
void pt_i2c_init(PtI2cCell *, unsigned lane);
/* A slave on port 0 or 1, at most PT_I2C_SLOTS a port; EINVAL: a bad port or address, ENOSPC: the port is full. */
int pt_i2c_attach(PtI2cCell *, unsigned port, const PtI2cDevice *);
/* Register access by index 0-7 (mode, control, status, ISR, IER, address, subaddress, data). */
uint8_t pt_i2c_read(PtI2cCell *, unsigned reg);
void pt_i2c_write(PtI2cCell *, unsigned reg, uint8_t);
/* A bus access at an offset inside the cell: one byte in the cell's lane, or (UniNorth) the 32-bit big-endian word
 * whose low byte the register is. ENOENT for any other. */
int pt_i2c_access(PtI2cCell *, uint32_t at, uint8_t *bytes, unsigned n, int write);

/* Model: the serial presence detect EEPROM of a memory module (256 bytes, read-only: its write protect pin is tied
 * high on a module, so a data byte is not acknowledged). */
typedef struct {
    uint8_t rom[256], at, pointed;
} PtSpd;
/* Model, not a copy of any real module: the JEDEC SPD of an unbuffered PC133 SDRAM DIMM of 64, 128, 256 or 512 MiB,
 * named as Ptolemy's. EINVAL for another size. */
int pt_spd_sdram(PtSpd *, unsigned mb);
PtI2cDevice pt_spd_device(PtSpd *, unsigned slot); /* at 50h + slot */
/* Splits the machine's RAM into at most four such modules, largest first. Returns the MiB no module describes (0 for
 * 512, 768, 1024, 1536, 2048 and every size that is a sum of at most four of the module sizes). */
unsigned pt_spd_modules(unsigned ram_mb, unsigned mb[4]);
#endif
