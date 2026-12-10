/* SPDX-License-Identifier: GPL-2.0-or-later
 * The Open Firmware "mouse" of Ptolemy: get-event ( ms -- dx dy buttons true | false ), as Apple's diagnostics
 * shell calls it (one argument, four results; it adds dx and dy to a cursor of its own, clamps that to the screen,
 * takes bit 0 of buttons as the button, and multiplies a delta beyond one pixel).
 *
 * The machine's pointer is absolute (0..32767 on each axis over the screen). So the events steer the caller's
 * cursor to the pointer's pixel: the first one is a move far up and left, which leaves any clamped cursor at 0,0;
 * after it single steps, which no acceleration changes. The button follows once the cursor has arrived, so that a
 * click lands where the pointer is. */
#ifndef PTOLEMY_POINTER_H
#define PTOLEMY_POINTER_H

typedef struct {
	int homed, x, y, buttons; /* the caller's cursor as these events left it */
} PtolemyPointer;

/* The pointer stands at ax, ay with these buttons on a screen of width x height pixels. 1: an event in *dx, *dy,
 * *buttons; 0: nothing to tell. */
static inline int
ptolemy_pointer_event(PtolemyPointer *p, int ax, int ay, int buttons, int width, int height, int *dx, int *dy,
		      int *out)
{
	int tx, ty, sx, sy;

	if (width <= 0 || height <= 0)
		return 0;
	if (!p->homed) {
		p->homed = 1;
		p->x = p->y = p->buttons = 0;
		*dx = *dy = -32768;
		*out = 0;
		return 1;
	}
	tx = (ax < 0 ? 0 : ax > 32767 ? 32767 : ax) * width >> 15;
	ty = (ay < 0 ? 0 : ay > 32767 ? 32767 : ay) * height >> 15;
	sx = (tx > p->x) - (tx < p->x);
	sy = (ty > p->y) - (ty < p->y);
	if (!sx && !sy) {
		if ((buttons & 1) == p->buttons)
			return 0;
		p->buttons = buttons & 1;
	}
	p->x += sx;
	p->y += sy;
	*dx = sx;
	*dy = sy;
	*out = p->buttons;
	return 1;
}
#endif
