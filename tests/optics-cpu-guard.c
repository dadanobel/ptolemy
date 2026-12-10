/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The fault route of fast VRAM (src/optics/cpu_guard.c, compiled into this test) on a board double, without a VM:
 * when does a repeating fault stop the engine?
 *   - A guest that reads one pixel from one place while the device takes the granule back in between (a display
 *     period, here a device read) faults at the same pc and offset every time. Each fault is granted, 1000 times
 *     over. Mac OS 9 on the Radeon 9000 read row 10, x 20 of its screen so, and the engine counted to 65 and stopped
 *     ("guarded access failed").
 *   - A fault on a granule that is open for the access already is one no grant can clear: 64 are re-run, the 65th
 *     stops. Another pc, or a real grant, starts the count again. */
#include "frontend.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/optics/cpu_access.c"
#include "../src/optics/cpu_guard.c"
enum {
    G = 16384,
    AT = 0x12050, /* row 10, x 20 of a screen at 0x8000 */
    PC = 0x7000
};
static uint8_t *view;
static uint8_t prot[1u << 14];
static PtRadeon *dev;
static int (*route)(void *, uint64_t, uint64_t, int, uint64_t, uint32_t);
static void map(void *o, uint8_t *p, size_t n, int enable) {
    (void)o;
    (void)n;
    view = enable ? p : NULL;
}
static int protect(void *o, uint64_t off, uint64_t n, unsigned p) {
    (void)o;
    for (uint64_t g = off / G; g < (off + n) / G; g++)
        prot[g] = (uint8_t)p;
    return 0;
}
static void guard(void *o, int (*f)(void *, uint64_t, uint64_t, int, uint64_t, uint32_t), void *d) {
    (void)o;
    (void)d;
    route = f;
}
int main(void) {
    static uint8_t ram[4096];
    PtRadeonConfig c = {
            .ram = {ram, sizeof ram, NULL}, .direct_map = map, .vram_protect = protect, .vram_guard = guard};
    uint8_t b[4];
    assert(!pt_radeon_create(&dev, &c));
    assert(!pt_radeon_mmio(dev, 0x0b00, (uint8_t[]){0, 0, 0x20, 0}, 4, 1)); /* SURFACE_CNTL: aperture 0 swaps words */
    assert(view && route == fault && !prot[AT / G]); /* cpu_guard.c's route, the view mapped and closed */
    for (int i = 0; i < 1000; i++) {
        assert(route(dev, AT, 0, 0, PC, 0) == 1 && prot[AT / G] == 1); /* the read is granted */
        assert(optics_frontend_gpu_read(dev, AT, b, 4) && !prot[AT / G]); /* the device takes the granule back */
    }
    assert(route(dev, AT, 0, 0, PC, 0) == 1 && prot[AT / G] == 1);
    for (int i = 0; i < 64; i++)
        assert(route(dev, AT, 0, 0, PC, 0) == 1); /* open already: nothing to grant, re-run */
    assert(route(dev, AT, 0, 0, PC, 0) == -1); /* the 65th: stop */
    for (int i = 0; i < 64; i++)
        assert(route(dev, AT, 0, 0, PC + 4, 0) == 1); /* another place counts anew */
    assert(route(dev, AT, 0, 1, PC + 4, 0) == 1 && prot[AT / G] == 3); /* a real grant (the write) ends the count */
    for (int i = 0; i < 64; i++)
        assert(route(dev, AT, 0, 1, PC + 4, 0) == 1);
    assert(route(dev, AT, 0, 1, PC + 4, 0) == -1);
    pt_radeon_close(dev);
    puts("PASS: fast VRAM fault route: granted after every take-back, stopped at the 65th fault no grant clears");
    return 0;
}
