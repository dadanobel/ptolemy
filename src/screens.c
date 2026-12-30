/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The absolute pointer over several guest screens (screens.h). */
#include "screens.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
enum {
    MS = 1000000,
    SETTLE = 36 * MS, /* a poll (8 ms at most), the guest's event thread and its cursor */
    SLOW = 150 * MS,
    INSIDE = 40, /* a probe's distance from the edge it looks beyond */
    HOT = 24 /* a cursor's hot spot lies this near its image's corner */
};
static int logging(void) {
    static int on = -1;
    if (on < 0)
        on = pt_env_flag("PT_SCREENS_LOG");
    return on;
}
void pt_screens_init(PtScreenPointer *p, unsigned count) {
    memset(p, 0, sizeof *p);
    p->count = count > PT_POINTER_SCREENS ? PT_POINTER_SCREENS : count;
}
static int sees(const PtScreenPointer *p, unsigned n, int *x, int *y, int *w, int *h) {
    *w = *h = 0;
    return p->cursor && n < p->count && p->cursor(p->opaque, n, x, y, w, h);
}
/* The screen that shows the cursor, -1 while none does (typing, a game, no window server yet): `at` stays. */
static int look(PtScreenPointer *p, int *x, int *y) {
    int w, h;
    if (sees(p, p->at, x, y, &w, &h))
        return (int)p->at;
    for (unsigned n = 0; n < p->count; n++)
        if (sees(p, n, x, y, &w, &h))
            return (int)(p->at = n);
    return -1;
}
/* Sends the cursor to a position of the guest's desktop, by the size (and corner) of the screen it is on. */
static int32_t raw(const PtScreenPointer *p, int v, int corner, int size) {
    double f = (v + 0.5 - (p->relative ? corner : 0)) / (size > 0 ? size : 1024);
    double lo = PT_WIDE_MIN, range = PT_WIDE_MAX - PT_WIDE_MIN;
    if (!p->whole) {
        lo += range * 0.075;
        range *= 0.85;
    }
    double r = floor(lo + f * range + 0.5);
    return r < -32000 ? -32000 : r > 29000 ? 29000 : (int32_t)r; /* 10.5 shifts (value - lo) by 16: below 32768 */
}
static void send(PtScreenPointer *p, PtHid *tablet, int x, int y, unsigned buttons, uint64_t now) {
    int cx, cy, w, h;
    (void)sees(p, p->at, &cx, &cy, &w, &h);
    pt_hid_pointer(tablet, (uint8_t)buttons, raw(p, x, p->screen[p->at].x, w), raw(p, y, p->screen[p->at].y, h), 0);
    p->px = x;
    p->py = y;
    p->buttons = buttons;
    p->since = now;
    p->judged = 0;
}
static void forget(PtScreenPointer *p) {
    for (unsigned n = 0; n < p->count; n++)
        p->screen[n].known = p->screen[n].x = p->screen[n].y = 0;
    p->learned = 0;
    p->step = 0;
    memset(p->misses, 0, sizeof p->misses);
    p->waiting = 0;
}
/* The next probe: beyond each edge of each known screen, at three places along it, where no known screen lies. 0: none. */
static int probe(PtScreenPointer *p, int *x, int *y, unsigned *beside, unsigned *side) {
    static const unsigned part[] = {4, 1, 7}; /* eighths */
    while (p->step <= p->count * 12) {
        unsigned i = p->step++ - 1, k = i / 12, d = i % 12 / 3, a = part[i % 3];
        if (k >= p->count)
            return 0;
        if (!p->screen[k].known)
            continue;
        int w = p->screen[k].w, h = p->screen[k].h, sx = p->screen[k].x, sy = p->screen[k].y;
        *x = d == 0 ? sx + w + INSIDE : d == 1 ? sx - INSIDE : sx + w * (int)a / 8;
        *y = d == 2 ? sy + h + INSIDE : d == 3 ? sy - INSIDE : sy + h * (int)a / 8;
        *beside = k;
        *side = d;
        int taken = 0;
        for (unsigned n = 0; n < p->count; n++)
            taken |= p->screen[n].known && *x >= p->screen[n].x && *x < p->screen[n].x + p->screen[n].w &&
                     *y >= p->screen[n].y && *y < p->screen[n].y + p->screen[n].h;
        if (!taken)
            return 1;
    }
    return 0;
}
static int snap(int v, int to) {
    return abs(v - to) <= HOT ? to : v;
}
/* The cursor followed to screen n (x, y: its image there): where that screen lies. */
static void found(PtScreenPointer *p, unsigned n, int x, int y, unsigned beside, unsigned side) {
    int w, h, cx, cy;
    (void)sees(p, n, &cx, &cy, &w, &h);
    int sx = p->px - (x + p->off_x), sy = p->py - (y + p->off_y);
    int kx = p->screen[beside].x, ky = p->screen[beside].y, kw = p->screen[beside].w, kh = p->screen[beside].h;
    /* Mac OS X joins screens edge to edge; tops, bottoms, left and right sides are mostly in line */
    sx = side == 0 ? kx + kw : side == 1 ? kx - w : snap(snap(sx, kx + kw - w), kx);
    sy = side == 2 ? ky + kh : side == 3 ? ky - h : snap(snap(sy, ky + kh - h), ky);
    p->screen[n].x = sx;
    p->screen[n].y = sy;
    p->screen[n].w = w;
    p->screen[n].h = h;
    p->screen[n].known = 1;
    p->step = 1; /* its own edges, and those tried with this one in the way */
    if (logging())
        fprintf(stderr, "screens: screen %u (%dx%d) at %d,%d\n", n + 1, w, h, sx, sy);
}
/* One step of learning; 1 while it goes on. */
static int learn(PtScreenPointer *p, PtHid *tablet, uint64_t now) {
    int x = 0, y = 0, w, h, cx, cy, n = look(p, &x, &y);
    if (p->waiting && now - p->since < SETTLE)
        return 1;
    if (n < 0) { /* the cursor is hidden: a movement shows it, else there is nothing to learn from now */
        if (p->waiting && now - p->since < SLOW)
            return 1;
        if (p->waiting)
            p->step = 0;
    }
    if (!p->step || (p->step == 1 && !p->waiting)) { /* home: a place near the main screen's corner */
        (void)sees(p, p->at, &cx, &cy, &w, &h);
        p->whole = p->relative = 0; /* settled as the cursor comes to rest */
        p->waiting = 1;
        p->step = 1;
        p->home_w = w; /* what the guest scales by: the screen the cursor is on now */
        p->home_h = h;
        send(p, tablet, 200, 150, p->buttons, now);
        return 1;
    }
    if (n < 0) {
        p->waiting = 0;
        p->step = 0;
        return 0;
    }
    if (p->step == 1 && p->waiting == 1) {
        (void)sees(p, (unsigned)n, &cx, &cy, &w, &h);
        /* the device's whole range on the screen puts it further from the corner: 7.5% of the screen and 0.85 of the way */
        double fx = 200.5 * 0.85 + 0.075 * p->home_w, fy = 150.5 * 0.85 + 0.075 * p->home_h;
        int part = abs(x - 200) <= HOT && abs(y - 150) <= HOT, all = fabs(x - fx) <= HOT && fabs(y - fy) <= HOT;
        if (!part && !all) { /* not there yet, or not a desktop as we know it */
            if (now - p->since < SLOW)
                return 1;
            p->waiting = 0;
            p->step = 0;
            return 0;
        }
        p->whole = all && !part;
        p->off_x = (p->whole ? (int)fx : 200) - x;
        p->off_y = (p->whole ? (int)fy : 150) - y;
        p->screen[n].known = 1;
        p->screen[n].x = p->screen[n].y = 0;
        p->screen[n].w = w;
        p->screen[n].h = h;
        if (logging())
            fprintf(stderr, "screens: the main screen is %d (%dx%d), the tablet covers %s\n", n + 1, w, h,
                    p->whole ? "its whole range" : "all but the outer 15%");
    } else if (p->waiting == 2) {
        unsigned i = p->step - 2;
        if (!p->screen[n].known) {
            found(p, (unsigned)n, x, y, i / 12, i % 12 / 3);
            /* Is the next position counted from this screen's corner or the main one's? Ask for one near the corner: the
             * cursor stays here or goes home. */
            p->waiting = 3;
            p->relative = 1;
            send(p, tablet, p->screen[n].x + 200, p->screen[n].y + 150, p->buttons, now);
            return 1;
        }
    } else if (p->waiting == 3) {
        p->relative = abs(p->screen[n].x + x + p->off_x - p->px) <= HOT &&
                      abs(p->screen[n].y + y + p->off_y - p->py) <= HOT;
        if (logging())
            fprintf(stderr, "screens: positions count from %s corner\n", p->relative ? "the current screen's" : "the main screen's");
    }
    unsigned known = 0, beside, side;
    for (unsigned k = 0; k < p->count; k++)
        known += p->screen[k].known != 0;
    if (known < p->count && p->screen[p->at].known) {
        if (probe(p, &x, &y, &beside, &side)) {
            p->waiting = 2;
            send(p, tablet, x, y, p->buttons, now);
            return 1;
        }
        if (logging())
            fprintf(stderr, "screens: %u of %u can be reached\n", known, p->count);
    }
    p->learned = 1;
    p->waiting = 0;
    return 0;
}
/* An event with the cursor's way there known: 1 done, 0 the cursor is on its way to another screen first. */
static int place(PtScreenPointer *p, PtHid *tablet, const PtInputEvent *e, uint64_t now) {
    unsigned n = p->screen[e->screen].known ? e->screen : p->at;
    int w = p->screen[n].w, h = p->screen[n].h;
    int x = (int)((int64_t)e->x * w / 32768), y = (int)((int64_t)e->y * h / 32768);
    x = x < 0 ? 0 : x > w - 1 ? w - 1 : x;
    y = y < 0 ? 0 : y > h - 1 ? h - 1 : y;
    int over = n != p->at;
    send(p, tablet, p->screen[n].x + x, p->screen[n].y + y, over ? p->buttons : e->buttons, now);
    p->wanted = n;
    return !over;
}
static void drain(PtScreenPointer *p, PtHid *tablet, uint64_t now) {
    while (p->queued && place(p, tablet, &p->queue[0], now)) {
        p->queued--;
        memmove(p->queue, p->queue + 1, p->queued * sizeof *p->queue);
    }
    p->waiting = p->queued != 0;
}
void pt_screens_take(PtScreenPointer *p, PtHid *tablet, const PtInputEvent *e, uint64_t now) {
    PtInputEvent v = *e;
    if (v.screen >= p->count)
        v.screen = 0;
    if (p->queued && (p->queue[p->queued - 1].buttons == v.buttons || p->queued == 16))
        p->queue[p->queued - 1] = v;
    else
        p->queue[p->queued++] = v;
    pt_screens_service(p, tablet, now);
}
uint64_t pt_screens_service(PtScreenPointer *p, PtHid *tablet, uint64_t now) {
    int x, y, w, h, cx, cy;
    for (unsigned n = 0; n < p->count && p->learned; n++) { /* another mode: the guest's desktop is laid out anew */
        (void)sees(p, n, &cx, &cy, &w, &h);
        if (p->screen[n].known && w && (p->screen[n].w != w || p->screen[n].h != h))
            forget(p);
    }
    if (!p->learned && (p->queued || p->waiting)) {
        if (learn(p, tablet, now))
            return p->since + SETTLE > now ? p->since + SETTLE : now + 8 * MS;
        if (!p->learned) { /* no cursor to go by (before the login window, a full-screen game): the main screen */
            if (p->queued) {
                const PtInputEvent *v = &p->queue[p->queued - 1];
                (void)sees(p, p->at, &cx, &cy, &w, &h);
                send(p, tablet, (int)((int64_t)v->x * w / 32768), (int)((int64_t)v->y * h / 32768), v->buttons, now);
            }
            p->queued = 0;
            return UINT64_MAX;
        }
        drain(p, tablet, now);
    }
    int n = look(p, &x, &y);
    if (p->queued) {
        if (!p->waiting || p->at == p->wanted) {
            drain(p, tablet, now);
        } else if (now - p->since >= SLOW) { /* it did not come: the arrangement is another one */
            if (n >= 0)
                forget(p);
            else /* hidden: it is where it was sent */
                p->at = p->wanted, drain(p, tablet, now);
        }
        return now + 4 * MS;
    }
    if (p->judged || !p->learned || !p->since)
        return UINT64_MAX;
    if (now - p->since < 100 * MS)
        return p->since + 100 * MS;
    p->judged = 1; /* the cursor rests: is it where it was sent? Twice elsewhere on one screen: learn again with the next event */
    if (n >= 0 && !p->buttons && !tablet->count) {
        int gx = p->screen[n].x + x, gy = p->screen[n].y + y;
        int hit = p->screen[n].known && abs(gx - p->px) <= 2 * HOT && abs(gy - p->py) <= 2 * HOT;
        p->misses[p->wanted] = hit ? 0 : p->misses[p->wanted] + 1;
        if (p->misses[p->wanted] >= 2) {
            if (logging())
                fprintf(stderr, "screens: the cursor is at %d,%d, sent to %d,%d: learning again\n", gx, gy, p->px, p->py);
            forget(p);
        }
    }
    return UINT64_MAX;
}
void pt_screens_release(PtScreenPointer *p) {
    p->queued = p->buttons = 0;
    if (p->learned)
        p->waiting = 0;
}
