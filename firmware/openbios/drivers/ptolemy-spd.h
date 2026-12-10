/* Ptolemy fork: reads the start of a memory module's SPD EEPROM (50h + slot on port 0) through UniNorth's I2C cell,
 * polling. Apple's firmware publishes those bytes as /memory's "dimm-info", 128 for each slot.
 * Shared with tests/of-spd.c, which runs it against the engine's model of the cell (src/i2c.c). */
#ifndef PTOLEMY_SPD_H
#define PTOLEMY_SPD_H

#ifndef PTOLEMY_I2C_READ /* the firmware: the cell's byte registers, 16 bytes apart, in byte 3 of each step */
#define PTOLEMY_I2C_READ(reg) in_8((volatile unsigned char *)(0xf8001003ul + ((reg) << 4)))
#define PTOLEMY_I2C_WRITE(reg, v) out_8((volatile unsigned char *)(0xf8001003ul + ((reg) << 4)), (v))
#define PTOLEMY_I2C_PAUSE() udelay(100)
#endif

enum { PTOLEMY_SPD_SLOTS = 4, PTOLEMY_SPD_BYTES = 128 };

/* Waits (at most 100 ms) for an interrupt status bit. */
static int ptolemy_i2c_wait(unsigned bit)
{
	unsigned n;

	for (n = 0; n < 1000; n++) {
		if (PTOLEMY_I2C_READ(3) & bit)
			return 1;
		PTOLEMY_I2C_PAUSE();
	}
	return 0;
}

/* 1: the EEPROM answered and out has its first n bytes; 0: no module in the slot, or no cell at the address. */
static int ptolemy_spd_read(unsigned slot, unsigned char *out, unsigned n)
{
	unsigned i;

	/* Is the cell there? Its interrupt enable register keeps four bits (an open bus reads ffh, a machine without
	 * the cell 0). */
	PTOLEMY_I2C_WRITE(4, 0x0a);
	if ((PTOLEMY_I2C_READ(4) & 0x0f) != 0x0a)
		return 0;
	PTOLEMY_I2C_WRITE(4, 0);
	if (PTOLEMY_I2C_READ(4) & 0x0f)
		return 0;

	PTOLEMY_I2C_WRITE(3, PTOLEMY_I2C_READ(3));        /* nothing pending */
	PTOLEMY_I2C_WRITE(0, 0x0c);                       /* port 0, combined: subaddress, then the read */
	PTOLEMY_I2C_WRITE(5, (0x50 + slot) << 1 | 1);
	PTOLEMY_I2C_WRITE(6, 0);
	PTOLEMY_I2C_WRITE(1, 2);                          /* send the address */
	if (!ptolemy_i2c_wait(2))
		return 0;
	if (!(PTOLEMY_I2C_READ(2) & 2)) {                 /* no ACK: the cell stops when the interrupt is cleared */
		PTOLEMY_I2C_WRITE(3, 2);
		ptolemy_i2c_wait(4);
		PTOLEMY_I2C_WRITE(3, 4);
		return 0;
	}
	for (i = 0; i < n; i++) {
		PTOLEMY_I2C_WRITE(1, i + 1 < n ? 1 : 0);  /* acknowledge every byte but the last */
		PTOLEMY_I2C_WRITE(3, i ? 1 : 2);          /* the next byte moves */
		if (!ptolemy_i2c_wait(1))
			break;
		out[i] = PTOLEMY_I2C_READ(7);
	}
	if (i < n)
		PTOLEMY_I2C_WRITE(1, 4);                  /* gave up: stop in place of the next byte */
	PTOLEMY_I2C_WRITE(3, 1);
	ptolemy_i2c_wait(4);
	PTOLEMY_I2C_WRITE(3, 4);
	return i == n;
}

#endif
