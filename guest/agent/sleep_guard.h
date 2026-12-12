/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_SLEEP_GUARD_H
#define PT_SLEEP_GUARD_H
#include <CoreFoundation/CoreFoundation.h>
#include <stdint.h>
#ifdef PT_TIGER_SLEEP
#include "tiger_sleep.h"
#endif
typedef struct {
    int (*create)(CFStringRef, uint32_t, uint32_t *);
    int (*release)(uint32_t);
    uint32_t id;
    int active;
#ifdef PT_TIGER_SLEEP
    int use_notifications;
    PtTigerSleep tiger;
#endif
} PtSleepGuard;
/* Runtime assertion, not a persistent Energy Saver preference or a host assertion. */
static int pt_sleep_guard_set(PtSleepGuard *g, int enabled) {
    if (!!enabled == g->active)
        return 0;
#ifdef PT_TIGER_SLEEP
    if (g->use_notifications) {
        int e = pt_tiger_sleep_set(&g->tiger, enabled);
        g->active = g->tiger.root != 0;
        return e;
    }
#endif
    if (enabled) {
        if (!g->create || !g->release)
            return -1;
        uint32_t id = 0;
        int e = g->create(CFSTR("NoIdleSleepAssertion"), 255, &id);
        if (e)
            return e;
        g->id = id;
        g->active = 1;
    } else {
        int e = g->release(g->id);
        if (e)
            return e;
        g->active = 0;
    }
    return 0;
}
#endif
