/* SPDX-License-Identifier: GPL-2.0-or-later
 * The firmware's SPD read (firmware/openbios/drivers/ptolemy-spd.h) against the engine's I2C cell and memory modules
 * (src/i2c.c): what the firmware publishes as "dimm-info" is what the modules' EEPROMs hold. */
#include "i2c.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static PtI2cCell cell;
static int bus = 1; /* 1: the cell; 0: an engine without it (zeros); -1: nothing at the address (ffh) */
static unsigned pauses;
static unsigned char bus_read(unsigned reg) {
    unsigned char b = 0;
    if (bus > 0)
        assert(!pt_i2c_access(&cell, reg << 4 | 3, &b, 1, 0));
    return bus < 0 ? 0xff : b;
}
static void bus_write(unsigned reg, unsigned char v) {
    if (bus > 0)
        assert(!pt_i2c_access(&cell, reg << 4 | 3, &v, 1, 1));
}
#define PTOLEMY_I2C_READ(reg) bus_read(reg)
#define PTOLEMY_I2C_WRITE(reg, v) bus_write(reg, (unsigned char)(v))
#define PTOLEMY_I2C_PAUSE() (pauses++)
#include "../firmware/openbios/drivers/ptolemy-spd.h"
int main(void) {
    static PtSpd spd[4];
    static PtI2cDevice dev[4];
    unsigned mb[4];
    unsigned char info[PTOLEMY_SPD_BYTES + 1];

    pt_i2c_init(&cell, 3);
    assert(!pt_spd_modules(768, mb)); /* 512 + 256: slots 0 and 1 */
    for (unsigned k = 0; k < 4 && mb[k]; k++) {
        assert(!pt_spd_sdram(&spd[k], mb[k]));
        dev[k] = pt_spd_device(&spd[k], k);
        assert(!pt_i2c_attach(&cell, 0, &dev[k]));
    }
    for (unsigned slot = 0; slot < PTOLEMY_SPD_SLOTS; slot++) {
        memset(info, 0xee, sizeof info);
        int found = ptolemy_spd_read(slot, info, PTOLEMY_SPD_BYTES);
        assert(found == (slot < 2));
        /* the whole record and nothing past it; an empty slot leaves the buffer alone */
        assert(info[PTOLEMY_SPD_BYTES] == 0xee);
        if (found)
            assert(!memcmp(info, spd[slot].rom, PTOLEMY_SPD_BYTES) && info[2] == 4 && info[73] == 'P');
        else
            assert(info[0] == 0xee);
        /* the cell is left idle: not busy, nothing pending, no AAK or STOP standing */
        assert(!(bus_read(2) & 1) && !bus_read(3) && !bus_read(1));
    }
    assert(ptolemy_spd_read(1, info, 1) && info[0] == spd[1].rom[0]); /* one byte: no ACK at all */
    assert(!pauses);                                                  /* the model answers at once */
    /* No cell: nothing is read as a module. */
    memset(info, 0xee, sizeof info);
    bus = 0;
    assert(!ptolemy_spd_read(0, info, PTOLEMY_SPD_BYTES) && info[0] == 0xee);
    bus = -1;
    assert(!ptolemy_spd_read(0, info, PTOLEMY_SPD_BYTES) && info[0] == 0xee);
    puts("of-spd: PASS");
    return 0;
}
