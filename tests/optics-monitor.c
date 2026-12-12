/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A second card that switches the monitor to itself (Voodoo Graphics) shows its picture through the Radeon's frame
 * slots: pt_radeon_monitor publishes it, the Radeon's own scanout stays away meanwhile and comes back on NULL. */
#include "frontend.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void) {
    static uint8_t ram[4096];
    static uint32_t picture[320 * 200];
    PtRadeon *d;
    PtRadeonConfig c = {.ram = {ram, sizeof ram, NULL}, .width = 640, .height = 480};
    PtRadeonFrame f;
    assert(!pt_radeon_create(&d, &c));
    assert(pt_radeon_frame_acquire(d, &f) && f.width == 640 && f.height == 480);
    pt_radeon_frame_release(d, &f);
    for (unsigned turn = 0; turn < 3; turn++) { /* each call is one frame, with whatever the slots hold */
        for (unsigned i = 0; i < 320 * 200; i++)
            picture[i] = 0x00102030u + i + turn;
        pt_radeon_monitor(d, picture, 320, 200);
        (void)pt_radeon_service(d, 1000000000); /* the Radeon's display period does not take the monitor back */
        assert(pt_radeon_frame_acquire(d, &f) && f.width == 320 && f.height == 200 && f.bpp == 32 && f.line == 1280);
        assert(!f.big_endian && f.pixels && !f.metal_texture && !memcmp(f.pixels, picture, sizeof picture));
        pt_radeon_frame_release(d, &f);
    }
    pt_radeon_monitor(d, NULL, 0, 0);
    assert(pt_radeon_frame_acquire(d, &f) && f.width == 640 && f.height == 480 && f.pixels);
    pt_radeon_frame_release(d, &f);
    pt_radeon_close(d);
    puts("PASS: a second card's picture takes the frame slots and gives them back");
    return 0;
}
