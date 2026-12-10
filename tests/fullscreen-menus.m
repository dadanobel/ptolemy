/* SPDX-License-Identifier: GPL-2.0-or-later */
#import "guest_window_macos.h"
#include <assert.h>
int main(void) {
    @autoreleasepool {
        PTGuestWindow *controller = [PTGuestWindow alloc];
        NSWindow *window = [NSWindow alloc];
        const NSUInteger dock = NSApplicationPresentationHideDock, menu = NSApplicationPresentationHideMenuBar;
        const NSUInteger ad = NSApplicationPresentationAutoHideDock, am = NSApplicationPresentationAutoHideMenuBar;
        const NSUInteger other = NSApplicationPresentationFullScreen | NSApplicationPresentationDisableCursorLocationAssistance;
        for (NSNumber *flags in @[ @0, @(ad), @(am), @(ad | am), @(dock | menu) ]) {
            NSUInteger value = [controller window:window willUseFullScreenPresentationOptions:(other | flags.unsignedIntegerValue)];
            assert(value == (other | dock | menu));
        }
    }
    return 0;
}
