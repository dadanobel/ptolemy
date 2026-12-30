/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_SCREENS_H
#define PT_SCREENS_H
#include "hid.h"
#include "input.h"
/* The absolute pointer of a Mac OS X guest with several screens (PT_SCREENS). IOHIDSystem scales an absolute position to
 * the size of the screen the cursor is on (_scaleLocationToCurrentScreen) and does not hold it there: a value outside the
 * device's logical range lies beyond that screen's edge, and the cursor goes to the screen it finds there. So the tablet
 * has a small signed range and 16-bit values (PtHid.wide), which reach some four screen sizes to every side.
 *  - 10.4's own kernel counts from the corner of the screen the cursor is on, 10.4.11's and 10.5's from the main screen's
 *    corner (they leave that screen's origin out): `relative`.
 *  - 10.4.11 and 10.5 leave out the outer 15% of the range, 10.4 does not: `whole`.
 *  - Where the screens lie is the guest's affair (Displays preferences). The display driver tells which screen shows the
 *    cursor, and where (`cursor`): positions beyond the edges of the known screens are tried until each has shown it, once,
 *    and again when the cursor turns up elsewhere than it was sent.
 * CPU owner only. */
enum {
    PT_POINTER_SCREENS = 3, /* radeon.h, PT_SCREENS_MAX */
    PT_WIDE_MIN = -4096, /* the wide tablet's logical range (hid.c) */
    PT_WIDE_MAX = 4095
};
typedef struct {
    unsigned count; /* 0, 1: not in use */
    /* Screen n's mode in *w, *h (0: no such screen); returns 1 with the cursor image's top left corner in *x, *y while it
     * shows there. */
    int (*cursor)(void *, unsigned n, int *x, int *y, int *w, int *h);
    void *opaque;
    int relative, whole;
    unsigned at; /* the screen the cursor was seen on last */
    struct {
        int known, x, y, w, h; /* the corner in the guest's desktop, the mode it was found in */
    } screen[PT_POINTER_SCREENS];
    int learned; /* 0 not yet, 1 every screen that can be reached is known */
    unsigned step; /* learning: 0 the home position, then the probes */
    int home_w, home_h;
    int px, py, off_x, off_y; /* the position asked last (desktop), the cursor image's offset from it */
    int waiting; /* for the cursor to follow it */
    uint64_t since;
    PtInputEvent queue[16]; /* meanwhile: what to do then, one entry per button state */
    unsigned queued, misses[PT_POINTER_SCREENS], buttons;
    int judged;
    unsigned wanted;
} PtScreenPointer;
void pt_screens_init(PtScreenPointer *, unsigned count);
/* An absolute event: to the tablet, or kept until the cursor is on its screen. */
void pt_screens_take(PtScreenPointer *, PtHid *tablet, const PtInputEvent *, uint64_t now);
/* The next step. Returns when it is due, UINT64_MAX: nothing to do. */
uint64_t pt_screens_service(PtScreenPointer *, PtHid *tablet, uint64_t now);
void pt_screens_release(PtScreenPointer *); /* the window lost the pointer: buttons up, nothing kept */
#endif
