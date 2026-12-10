/* SPDX-License-Identifier: GPL-2.0-or-later */
#define PT_TIGER_SLEEP 1
#include "../guest/agent/sleep_guard.h"
#include <assert.h>
#include <stdio.h>

static IOServiceInterestCallback notify;
static void *client;
static int calls, cancel, allow, cleanup, fail_register, fail_source, fail_close;
static CFRunLoopSourceRef source;
static const io_connect_t root = 12;
static const io_object_t notifier = 13;
static IONotificationPortRef port = (IONotificationPortRef)(uintptr_t)14;

io_connect_t IORegisterForSystemPower(void *context, IONotificationPortRef *out, IOServiceInterestCallback cb,
                                      io_object_t *object) {
    calls++;
    if (fail_register)
        return 0;
    assert(!cleanup);
    client = context;
    notify = cb;
    *out = port;
    *object = notifier;
    return root;
}
CFRunLoopSourceRef IONotificationPortGetRunLoopSource(IONotificationPortRef p) {
    assert(p == port);
    return fail_source ? NULL : source;
}
IOReturn IOCancelPowerChange(io_connect_t p, long token) {
    assert(p == root && token == 0x1234);
    cancel++;
    return 0;
}
IOReturn IOAllowPowerChange(io_connect_t p, long token) {
    assert(p == root && token == 0x5678);
    allow++;
    return 0;
}
IOReturn IODeregisterForSystemPower(io_object_t *object) {
    assert(*object == notifier && !cleanup);
    assert(!CFRunLoopContainsSource(CFRunLoopGetCurrent(), source, kCFRunLoopDefaultMode));
    cleanup = 1;
    return 0;
}
IOReturn IOServiceClose(io_connect_t p) {
    assert(p == root && cleanup == 1);
    cleanup = 2;
    return fail_close ? kIOReturnError : 0;
}
void IONotificationPortDestroy(IONotificationPortRef p) {
    assert(p == port && cleanup == 2);
    cleanup = 3;
}
int main(void) {
    PtSleepGuard guard = {0};
    guard.use_notifications = 1;
    CFRunLoopSourceContext ctx = {0};
    source = CFRunLoopSourceCreate(NULL, 0, &ctx);
    assert(source);
    fail_register = 1;
    assert(pt_sleep_guard_set(&guard, 1) && !guard.active && !cleanup);
    fail_register = 0;
    fail_source = 1;
    assert(pt_sleep_guard_set(&guard, 1) && !guard.active && cleanup == 3);
    fail_source = cleanup = 0;
    assert(!pt_sleep_guard_set(&guard, 1) && guard.active);
    assert(CFRunLoopContainsSource(CFRunLoopGetCurrent(), source, kCFRunLoopDefaultMode));
    assert(!pt_sleep_guard_set(&guard, 1) && calls == 3);
    notify(client, 0, kIOMessageCanSystemSleep, (void *)0x1234);
    notify(client, 0, kIOMessageSystemWillSleep, (void *)0x5678);
    notify(client, 0, kIOMessageSystemHasPoweredOn, NULL);
    notify(client, 0, 0, NULL);
    assert(cancel == 1 && allow == 1);
    assert(!pt_sleep_guard_set(&guard, 0) && !guard.active && cleanup == 3);
    assert(!pt_sleep_guard_set(&guard, 0));
    cleanup = 0;
    assert(!pt_sleep_guard_set(&guard, 1));
    fail_close = 1;
    assert(pt_sleep_guard_set(&guard, 0) && !guard.active && cleanup == 3);
    CFRelease(source);
    puts("PASS Tiger guest idle sleep: veto idle, acknowledge forced sleep, ignore wake, retry and clean up");
}
