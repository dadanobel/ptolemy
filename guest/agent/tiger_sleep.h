/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PT_TIGER_SLEEP_H
#define PT_TIGER_SLEEP_H
/* Tiger's "Prevent Sleep When Idle" for Ptolemy Agent: Tiger has no IOPMAssertionCreate (10.5), so the agent takes the
 * system power messages and cancels idle sleep (kIOMessageCanSystemSleep) while the guard is on; a sleep the system
 * does not ask about (kIOMessageSystemWillSleep: the user's, or a forced one) still goes ahead. */
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>

typedef struct {
    io_connect_t root;
    io_object_t notifier;
    IONotificationPortRef port;
    CFRunLoopSourceRef source;
} PtTigerSleep;

static void pt_tiger_sleep_message(void *context, io_service_t service, natural_t message, void *token) {
    PtTigerSleep *g = context;
    (void)service;
    if (message == kIOMessageCanSystemSleep)
        IOCancelPowerChange(g->root, (long)token);
    else if (message == kIOMessageSystemWillSleep)
        IOAllowPowerChange(g->root, (long)token);
}

/* Installation, toggles and teardown run on the agent's main thread. */
static IOReturn pt_tiger_sleep_set(PtTigerSleep *g, int enable) {
    IOReturn error = kIOReturnSuccess;
    if (enable) {
        g->root = IORegisterForSystemPower(g, &g->port, pt_tiger_sleep_message, &g->notifier);
        if (!g->root)
            return kIOReturnNotReady;
        g->source = IONotificationPortGetRunLoopSource(g->port);
        if (g->source) {
            CFRunLoopAddSource(CFRunLoopGetCurrent(), g->source, kCFRunLoopCommonModes);
            return kIOReturnSuccess;
        }
        error = kIOReturnNoResources;
    } else {
        CFRunLoopRemoveSource(CFRunLoopGetCurrent(), g->source, kCFRunLoopCommonModes);
    }
    IOReturn unregister_error = IODeregisterForSystemPower(&g->notifier);
    IOReturn close_error = IOServiceClose(g->root);
    IONotificationPortDestroy(g->port);
    *g = (PtTigerSleep){0};
    return error ? error : unregister_error ? unregister_error : close_error;
}
#endif
